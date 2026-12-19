#include "PauseMenu.h"

#include "UiOverlay.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace
{
    // 配色（Direct2D はバックバッファに sRGB の値をそのまま書き込む）
    constexpr D2D1_COLOR_F kAccent  = { 0.36f, 0.78f, 1.00f, 1.0f };
    constexpr D2D1_COLOR_F kText    = { 0.96f, 0.97f, 1.00f, 1.0f };
    constexpr D2D1_COLOR_F kSubText = { 0.72f, 0.77f, 0.84f, 1.0f };
    constexpr D2D1_COLOR_F kDimText = { 0.48f, 0.53f, 0.60f, 1.0f };
    constexpr D2D1_COLOR_F kPanel   = { 0.03f, 0.04f, 0.07f, 0.70f };
    constexpr D2D1_COLOR_F kBorder  = { 1.00f, 1.00f, 1.00f, 0.16f };

    // メニューパネルの配置（1280×720 の UI 座標）
    constexpr D2D1_RECT_F kMenuPanel = { 390.0f, 72.0f, 890.0f, 452.0f };
    constexpr float kRowLeft = 412.0f;
    constexpr float kRowRight = 868.0f;
    constexpr float kRowTop = kMenuPanel.top + 116.0f;
    constexpr float kRowPitch = 50.0f;
    constexpr float kRowHeight = 44.0f;

    // 情報パネル（画面下の帯。左に数値、右に重みのグラフ）
    constexpr D2D1_RECT_F kInfoPanel = { 140.0f, 530.0f, 1140.0f, 704.0f };
    constexpr float kInfoColumnSplit = 620.0f;

    // 設定できる値
    constexpr float kSigmaSteps[] = { 1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 10.0f, 12.0f, 16.0f, 20.0f, 24.0f, 32.0f };
    constexpr int kDownsampleSteps[] = { 1, 2, 4, 8 };

    const wchar_t* const kItemLabels[] = {
        L"ゲームに戻る",
        L"ぼかしの強さ σ",
        L"縮小バッファ",
        L"フィルタ",
        L"ゲームを終了",
    };

    D2D1_COLOR_F WithAlpha(D2D1_COLOR_F color, float alpha)
    {
        color.a *= alpha;
        return color;
    }

    D2D1_RECT_F Offset(const D2D1_RECT_F& rect, float dy)
    {
        return { rect.left, rect.top + dy, rect.right, rect.bottom + dy };
    }

    // 配列の中で value に最も近い要素の番号
    template <typename T, size_t N>
    int NearestIndex(const T (&values)[N], T value)
    {
        int best = 0;
        for (int i = 1; i < static_cast<int>(N); ++i)
        {
            if (std::abs(static_cast<float>(values[i] - value)) < std::abs(static_cast<float>(values[best] - value)))
            {
                best = i;
            }
        }
        return best;
    }

    // 配列の中の次（前）の値を選ぶ。wrap が true なら端で反対側へ回る
    template <typename T, size_t N>
    T Step(const T (&values)[N], T current, int direction, bool wrap)
    {
        const int count = static_cast<int>(N);
        int index = NearestIndex(values, current) + direction;
        index = wrap ? (index + count) % count : std::clamp(index, 0, count - 1);
        return values[index];
    }

    ComPtr<IDWriteTextFormat> CreateTextFormat(IDWriteFactory* factory, float size, DWRITE_FONT_WEIGHT weight,
                                               DWRITE_TEXT_ALIGNMENT alignment)
    {
        ComPtr<IDWriteTextFormat> format;
        // 見つからない文字（◀ ▶ など）は DirectWrite が自動的に別のフォントで補う
        THROW_IF_FAILED(factory->CreateTextFormat(L"Yu Gothic UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                  DWRITE_FONT_STRETCH_NORMAL, size, L"ja-jp", &format));
        THROW_IF_FAILED(format->SetTextAlignment(alignment));
        THROW_IF_FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        return format;
    }

    float EaseOutCubic(float t)
    {
        const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
        return 1.0f - u * u * u;
    }
}

void PauseMenu::Initialize(UiOverlay& ui)
{
    THROW_IF_FAILED(ui.Context()->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m_brush));

    IDWriteFactory* factory = ui.DWrite();
    m_titleFormat = CreateTextFormat(factory, 34.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    m_captionFormat = CreateTextFormat(factory, 15.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    m_itemFormat = CreateTextFormat(factory, 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    m_valueFormat = CreateTextFormat(factory, 20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    m_headingFormat = CreateTextFormat(factory, 18.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    m_smallFormat = CreateTextFormat(factory, 15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    m_smallCenterFormat = CreateTextFormat(factory, 15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    m_smallRightFormat = CreateTextFormat(factory, 15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
    m_tinyFormat = CreateTextFormat(factory, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
}

// ---------------------------------------------------------------------------
// 入力
// ---------------------------------------------------------------------------
PauseMenu::Action PauseMenu::OnKey(UINT key, BlurSettings& settings)
{
    switch (key)
    {
    case VK_UP:
    case 'W':
        m_selected = (m_selected + kItemCount - 1) % kItemCount;
        break;
    case VK_DOWN:
    case 'S':
        m_selected = (m_selected + 1) % kItemCount;
        break;
    case VK_LEFT:
    case 'A':
        Adjust(m_selected, -1, false, settings);
        break;
    case VK_RIGHT:
    case 'D':
        Adjust(m_selected, +1, false, settings);
        break;
    case VK_RETURN:
    case VK_SPACE:
        return Activate(m_selected, settings);
    default:
        break;
    }
    return Action::None;
}

void PauseMenu::OnMouseMove(float x, float y)
{
    const int item = HitTest(x, y);
    if (item >= 0)
    {
        m_selected = item;
    }
}

PauseMenu::Action PauseMenu::OnMouseDown(float x, float y, BlurSettings& settings)
{
    const int item = HitTest(x, y);
    if (item < 0)
    {
        return Action::None;
    }
    m_selected = item;

    // 設定値の部分をクリックしたら、左半分で値を下げ、右半分で上げる
    const D2D1_RECT_F value = ValueRect(RowRect(item, 0.0f));
    if (HasValue(item) && x >= value.left)
    {
        Adjust(item, x < (value.left + value.right) * 0.5f ? -1 : +1, false, settings);
        return Action::None;
    }
    return Activate(item, settings);
}

PauseMenu::Action PauseMenu::Activate(int item, BlurSettings& settings)
{
    switch (item)
    {
    case kResume: return Action::Resume;
    case kQuit:   return Action::Quit;
    default:
        Adjust(item, +1, true, settings);  // 決定キーでは値を順番に切り替える
        return Action::None;
    }
}

void PauseMenu::Adjust(int item, int direction, bool wrap, BlurSettings& settings)
{
    switch (item)
    {
    case kSigma:
        settings.sigma = Step(kSigmaSteps, settings.sigma, direction, wrap);
        break;
    case kDownsample:
        settings.downsample = Step(kDownsampleSteps, settings.downsample, direction, wrap);
        break;
    case kFilter:
        settings.filter = settings.filter == BlurFilter::Gaussian ? BlurFilter::Box : BlurFilter::Gaussian;
        break;
    default:
        break;
    }
}

std::wstring PauseMenu::ValueText(int item, const BlurSettings& settings)
{
    switch (item)
    {
    case kSigma:
        return std::format(L"{:.0f} px", settings.sigma);
    case kDownsample:
        return settings.downsample == 1 ? std::wstring(L"なし") : std::format(L"1/{}", settings.downsample);
    case kFilter:
        return settings.filter == BlurFilter::Gaussian ? L"ガウシアン" : L"ボックス";
    default:
        return L"";
    }
}

D2D1_RECT_F PauseMenu::RowRect(int item, float offsetY)
{
    const float top = kRowTop + kRowPitch * static_cast<float>(item) + offsetY;
    return { kRowLeft, top, kRowRight, top + kRowHeight };
}

D2D1_RECT_F PauseMenu::ValueRect(const D2D1_RECT_F& row)
{
    return { row.left + 228.0f, row.top, row.right - 16.0f, row.bottom };
}

int PauseMenu::HitTest(float x, float y)
{
    for (int i = 0; i < kItemCount; ++i)
    {
        const D2D1_RECT_F row = RowRect(i, 0.0f);
        if (x >= row.left && x < row.right && y >= row.top && y < row.bottom)
        {
            return i;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void PauseMenu::Draw(ID2D1DeviceContext* dc, const UiFrameInfo& info)
{
    // ゲーム中：画面下に操作のヒント
    if (info.pauseAmount < 1.0f)
    {
        m_opacity = 1.0f - info.pauseAmount;
        const D2D1_RECT_F pill = { 640.0f - 140.0f, 672.0f, 640.0f + 140.0f, 702.0f };
        FillRounded(dc, pill, 15.0f, { 0.0f, 0.0f, 0.0f, 0.45f });
        Text(dc, L"Esc / P：ポーズメニュー", m_smallCenterFormat.Get(), pill, kText);
    }

    if (info.pauseAmount <= 0.0f)
    {
        return;
    }

    // ポーズ中：フェードインしながら少し下から上がってくる
    const float t = EaseOutCubic(info.pauseAmount);
    m_opacity = t;
    const float offsetY = (1.0f - t) * 24.0f;

    DrawMenuPanel(dc, info, offsetY);
    DrawInfoPanel(dc, info, offsetY);
}

void PauseMenu::DrawMenuPanel(ID2D1DeviceContext* dc, const UiFrameInfo& info, float offsetY)
{
    const D2D1_RECT_F panel = Offset(kMenuPanel, offsetY);
    FillRounded(dc, panel, 16.0f, kPanel);
    StrokeRounded(dc, panel, 16.0f, kBorder);

    Text(dc, L"PAUSE", m_captionFormat.Get(), { panel.left, panel.top + 18.0f, panel.right, panel.top + 40.0f }, kAccent);
    Text(dc, L"一時停止中", m_titleFormat.Get(), { panel.left, panel.top + 40.0f, panel.right, panel.top + 90.0f }, kText);
    FillRounded(dc, { panel.left + 24.0f, panel.top + 101.0f, panel.right - 24.0f, panel.top + 102.0f }, 0.0f, kBorder);

    for (int i = 0; i < kItemCount; ++i)
    {
        const D2D1_RECT_F row = RowRect(i, offsetY);
        const bool selected = i == m_selected;
        if (selected)
        {
            FillRounded(dc, row, 10.0f, WithAlpha(kAccent, 0.22f));
            FillRounded(dc, { row.left, row.top + 10.0f, row.left + 4.0f, row.bottom - 10.0f }, 2.0f, kAccent);
        }

        const D2D1_RECT_F label = { row.left + 26.0f, row.top, row.right, row.bottom };
        Text(dc, kItemLabels[i], m_itemFormat.Get(), label, selected ? kText : kSubText);

        if (HasValue(i))
        {
            const D2D1_RECT_F value = ValueRect(row);
            const D2D1_COLOR_F arrow = selected ? kAccent : kDimText;
            Text(dc, L"◀", m_valueFormat.Get(), { value.left, value.top, value.left + 28.0f, value.bottom }, arrow);
            Text(dc, L"▶", m_valueFormat.Get(), { value.right - 28.0f, value.top, value.right, value.bottom }, arrow);
            Text(dc, ValueText(i, *info.settings), m_valueFormat.Get(),
                 { value.left + 28.0f, value.top, value.right - 28.0f, value.bottom }, selected ? kText : kSubText);
        }
    }

    Text(dc, L"↑↓：選択　　←→：変更　　Enter：決定　　Esc：ゲームに戻る", m_smallCenterFormat.Get(),
         { 0.0f, panel.bottom + 12.0f, kCanvasWidth, panel.bottom + 38.0f }, kSubText);
}

void PauseMenu::DrawInfoPanel(ID2D1DeviceContext* dc, const UiFrameInfo& info, float offsetY)
{
    const BlurKernel& kernel = *info.kernel;
    const BlurSettings& settings = *info.settings;
    const bool gaussian = kernel.filter == BlurFilter::Gaussian;
    const float factor = static_cast<float>(settings.downsample);

    const D2D1_RECT_F panel = Offset(kInfoPanel, offsetY);
    FillRounded(dc, panel, 12.0f, kPanel);
    StrokeRounded(dc, panel, 12.0f, kBorder);

    // 左側：数値
    const float left = panel.left + 20.0f;
    const float valueLeft = left + 92.0f;
    const float split = kInfoColumnSplit;
    Text(dc, L"ぼかしの詳細", m_headingFormat.Get(), { left, panel.top + 10.0f, split, panel.top + 34.0f }, kAccent);

    const std::wstring sizeText = settings.downsample == 1
        ? std::format(L"{} × {}（縮小なし）", info.workWidth, info.workHeight)
        : std::format(L"{} × {}（1/{} に縮小）", info.workWidth, info.workHeight, settings.downsample);
    const std::wstring timeText = info.blurGpuMs >= 0.0
        ? std::format(L"{:.3f} ms（{}）", info.blurGpuMs, settings.downsample == 1 ? L"横 + 縦" : L"縮小 + 横 + 縦")
        : std::wstring(L"計測中…");

    const std::wstring lines[][2] = {
        { L"フィルタ", gaussian ? L"ガウシアン（中心に近いほど重い）" : L"ボックス（すべて同じ重み）" },
        { L"σ", std::format(L"{:.1f} px（処理解像度で {:.2f} px）", kernel.sigma * factor, kernel.sigma) },
        { L"カーネル", std::format(L"半径 {} → {} タップ × 2 パス（横・縦）", kernel.radius, kernel.radius * 2 + 1) },
        { L"処理解像度", sizeText },
        { L"GPU 時間", timeText },
        { L"GPU", info.adapterName },
    };

    float y = panel.top + 38.0f;
    for (const auto& line : lines)
    {
        Text(dc, line[0], m_smallFormat.Get(), { left, y, valueLeft, y + 21.0f }, kSubText);
        Text(dc, line[1], m_smallFormat.Get(), { valueLeft, y, split - 10.0f, y + 21.0f }, kText);
        y += 21.0f;
    }

    FillRounded(dc, { split, panel.top + 14.0f, split + 1.0f, panel.bottom - 14.0f }, 0.0f, kBorder);

    // 右側：重みのグラフ（横軸 = 中心からの距離 i、縦軸 = 重み）
    const float graphLeft = split + 20.0f;
    const float graphRight = panel.right - 20.0f;
    Text(dc, L"1 パス分の重み", m_headingFormat.Get(), { graphLeft, panel.top + 10.0f, graphRight, panel.top + 34.0f }, kAccent);
    // 中心の重み（ガウシアンはσが大きいほど小さくなる。どちらも合計は 1）
    Text(dc, std::format(L"中心の重み {:.4f}", kernel.weights[0]), m_smallRightFormat.Get(),
         { graphLeft, panel.top + 10.0f, graphRight, panel.top + 34.0f }, kSubText);
    DrawWeightGraph(dc, kernel, { graphLeft, panel.top + 44.0f, graphRight, panel.bottom - 34.0f });

    const wchar_t* caption = gaussian ? L"重み w(i) = exp(−i² / 2σ²) を合計 1 に正規化（白い棒が中心の画素）"
                                      : L"重み w(i) = 1 / (2r + 1)（範囲内を単純に平均。白い棒が中心の画素）";
    Text(dc, caption, m_tinyFormat.Get(), { graphLeft, panel.bottom - 28.0f, graphRight, panel.bottom - 8.0f }, kSubText);
}

void PauseMenu::DrawWeightGraph(ID2D1DeviceContext* dc, const BlurKernel& kernel, const D2D1_RECT_F& area)
{
    const int taps = kernel.radius * 2 + 1;
    const float width = area.right - area.left;
    const float height = area.bottom - area.top;
    const float barWidth = width / static_cast<float>(taps);
    const float gap = barWidth > 4.0f ? 1.0f : 0.0f;
    const float maxWeight = kernel.weights[0];  // ガウシアンは中心が最大、ボックスは全部同じ
    if (maxWeight <= 0.0f)
    {
        return;
    }

    for (int i = -kernel.radius; i <= kernel.radius; ++i)
    {
        const float weight = kernel.weights[std::abs(i)];
        const float barHeight = height * weight / maxWeight;
        const float x = area.left + barWidth * static_cast<float>(i + kernel.radius);
        const D2D1_RECT_F bar = { x + gap * 0.5f, area.bottom - barHeight, x + barWidth - gap * 0.5f, area.bottom };
        FillRounded(dc, bar, 0.0f, i == 0 ? kText : WithAlpha(kAccent, 0.85f));
    }

    // 基準線
    FillRounded(dc, { area.left, area.bottom, area.right, area.bottom + 1.0f }, 0.0f, kBorder);
}

// ---------------------------------------------------------------------------
// 描画の小さなヘルパー（m_opacity でフェードさせる）
// ---------------------------------------------------------------------------
void PauseMenu::FillRounded(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, D2D1_COLOR_F color)
{
    m_brush->SetColor(WithAlpha(color, m_opacity));
    if (radius > 0.0f)
    {
        dc->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), m_brush.Get());
    }
    else
    {
        dc->FillRectangle(rect, m_brush.Get());
    }
}

void PauseMenu::StrokeRounded(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, D2D1_COLOR_F color)
{
    m_brush->SetColor(WithAlpha(color, m_opacity));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), m_brush.Get(), 1.0f);
}

void PauseMenu::Text(ID2D1DeviceContext* dc, const std::wstring& text, IDWriteTextFormat* format,
                     const D2D1_RECT_F& rect, D2D1_COLOR_F color)
{
    m_brush->SetColor(WithAlpha(color, m_opacity));
    dc->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, m_brush.Get());
}
