#pragma once

// アプリケーション本体：D3D12 の初期化と、1 フレームの流れ
//
//   (1) ゲーム画面をオフスクリーン（R16G16B16A16_FLOAT）へ描く   ScenePS
//   (2) ポーズ中はそれをガウシアンブラーでぼかす                  GaussianBlur（コンピュートシェーダー）
//   (3) 元の画面とぼかした画面を合成してバックバッファへ          CompositePS
//   (4) ポーズメニューを Direct2D で重ねる（ここはぼかさない）     UiOverlay / PauseMenu

#include "D3D12Helpers.h"
#include "GaussianBlur.h"
#include "PauseMenu.h"
#include "UiOverlay.h"

#include <array>
#include <string>

struct AppOptions
{
    bool         useWarp = false;   // --warp           : ソフトウェアラスタライザ（WARP）で動かす
    std::wstring captureDirectory;  // --capture <dir>  : 決まった手順でスクリーンショットを保存して終了する
};

class App
{
public:
    static constexpr UINT kFrameCount = 2;  // バックバッファ数 = 同時に処理するフレーム数
    static constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kSceneFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

    App(HWND hwnd, UINT width, UINT height, const AppOptions& options);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    void Tick();
    void OnKeyDown(UINT key, bool isRepeat);
    void OnMouseMove(int x, int y);
    void OnMouseDown(int x, int y);

    int ExitCode() const { return m_exitCode; }

private:
    void CreateDevice();
    void CreateCommandObjects();
    void CreateSwapChain();
    void CreateSceneResources();
    void CreatePipelines();
    void CreateGpuTimer();

    void Update(float deltaTime);
    void Render();
    void RenderScene();
    void Composite(D3D12_GPU_DESCRIPTOR_HANDLE blurredSrv, float blend);
    void DrawUi();

    void SetPaused(bool paused);
    void HandleMenuAction(PauseMenu::Action action);
    bool IsCaptureMode() const { return !m_options.captureDirectory.empty(); }
    void RunCaptureScript();
    void CaptureBackBuffer(const std::wstring& path);
    int  ReportDebugMessages(const std::wstring& path);

    void ReadGpuTimer();
    void WaitForGpu();
    void MoveToNextFrame();

    HWND       m_hwnd = nullptr;
    UINT       m_width = 0;
    UINT       m_height = 0;
    float      m_uiScale = 1.0f;  // UI 座標（1280×720）→ ピクセル
    AppOptions m_options;

    // デバイスとスワップチェーン
    ComPtr<IDXGIFactory4>      m_factory;
    ComPtr<ID3D12Device>       m_device;
    ComPtr<ID3D12CommandQueue> m_commandQueue;
    ComPtr<IDXGISwapChain3>    m_swapChain;
    std::array<ComPtr<ID3D12Resource>, kFrameCount>         m_renderTargets;
    std::array<ComPtr<ID3D12CommandAllocator>, kFrameCount> m_commandAllocators;
    ComPtr<ID3D12GraphicsCommandList> m_commandList;
    std::wstring m_adapterName;
    bool         m_debugLayerEnabled = false;
    ComPtr<ID3D12InfoQueue> m_infoQueue;

    // ディスクリプタ
    DescriptorHeap m_rtvHeap;
    DescriptorHeap m_srvHeap;  // シェーダーから見えるヒープ（SRV / UAV）
    std::array<UINT, kFrameCount> m_backBufferRtv{};
    UINT m_sceneRtv = 0;
    UINT m_sceneSrv = 0;

    // フレームの同期
    ComPtr<ID3D12Fence> m_fence;
    std::array<UINT64, kFrameCount> m_fenceValues{};
    HANDLE m_fenceEvent = nullptr;
    UINT   m_frameIndex = 0;

    // ゲーム画面と合成
    GpuTexture m_sceneTexture;
    ComPtr<ID3D12RootSignature> m_sceneRootSignature;
    ComPtr<ID3D12PipelineState> m_scenePipeline;
    ComPtr<ID3D12RootSignature> m_compositeRootSignature;
    ComPtr<ID3D12PipelineState> m_compositePipeline;

    // ガウシアンブラーと UI
    GaussianBlur m_blur;
    BlurSettings m_blurSettings;
    UiOverlay    m_ui;
    PauseMenu    m_menu;

    // GPU タイマー（タイムスタンプクエリでぼかしの処理時間を測る）
    ComPtr<ID3D12QueryHeap> m_queryHeap;
    ComPtr<ID3D12Resource>  m_timestampBuffer;
    UINT64 m_timestampFrequency = 0;
    std::array<bool, kFrameCount> m_timerPending{};
    double m_blurGpuMs = -1.0;

    // スクリーンショット
    ComPtr<ID3D12Resource> m_captureBuffer;
    UINT64       m_captureBufferSize = 0;
    std::wstring m_pendingCapture;

    // 状態
    bool   m_paused = false;
    float  m_pauseAmount = 0.0f;   // ポーズメニューの開き具合（0〜1、アニメーションする）
    double m_gameTime = 0.0;       // ゲーム内時間（ポーズ中は止まる）
    bool   m_sceneRendered = false;
    bool   m_quitRequested = false;
    UINT64 m_frameNumber = 0;
    LARGE_INTEGER m_qpcFrequency{};
    LARGE_INTEGER m_lastCounter{};
    int    m_exitCode = 0;
};
