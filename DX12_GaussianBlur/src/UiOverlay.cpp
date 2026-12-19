#include "UiOverlay.h"

UiOverlay::~UiOverlay()
{
    Shutdown();
}

void UiOverlay::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* const* backBuffers,
                           UINT backBufferCount, bool enableDebugLayer)
{
    // D3D12 のデバイスとコマンドキューの上に D3D11 デバイスを作る。
    // Direct2D から使うので BGRA サポートが必要。
    IUnknown* queues[] = { queue };
    ComPtr<ID3D11Device> d3d11Device;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (enableDebugLayer)
    {
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    }
    HRESULT hr = D3D11On12CreateDevice(device, flags, nullptr, 0, queues, 1, 0, &d3d11Device, &m_d3d11Context, nullptr);
    if (FAILED(hr) && enableDebugLayer)
    {
        // グラフィックスツール（SDK レイヤー）が入っていない環境ではデバッグなしで作り直す
        hr = D3D11On12CreateDevice(device, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, queues, 1, 0,
                                   &d3d11Device, &m_d3d11Context, nullptr);
    }
    THROW_IF_FAILED(hr);
    THROW_IF_FAILED(d3d11Device.As(&m_d3d11On12Device));

    // Direct2D / DirectWrite
    D2D1_FACTORY_OPTIONS options{};
    options.debugLevel = enableDebugLayer ? D2D1_DEBUG_LEVEL_INFORMATION : D2D1_DEBUG_LEVEL_NONE;
    THROW_IF_FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                                      reinterpret_cast<void**>(m_d2dFactory.GetAddressOf())));

    ComPtr<IDXGIDevice> dxgiDevice;
    THROW_IF_FAILED(m_d3d11On12Device.As(&dxgiDevice));
    THROW_IF_FAILED(m_d2dFactory->CreateDevice(dxgiDevice.Get(), &m_d2dDevice));
    THROW_IF_FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_d2dContext));
    m_d2dContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(m_dwriteFactory.GetAddressOf())));

    // バックバッファごとに「ラップしたリソース」と Direct2D の描画先ビットマップを作る。
    // Acquire 時は RENDER_TARGET 状態で受け取り、Release 時に PRESENT 状態へ戻してもらう。
    // DPI は 96 にして、Direct2D の座標 1 = 1 ピクセルにする（拡大は BeginDraw の変換行列で行う）。
    const D2D1_BITMAP_PROPERTIES1 bitmapProperties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);

    m_wrappedBackBuffers.resize(backBufferCount);
    m_renderTargets.resize(backBufferCount);
    for (UINT i = 0; i < backBufferCount; ++i)
    {
        D3D11_RESOURCE_FLAGS d3d11Flags{};
        d3d11Flags.BindFlags = D3D11_BIND_RENDER_TARGET;
        THROW_IF_FAILED(m_d3d11On12Device->CreateWrappedResource(
            backBuffers[i], &d3d11Flags, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT,
            IID_PPV_ARGS(&m_wrappedBackBuffers[i])));

        ComPtr<IDXGISurface> surface;
        THROW_IF_FAILED(m_wrappedBackBuffers[i].As(&surface));
        THROW_IF_FAILED(m_d2dContext->CreateBitmapFromDxgiSurface(surface.Get(), &bitmapProperties, &m_renderTargets[i]));
    }
}

void UiOverlay::Shutdown()
{
    // バックバッファへの参照をすべて外し、D3D11 側に溜まったコマンドを流しておく
    if (m_d2dContext)
    {
        m_d2dContext->SetTarget(nullptr);
    }
    m_renderTargets.clear();
    m_wrappedBackBuffers.clear();
    if (m_d3d11Context)
    {
        m_d3d11Context->Flush();
    }
}

ID2D1DeviceContext* UiOverlay::BeginDraw(UINT backBufferIndex, float scale)
{
    m_currentIndex = backBufferIndex;
    m_d3d11On12Device->AcquireWrappedResources(m_wrappedBackBuffers[backBufferIndex].GetAddressOf(), 1);
    m_d2dContext->SetTarget(m_renderTargets[backBufferIndex].Get());
    m_d2dContext->BeginDraw();
    m_d2dContext->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    return m_d2dContext.Get();
}

void UiOverlay::EndDraw()
{
    const HRESULT hr = m_d2dContext->EndDraw();

    // Release でバックバッファが PRESENT 状態に戻る。Flush で D3D12 のコマンドキューへ送る。
    m_d3d11On12Device->ReleaseWrappedResources(m_wrappedBackBuffers[m_currentIndex].GetAddressOf(), 1);
    m_d3d11Context->Flush();

    THROW_IF_FAILED(hr);
}
