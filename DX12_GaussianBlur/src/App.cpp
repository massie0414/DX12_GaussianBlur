#include "App.h"

#include "Screenshot.h"

#include <dxgidebug.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

// FxCompile がビルド時に生成するシェーダーバイトコード
#include "CompositePS.h"
#include "FullscreenVS.h"
#include "ScenePS.h"

namespace
{
    float SmoothStep01(float t)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    void SetViewportAndScissor(ID3D12GraphicsCommandList* commandList, UINT width, UINT height)
    {
        const D3D12_VIEWPORT viewport = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
        const D3D12_RECT scissor = { 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        commandList->RSSetViewports(1, &viewport);
        commandList->RSSetScissorRects(1, &scissor);
    }

    const char* SeverityName(int severity)
    {
        switch (severity)
        {
        case 0:  return "CORRUPTION";
        case 1:  return "ERROR";
        case 2:  return "WARNING";
        case 3:  return "INFO";
        default: return "MESSAGE";
        }
    }

    // 合成シェーダーの定数（ルート定数）
    struct CompositeConstants
    {
        float tint[3];  // ぼかした画面に掛ける色（メニューの文字が読みやすいように暗くする）
        float blend;    // 0: 元の画面 〜 1: ぼかした画面
    };
}

App::App(HWND hwnd, UINT width, UINT height, const AppOptions& options)
    : m_hwnd(hwnd), m_width(width), m_height(height), m_options(options)
{
    m_uiScale = static_cast<float>(m_width) / PauseMenu::kCanvasWidth;
    QueryPerformanceFrequency(&m_qpcFrequency);
    QueryPerformanceCounter(&m_lastCounter);

    if (IsCaptureMode())
    {
        std::filesystem::create_directories(m_options.captureDirectory);
    }

    CreateDevice();
    CreateCommandObjects();
    CreateSwapChain();
    CreateSceneResources();
    CreatePipelines();
    CreateGpuTimer();

    m_blur.Initialize(m_device.Get(), m_srvHeap, m_width, m_height, kFrameCount);

    ID3D12Resource* backBuffers[kFrameCount];
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        backBuffers[i] = m_renderTargets[i].Get();
    }
    m_ui.Initialize(m_device.Get(), m_commandQueue.Get(), backBuffers, kFrameCount, m_debugLayerEnabled);
    m_menu.Initialize(m_ui);
}

App::~App()
{
    try
    {
        // GPU が使っているリソースを解放しないよう、すべての処理が終わるのを待つ
        WaitForGpu();
        m_ui.Shutdown();
        WaitForGpu();
    }
    catch (...)
    {
    }
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
    }
}

// ---------------------------------------------------------------------------
// 初期化
// ---------------------------------------------------------------------------
void App::CreateDevice()
{
    UINT factoryFlags = 0;
#if defined(_DEBUG)
    // デバッグレイヤー（Windows の「グラフィックス ツール」が入っている場合だけ有効になる）
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        m_debugLayerEnabled = true;
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    if (FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory))))
    {
        THROW_IF_FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&m_factory)));
    }

    // ハードウェア GPU を高性能なものから順に試す
    auto tryAdapter = [this](IDXGIAdapter1* adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
        {
            return false;
        }
        if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
        {
            return false;
        }
        m_adapterName = desc.Description;
        return true;
    };

    if (!m_options.useWarp)
    {
        ComPtr<IDXGIFactory6> factory6;
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(m_factory.As(&factory6)))
        {
            for (UINT i = 0; factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                  IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND; ++i)
            {
                if (tryAdapter(adapter.Get()))
                {
                    break;
                }
            }
        }
        else
        {
            for (UINT i = 0; m_factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
            {
                if (tryAdapter(adapter.Get()))
                {
                    break;
                }
            }
        }
    }

    // 見つからなければ（または --warp 指定時は）WARP（CPU で動くソフトウェア実装）を使う
    if (!m_device)
    {
        ComPtr<IDXGIAdapter1> warp;
        THROW_IF_FAILED(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        THROW_IF_FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)));
        DXGI_ADAPTER_DESC1 desc{};
        warp->GetDesc1(&desc);
        m_adapterName = std::wstring(desc.Description) + L"（WARP）";
    }

#if defined(_DEBUG)
    if (m_debugLayerEnabled && SUCCEEDED(m_device.As(&m_infoQueue)) && IsDebuggerPresent())
    {
        // デバッガーで実行しているときは、エラーが出た場所で止める
        m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
    }
