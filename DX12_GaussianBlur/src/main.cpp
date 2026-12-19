// DirectX 12 ガウシアンブラー サンプル
//  - ゲーム画面をオフスクリーンに描き、ポーズ中はガウシアンブラーでぼかしてポーズメニューの背景にする
//  - ぼかしは「縮小 → 横方向 → 縦方向」の順にコンピュートシェーダーで行う（分離可能フィルタ）
//
// コマンドライン
//   --warp            : GPU の代わりに WARP（ソフトウェア実装）を使う
//   --capture <dir>   : 決まった手順で画面を PNG に保存して終了する（README の画像作成・動作確認用）

#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "App.h"

namespace
{
    constexpr wchar_t kWindowClass[] = L"DX12GaussianBlurWindow";
    constexpr wchar_t kWindowTitle[] = L"DX12_GaussianBlur - ガウシアンブラー（Esc でポーズメニュー）";
    constexpr int kBaseWidth = 1280;
    constexpr int kBaseHeight = 720;

    std::unique_ptr<App> g_app;
    int g_exitCode = 0;

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_KEYDOWN:
            if (g_app)
            {
                const bool isRepeat = (lParam & (1 << 30)) != 0;  // キーを押しっぱなしにしたときの自動リピート
                g_app->OnKeyDown(static_cast<UINT>(wParam), isRepeat);
            }
            return 0;

        case WM_MOUSEMOVE:
            if (g_app)
            {
                g_app->OnMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            }
            return 0;

        case WM_LBUTTONDOWN:
            if (g_app)
            {
                g_app->OnMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            }
            return 0;

        case WM_DPICHANGED:
        {
            // 別の DPI のモニターへ移動したとき：位置は Windows の提案に従い、
            // クライアント領域のピクセル数は変えない（バックバッファを作り直さずに済むように）
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            RECT rect{};
            GetClientRect(hwnd, &rect);
            AdjustWindowRectExForDpi(&rect, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE, 0, HIWORD(wParam));
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }

        case WM_DESTROY:
            // ウィンドウが残っているうちに D3D12 のオブジェクトを解放する
            if (g_app)
            {
                g_exitCode = g_app->ExitCode();
                g_app.reset();
            }
            PostQuitMessage(0);
            return 0;

        default:
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    std::wstring Utf8ToWide(const char* text)
    {
        const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
        std::wstring result(static_cast<size_t>(std::max(length, 1)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), length);
        result.resize(static_cast<size_t>(std::max(length - 1, 0)));
        return result;
    }

    // 画面の拡大率（DPI）に合わせてウィンドウを大きくする。作業領域からはみ出す場合は縮める。
    SIZE ChooseClientSize(bool fixedSize)
    {
        if (fixedSize)
        {
            return { kBaseWidth, kBaseHeight };
        }
        RECT workArea{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        const float dpiScale = static_cast<float>(GetDpiForSystem()) / 96.0f;
        const float fitWidth = static_cast<float>(workArea.right - workArea.left) * 0.9f / kBaseWidth;
        const float fitHeight = static_cast<float>(workArea.bottom - workArea.top) * 0.85f / kBaseHeight;
        const float scale = std::min({ dpiScale, fitWidth, fitHeight });
        return { static_cast<LONG>(kBaseWidth * scale + 0.5f), static_cast<LONG>(kBaseHeight * scale + 0.5f) };
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int showCommand)
{
    // 高 DPI 環境で Windows に拡大（ぼやけ）させず、実ピクセルで描画する
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // スクリーンショットの保存（WIC）で COM を使う
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    AppOptions options;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring argument = argv[i];
            if (argument == L"--warp")
            {
                options.useWarp = true;
            }
            else if (argument == L"--capture" && i + 1 < argc)
            {
                options.captureDirectory = std::filesystem::absolute(argv[++i]).wstring();
            }
        }
        LocalFree(argv);
    }
    const bool captureMode = !options.captureDirectory.empty();

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.lpszClassName = kWindowClass;
    RegisterClassExW(&windowClass);

    // サイズ変更はできないウィンドウにする（バックバッファなどを作り直す処理を省くため）
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const SIZE client = ChooseClientSize(captureMode);
    RECT rect = { 0, 0, client.cx, client.cy };
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, GetDpiForSystem());
    const int windowWidth = rect.right - rect.left;
    const int windowHeight = rect.bottom - rect.top;

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = std::max<int>(workArea.left, workArea.left + (workArea.right - workArea.left - windowWidth) / 2);
    const int y = std::max<int>(workArea.top, workArea.top + (workArea.bottom - workArea.top - windowHeight) / 2);

    HWND hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle, style, x, y, windowWidth, windowHeight,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd)
    {
        return 1;
    }

    int exitCode = 0;
    try
    {
        g_app = std::make_unique<App>(hwnd, static_cast<UINT>(client.cx), static_cast<UINT>(client.cy), options);
        ShowWindow(hwnd, captureMode ? SW_SHOWNOACTIVATE : showCommand);

        MSG message{};
        while (message.message != WM_QUIT)
        {
            if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            else if (g_app)
            {
                if (IsIconic(hwnd))
                {
                    Sleep(16);  // 最小化中は描画しない
                }
                else
                {
                    g_app->Tick();
                }
            }
        }
        exitCode = g_exitCode;
    }
    catch (const std::exception& e)
    {
        g_app.reset();
        const std::wstring text = Utf8ToWide(e.what());
        if (captureMode)
        {
            std::ofstream file(std::filesystem::path(options.captureDirectory) / L"error.txt", std::ios::binary);
            file << e.what();
        }
        else
        {
            MessageBoxW(hwnd, text.c_str(), L"DX12_GaussianBlur - エラー", MB_OK | MB_ICONERROR);
        }
        if (IsWindow(hwnd))
        {
            DestroyWindow(hwnd);
        }
        exitCode = 1;
    }

    if (SUCCEEDED(comResult))
    {
        CoUninitialize();
    }
    return exitCode;
}
