#pragma once

// D3D11On12 + Direct2D / DirectWrite で、D3D12 のバックバッファに文字や図形を重ねて描く。
//
// D3D12 だけで文字を描くにはフォントのテクスチャを自前で用意する必要があるため、
// D3D11On12 で D3D12 のバックバッファを D3D11 のリソースとして「ラップ」し、
// その上に Direct2D で描画している（Microsoft の D3D1211on12 サンプルと同じ方法）。

#include "D3D12Helpers.h"

#include <d2d1_1.h>
#include <d3d11on12.h>
#include <dwrite.h>

#include <vector>

class UiOverlay
{
public:
    UiOverlay() = default;
    ~UiOverlay();
    UiOverlay(const UiOverlay&) = delete;
    UiOverlay& operator=(const UiOverlay&) = delete;

    void Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* const* backBuffers,
                    UINT backBufferCount, bool enableDebugLayer);
    void Shutdown();

    // backBufferIndex のバックバッファ（RENDER_TARGET 状態）への描画を始める。
    // scale は UI 座標（1280×720 基準）からピクセルへの倍率。
    ID2D1DeviceContext* BeginDraw(UINT backBufferIndex, float scale);

    // 描画を終える。バックバッファは PRESENT 状態に戻り、描画コマンドは D3D12 のキューへ送られる。
    void EndDraw();

    ID2D1DeviceContext* Context() const { return m_d2dContext.Get(); }
    IDWriteFactory* DWrite() const { return m_dwriteFactory.Get(); }

private:
    ComPtr<ID3D11DeviceContext> m_d3d11Context;
    ComPtr<ID3D11On12Device>    m_d3d11On12Device;
    ComPtr<ID2D1Factory1>       m_d2dFactory;
    ComPtr<ID2D1Device>         m_d2dDevice;
    ComPtr<ID2D1DeviceContext>  m_d2dContext;
    ComPtr<IDWriteFactory>      m_dwriteFactory;

    std::vector<ComPtr<ID3D11Resource>> m_wrappedBackBuffers;  // D3D11 から見たバックバッファ
    std::vector<ComPtr<ID2D1Bitmap1>>   m_renderTargets;       // Direct2D の描画先

    UINT m_currentIndex = 0;
};