#endif
}

void App::CreateCommandObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    THROW_IF_FAILED(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)));

    for (ComPtr<ID3D12CommandAllocator>& allocator : m_commandAllocators)
    {
        THROW_IF_FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    }
    THROW_IF_FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_commandAllocators[0].Get(), nullptr,
                                                IID_PPV_ARGS(&m_commandList)));
    THROW_IF_FAILED(m_commandList->Close());

    THROW_IF_FAILED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        THROW_IF_FAILED(HRESULT_FROM_WIN32(GetLastError()));
    }
}

void App::CreateSwapChain()
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kFrameCount;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain1> swapChain;
    THROW_IF_FAILED(m_factory->CreateSwapChainForHwnd(m_commandQueue.Get(), m_hwnd, &desc, nullptr, nullptr, &swapChain));
    THROW_IF_FAILED(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER));
    THROW_IF_FAILED(swapChain.As(&m_swapChain));

    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    m_fenceValues.fill(0);
    m_fenceValues[m_frameIndex] = 1;

    // RTV ヒープ：バックバッファ ×2 + ゲーム画面
    m_rtvHeap.Initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrameCount + 1, false);

    // バックバッファは UNORM で作り、RTV を sRGB にする。
    // シェーダーが出力したリニアな色が、書き込み時に自動で sRGB に変換される。
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        THROW_IF_FAILED(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i])));
        m_renderTargets[i]->SetName(i == 0 ? L"Back Buffer 0" : L"Back Buffer 1");
        m_backBufferRtv[i] = m_rtvHeap.Allocate();
        m_device->CreateRenderTargetView(m_renderTargets[i].Get(), &rtvDesc, m_rtvHeap.Cpu(m_backBufferRtv[i]));
    }
}

void App::CreateSceneResources()
{
    // シェーダーから見えるヒープ：ゲーム画面の SRV + ぼかしの作業用テクスチャの SRV/UAV
    m_srvHeap.Initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 32, true);

    // ゲーム画面（リニアな HDR 値をそのまま持てるよう 16bit 浮動小数点）
    m_sceneTexture = CreateTexture2D(m_device.Get(), kSceneFormat, m_width, m_height,
                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, L"Scene");
    m_sceneRtv = m_rtvHeap.Allocate();
    m_device->CreateRenderTargetView(m_sceneTexture.resource.Get(), nullptr, m_rtvHeap.Cpu(m_sceneRtv));
    m_sceneSrv = m_srvHeap.Allocate();
    m_device->CreateShaderResourceView(m_sceneTexture.resource.Get(), nullptr, m_srvHeap.Cpu(m_sceneSrv));
}

void App::CreatePipelines()
{
    // ゲーム画面：ルート定数（時間・縦横比・解像度）だけ
    {
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameter.Constants.ShaderRegister = 0;
        parameter.Constants.Num32BitValues = 4;
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 1;
        desc.pParameters = &parameter;
        m_sceneRootSignature = CreateRootSignature(m_device.Get(), desc);

        const D3D12_GRAPHICS_PIPELINE_STATE_DESC pipelineDesc = FullscreenPipelineDesc(
            m_sceneRootSignature.Get(), ShaderBytecode(g_FullscreenVS), ShaderBytecode(g_ScenePS), kSceneFormat);
        THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&pipelineDesc, IID_PPV_ARGS(&m_scenePipeline)));
    }

    // 合成：ルート定数 + 元の画面(t0) + ぼかした画面(t1) + バイリニアサンプラー
    {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        for (UINT i = 0; i < 2; ++i)
        {
            ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[i].NumDescriptors = 1;
            ranges[i].BaseShaderRegister = i;
            ranges[i].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        }

        D3D12_ROOT_PARAMETER parameters[3]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants.ShaderRegister = 0;
        parameters[0].Constants.Num32BitValues = sizeof(CompositeConstants) / sizeof(UINT);
        for (UINT i = 0; i < 2; ++i)
        {
            parameters[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameters[1 + i].DescriptorTable.NumDescriptorRanges = 1;
            parameters[1 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
        }
        for (D3D12_ROOT_PARAMETER& parameter : parameters)
        {
            parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }

        // 縮小バッファでぼかした結果は、このサンプラーのバイリニア補間で拡大される
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 3;
        desc.pParameters = parameters;
        desc.NumStaticSamplers = 1;
        desc.pStaticSamplers = &sampler;
        m_compositeRootSignature = CreateRootSignature(m_device.Get(), desc);

        const D3D12_GRAPHICS_PIPELINE_STATE_DESC pipelineDesc = FullscreenPipelineDesc(
            m_compositeRootSignature.Get(), ShaderBytecode(g_FullscreenVS), ShaderBytecode(g_CompositePS),
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&pipelineDesc, IID_PPV_ARGS(&m_compositePipeline)));
    }
}

