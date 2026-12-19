#pragma once

// ポーズメニューと「ぼかしの詳細」パネルの入力処理・描画（Direct2D / DirectWrite）

#include "GaussianBlur.h"

#include <d2d1_1.h>
#include <dwrite.h>

#include <string>

class UiOverlay;

// 1 フレーム分の UI 描画に必要な情報
struct UiFrameInfo
{
    float pauseAmount = 0.0f;               // 0: ゲーム中 〜 1: ポーズメニューが開ききった状態
    const BlurSettings* settings = nullptr;  // ユーザーが選んでいる設定
    const BlurKernel* kernel = nullptr;      // 実際に使ったカーネル（開くアニメーション中はσが小さい）
    UINT workWidth = 0;                      // ぼかしの処理解像度
    UINT workHeight = 0;
    double blurGpuMs = -1.0;                 // ぼかしの GPU 処理時間（ミリ秒）。未計測なら負
    const wchar_t* adapterName = L"";
};

class PauseMenu
{
public:
    // UI はこの仮想解像度で配置し、ウィンドウの大きさに合わせて拡大して描く
    static constexpr float kCanvasWidth = 1280.0f;
    static constexpr float kCanvasHeight = 720.0f;

    enum class Action { None, Resume, Quit };

    void Initialize(UiOverlay& ui);
    void Reset() { m_selected = 0; }

    // 入力（座標は仮想解像度の UI 座標）
    Action OnKey(UINT key, BlurSettings& settings);
    void   OnMouseMove(float x, float y);
    Action OnMouseDown(float x, float y, BlurSettings& settings);

    void Draw(ID2D1DeviceContext* dc, const UiFrameInfo& info);

private:
    enum Item { kResume, kSigma, kDownsample, kFilter, kQuit, kItemCount };

    Action Activate(int item, BlurSettings& settings);
    static void Adjust(int item, int direction, bool wrap, BlurSettings& settings);
    static bool HasValue(int item) { return item == kSigma || item == kDownsample || item == kFilter; }
    static std::wstring ValueText(int item, const BlurSettings& settings);
    static D2D1_RECT_F RowRect(int item, float offsetY);
    static D2D1_RECT_F ValueRect(const D2D1_RECT_F& row);
    static int HitTest(float x, float y);

    void DrawMenuPanel(ID2D1DeviceContext* dc, const UiFrameInfo& info, float offsetY);
    void DrawInfoPanel(ID2D1DeviceContext* dc, const UiFrameInfo& info, float offsetY);
    void DrawWeightGraph(ID2D1DeviceContext* dc, const BlurKernel& kernel, const D2D1_RECT_F& area);

    void FillRounded(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, D2D1_COLOR_F color);
    void StrokeRounded(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, D2D1_COLOR_F color);
    void Text(ID2D1DeviceContext* dc, const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect,
              D2D1_COLOR_F color);

    ComPtr<ID2D1SolidColorBrush> m_brush;
    ComPtr<IDWriteTextFormat> m_titleFormat;    // 「一時停止中」
    ComPtr<IDWriteTextFormat> m_captionFormat;  // 「PAUSE」
    ComPtr<IDWriteTextFormat> m_itemFormat;     // メニュー項目（左寄せ）
    ComPtr<IDWriteTextFormat> m_valueFormat;    // 設定値（中央寄せ）
    ComPtr<IDWriteTextFormat> m_headingFormat;  // 情報パネルの見出し
    ComPtr<IDWriteTextFormat> m_smallFormat;    // 情報パネルの本文（左寄せ）
    ComPtr<IDWriteTextFormat> m_smallCenterFormat;
    ComPtr<IDWriteTextFormat> m_smallRightFormat;
    ComPtr<IDWriteTextFormat> m_tinyFormat;     // グラフの説明

    int   m_selected = 0;
    float m_opacity = 1.0f;  // フェード用。描画する色のアルファすべてに掛ける
};