void App::CreateGpuTimer()
{
    // フレームごとに「ぼかし開始」「ぼかし終了」の 2 つのタイムスタンプ
    D3D12_QUERY_HEAP_DESC desc{};
    desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    desc.Count = kFrameCount * 2;
    THROW_IF_FAILED(m_device->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_queryHeap)));

    const D3D12_HEAP_PROPERTIES readbackHeap = HeapProperties(D3D12_HEAP_TYPE_READBACK);
    const D3D12_RESOURCE_DESC bufferDesc = BufferDesc(sizeof(UINT64) * kFrameCount * 2);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(&m_timestampBuffer)));
    THROW_IF_FAILED(m_commandQueue->GetTimestampFrequency(&m_timestampFrequency));
}

// ---------------------------------------------------------------------------
// 入力
// ---------------------------------------------------------------------------
void App::OnKeyDown(UINT key, bool isRepeat)
{
    if (key == VK_ESCAPE || key == 'P')
    {
        if (!isRepeat)
        {
            SetPaused(!m_paused);
        }
        return;
    }
    if (m_paused)
    {
        HandleMenuAction(m_menu.OnKey(key, m_blurSettings));
    }
}

void App::OnMouseMove(int x, int y)
{
    if (m_paused && !IsCaptureMode())
    {
        m_menu.OnMouseMove(static_cast<float>(x) / m_uiScale, static_cast<float>(y) / m_uiScale);
    }
}

void App::OnMouseDown(int x, int y)
{
    if (m_paused && !IsCaptureMode())
    {
        HandleMenuAction(m_menu.OnMouseDown(static_cast<float>(x) / m_uiScale, static_cast<float>(y) / m_uiScale,
                                            m_blurSettings));
    }
}

void App::SetPaused(bool paused)
{
    if (m_paused == paused)
    {
        return;
    }
    m_paused = paused;
    if (paused)
    {
        m_menu.Reset();
        m_blurGpuMs = -1.0;
    }
}

void App::HandleMenuAction(PauseMenu::Action action)
{
    switch (action)
    {
    case PauseMenu::Action::Resume:
        SetPaused(false);
        break;
    case PauseMenu::Action::Quit:
        m_quitRequested = true;
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// 1 フレーム
// ---------------------------------------------------------------------------
void App::Tick()
{
    if (m_quitRequested)
    {
        return;
    }

    float deltaTime = 1.0f / 60.0f;  // --capture 時は毎回同じ画像になるよう固定
    if (!IsCaptureMode())
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        deltaTime = static_cast<float>(static_cast<double>(now.QuadPart - m_lastCounter.QuadPart) /
                                       static_cast<double>(m_qpcFrequency.QuadPart));
        deltaTime = std::min(deltaTime, 0.1f);
        m_lastCounter = now;
    }

    Update(deltaTime);
    if (m_quitRequested)
    {
        return;
    }
    Render();
    ++m_frameNumber;
}

void App::Update(float deltaTime)
{
    if (IsCaptureMode())
    {
        RunCaptureScript();
    }

    // ポーズ中はゲーム内の時間を止める
    if (!m_paused)
    {
        m_gameTime += deltaTime;
    }

    // ポーズメニューの開閉アニメーション（開くのに 0.25 秒、閉じるのに 0.15 秒）
    if (m_paused)
    {
        m_pauseAmount = std::min(1.0f, m_pauseAmount + deltaTime / 0.25f);
    }
    else
    {
        m_pauseAmount = std::max(0.0f, m_pauseAmount - deltaTime / 0.15f);
    }
}

void App::Render()
{
    ReadGpuTimer();

    ID3D12CommandAllocator* allocator = m_commandAllocators[m_frameIndex].Get();
    THROW_IF_FAILED(allocator->Reset());
    THROW_IF_FAILED(m_commandList->Reset(allocator, nullptr));

    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    m_commandList->SetDescriptorHeaps(1, heaps);

    // (1) ゲーム画面。ポーズ中はゲームが止まっているので描き直さない
    if (!m_paused || !m_sceneRendered)
    {
        RenderScene();
        m_sceneRendered = true;
    }

    // (2) ガウシアンブラー（ポーズメニューが少しでも開いているときだけ）
    const float blend = SmoothStep01(m_pauseAmount);
    D3D12_GPU_DESCRIPTOR_HANDLE blurredSrv = m_srvHeap.Gpu(m_sceneSrv);
    if (m_pauseAmount > 0.0f)
    {
        // メニューが開くのに合わせて、ぼかしを徐々に強くする
        BlurSettings animated = m_blurSettings;
        animated.sigma *= blend;

        const UINT query = m_frameIndex * 2;
        m_commandList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
        GpuTexture& result = m_blur.Apply(m_commandList.Get(), m_sceneTexture, m_srvHeap.Gpu(m_sceneSrv), animated,
                                          m_frameIndex);
        m_commandList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
        m_commandList->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query, 2,
                                        m_timestampBuffer.Get(), sizeof(UINT64) * query);
        m_timerPending[m_frameIndex] = true;

        result.Transition(m_commandList.Get(), kShaderResourceState);
        blurredSrv = m_blur.ResultSrv();
    }

    // (3) 元の画面とぼかした画面を合成してバックバッファへ
    Composite(blurredSrv, blend);

    THROW_IF_FAILED(m_commandList->Close());
    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, lists);

    // (4) ポーズメニューなどの UI を Direct2D で重ねる（ぼかさない）
    DrawUi();

    if (!m_pendingCapture.empty())
    {
        CaptureBackBuffer(m_pendingCapture);
        m_pendingCapture.clear();
    }

    THROW_IF_FAILED(m_swapChain->Present(IsCaptureMode() ? 0 : 1, 0));
    MoveToNextFrame();
}

void App::RenderScene()
{
    ID3D12GraphicsCommandList* commandList = m_commandList.Get();
    m_sceneTexture.Transition(commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap.Cpu(m_sceneRtv);
    commandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    SetViewportAndScissor(commandList, m_width, m_height);

    const float constants[4] = {
        static_cast<float>(m_gameTime),
        static_cast<float>(m_width) / static_cast<float>(m_height),
        static_cast<float>(m_width),
        static_cast<float>(m_height),
    };
    commandList->SetGraphicsRootSignature(m_sceneRootSignature.Get());
    commandList->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
    commandList->SetPipelineState(m_scenePipeline.Get());
    commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commandList->DrawInstanced(3, 1, 0, 0);

    m_sceneTexture.Transition(commandList, kShaderResourceState);
}

void App::Composite(D3D12_GPU_DESCRIPTOR_HANDLE blurredSrv, float blend)
{
    ID3D12GraphicsCommandList* commandList = m_commandList.Get();
    ID3D12Resource* backBuffer = m_renderTargets[m_frameIndex].Get();

    const D3D12_RESOURCE_BARRIER toRenderTarget =
        TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    commandList->ResourceBarrier(1, &toRenderTarget);
    m_sceneTexture.Transition(commandList, kShaderResourceState);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap.Cpu(m_backBufferRtv[m_frameIndex]);
    commandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    SetViewportAndScissor(commandList, m_width, m_height);

    const CompositeConstants constants = { { 0.50f, 0.53f, 0.60f }, blend };
    commandList->SetGraphicsRootSignature(m_compositeRootSignature.Get());
    commandList->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(UINT), &constants, 0);
    commandList->SetGraphicsRootDescriptorTable(1, m_srvHeap.Gpu(m_sceneSrv));
    commandList->SetGraphicsRootDescriptorTable(2, blurredSrv);
    commandList->SetPipelineState(m_compositePipeline.Get());
    commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commandList->DrawInstanced(3, 1, 0, 0);

    // バックバッファは RENDER_TARGET 状態のままにしておく。
    // UI を描いた後、D3D11On12 の ReleaseWrappedResources が PRESENT 状態へ戻す。
}

void App::DrawUi()
{
    UiFrameInfo info;
    info.pauseAmount = m_pauseAmount;
    info.settings = &m_blurSettings;
    info.kernel = &m_blur.LastKernel();
    info.workWidth = m_blur.LastWidth();
    info.workHeight = m_blur.LastHeight();
    info.blurGpuMs = m_blurGpuMs;
    info.adapterName = m_adapterName.c_str();

    ID2D1DeviceContext* dc = m_ui.BeginDraw(m_frameIndex, m_uiScale);
    m_menu.Draw(dc, info);
    m_ui.EndDraw();
}

// ---------------------------------------------------------------------------
// GPU タイマー・同期
// ---------------------------------------------------------------------------
void App::ReadGpuTimer()
{
    // このフレーム番号で前回記録したタイムスタンプは、MoveToNextFrame の待機で GPU 側の処理が終わっている
    if (!m_timerPending[m_frameIndex])
    {
        return;
    }
    m_timerPending[m_frameIndex] = false;

    const SIZE_T offset = sizeof(UINT64) * 2 * m_frameIndex;
    const D3D12_RANGE readRange = { offset, offset + sizeof(UINT64) * 2 };
    void* mapped = nullptr;
    THROW_IF_FAILED(m_timestampBuffer->Map(0, &readRange, &mapped));
    const UINT64* timestamps = reinterpret_cast<const UINT64*>(static_cast<const BYTE*>(mapped) + offset);
    const UINT64 begin = timestamps[0];
    const UINT64 end = timestamps[1];
    const D3D12_RANGE noWrite = { 0, 0 };
    m_timestampBuffer->Unmap(0, &noWrite);

    if (end > begin && m_timestampFrequency > 0)
    {
        const double milliseconds = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(m_timestampFrequency);
        // 表示がちらつかないよう平滑化する
        m_blurGpuMs = m_blurGpuMs < 0.0 ? milliseconds : m_blurGpuMs * 0.9 + milliseconds * 0.1;
    }
}

void App::WaitForGpu()
{
    THROW_IF_FAILED(m_commandQueue->Signal(m_fence.Get(), m_fenceValues[m_frameIndex]));
    THROW_IF_FAILED(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent));
    WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    ++m_fenceValues[m_frameIndex];
}

void App::MoveToNextFrame()
{
    const UINT64 currentFenceValue = m_fenceValues[m_frameIndex];
    THROW_IF_FAILED(m_commandQueue->Signal(m_fence.Get(), currentFenceValue));

    // 次に使うバックバッファの前回の処理が終わるまで待つ（最大 kFrameCount フレーム先行できる）
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
        THROW_IF_FAILED(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent));
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    }
    m_fenceValues[m_frameIndex] = currentFenceValue + 1;
}

// ---------------------------------------------------------------------------
// --capture：決まった手順で画面を保存する（README のスクリーンショット作成・動作確認用）
// ---------------------------------------------------------------------------
void App::RunCaptureScript()
{
    const std::filesystem::path directory(m_options.captureDirectory);
    switch (m_frameNumber)
    {
    case 150:  // ゲーム開始から 2.5 秒後の画面
        m_pendingCapture = (directory / L"scene.png").wstring();
        break;
    case 151:  // Esc キーでポーズメニューを開く
        OnKeyDown(VK_ESCAPE, false);
        break;
    case 190:  // メニューが開ききった画面
        m_pendingCapture = (directory / L"pause_gaussian.png").wstring();
        break;
    case 191:  // ↓ を 3 回押して「フィルタ」を選び、→ でボックスフィルタに切り替える
        for (int i = 0; i < 3; ++i)
        {
            OnKeyDown(VK_DOWN, false);
        }
        OnKeyDown(VK_RIGHT, false);
        break;
    case 200:
        m_pendingCapture = (directory / L"pause_box.png").wstring();
        break;
    case 201:
        m_exitCode = ReportDebugMessages((directory / L"debug_messages.txt").wstring()) > 0 ? 2 : 0;
        m_quitRequested = true;
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        break;
    default:
        break;
    }
}

void App::CaptureBackBuffer(const std::wstring& path)
{
    ID3D12Resource* backBuffer = m_renderTargets[m_frameIndex].Get();
    const D3D12_RESOURCE_DESC desc = backBuffer->GetDesc();

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT   rowCount = 0;
    UINT64 rowSize = 0;
    UINT64 totalSize = 0;
    m_device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rowCount, &rowSize, &totalSize);

    if (!m_captureBuffer || m_captureBufferSize < totalSize)
    {
        const D3D12_HEAP_PROPERTIES readbackHeap = HeapProperties(D3D12_HEAP_TYPE_READBACK);
        const D3D12_RESOURCE_DESC bufferDesc = BufferDesc(totalSize);
        THROW_IF_FAILED(m_device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          IID_PPV_ARGS(&m_captureBuffer)));
        m_captureBufferSize = totalSize;
    }

    // UI まで描き終わったバックバッファ（PRESENT 状態）を読み戻し用バッファへコピーする
    THROW_IF_FAILED(m_commandList->Reset(m_commandAllocators[m_frameIndex].Get(), nullptr));
    const D3D12_RESOURCE_BARRIER toCopy =
        TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    m_commandList->ResourceBarrier(1, &toCopy);

    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = m_captureBuffer.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = backBuffer;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    source.SubresourceIndex = 0;
    m_commandList->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);

    const D3D12_RESOURCE_BARRIER toPresent =
        TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    m_commandList->ResourceBarrier(1, &toPresent);
    THROW_IF_FAILED(m_commandList->Close());
    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, lists);
    WaitForGpu();

    // RGBA → BGR に並べ替えて PNG に保存
    const UINT width = static_cast<UINT>(desc.Width);
    const UINT height = desc.Height;
    const UINT stride = width * 3;
    std::vector<BYTE> pixels(static_cast<size_t>(stride) * height);

    const D3D12_RANGE readRange = { 0, static_cast<SIZE_T>(totalSize) };
    BYTE* mapped = nullptr;
    THROW_IF_FAILED(m_captureBuffer->Map(0, &readRange, reinterpret_cast<void**>(&mapped)));
    for (UINT y = 0; y < height; ++y)
    {
        const BYTE* src = mapped + footprint.Offset + static_cast<size_t>(footprint.Footprint.RowPitch) * y;
        BYTE* dst = pixels.data() + static_cast<size_t>(stride) * y;
        for (UINT x = 0; x < width; ++x)
        {
            dst[x * 3 + 0] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 0];
        }
    }
    const D3D12_RANGE noWrite = { 0, 0 };
    m_captureBuffer->Unmap(0, &noWrite);

    SavePngBgr24(path, width, height, pixels.data(), stride);
}

int App::ReportDebugMessages(const std::wstring& path)
{
    int errorCount = 0;
    std::string report;

    // D3D12 デバッグレイヤーのメッセージ
    if (m_infoQueue || (m_debugLayerEnabled && SUCCEEDED(m_device.As(&m_infoQueue))))
    {
        const UINT64 count = m_infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter();
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T length = 0;
            if (FAILED(m_infoQueue->GetMessage(i, nullptr, &length)))
            {
                continue;
            }
            std::vector<BYTE> buffer(length);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
            if (FAILED(m_infoQueue->GetMessage(i, message, &length)) || message->Severity > D3D12_MESSAGE_SEVERITY_WARNING)
            {
                continue;
            }
            if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
            {
                ++errorCount;
            }
            report += std::string("[D3D12 ") + SeverityName(message->Severity) + "] " + message->pDescription + "\n";
        }
    }

    // DXGI / D3D11（D3D11On12）のメッセージ。D3D12 のメッセージもここに届くので、重複しないよう除く
    ComPtr<IDXGIInfoQueue> dxgiInfoQueue;
    if (m_debugLayerEnabled && SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiInfoQueue))))
    {
        const UINT64 count = dxgiInfoQueue->GetNumStoredMessagesAllowedByRetrievalFilters(DXGI_DEBUG_ALL);
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T length = 0;
            if (FAILED(dxgiInfoQueue->GetMessage(DXGI_DEBUG_ALL, i, nullptr, &length)))
            {
                continue;
            }
            std::vector<BYTE> buffer(length);
            auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(buffer.data());
            if (FAILED(dxgiInfoQueue->GetMessage(DXGI_DEBUG_ALL, i, message, &length)) ||
                message->Producer == DXGI_DEBUG_D3D12 || message->Severity > DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING)
            {
                continue;
            }
            if (message->Severity <= DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR)
            {
                ++errorCount;
            }
            report += std::string("[DXGI ") + SeverityName(message->Severity) + "] " + message->pDescription + "\n";
        }
    }

    if (!report.empty())
    {
        std::ofstream file(std::filesystem::path(path), std::ios::binary);
        file << report;
    }
    return errorCount;
}
