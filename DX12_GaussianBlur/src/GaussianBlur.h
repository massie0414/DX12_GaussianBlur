#pragma once

// 分離可能ガウシアンブラー（コンピュートシェーダー版）
//
//   元画像 ──(縮小)──▶ A ──(横ぼかし)──▶ B ──(縦ぼかし)──▶ A（結果）
//
// 2 次元のガウス関数は G(x, y) = G(x)·G(y) と横・縦の積に分けられるので、
// 半径 r のぼかしを (2r+1)² 回ではなく 2×(2r+1) 回の読み込みで計算できる。

#include "D3D12Helpers.h"

#include <array>

// ぼかしに使うフィルタ
enum class BlurFilter
{
    Gaussian,  // 中心に近い画素ほど大きな重み（ガウス関数）
    Box,       // 範囲内の画素を同じ重みで平均する（比較用）
};

// ユーザーが調整するぼかしの設定
struct BlurSettings
{
    float      sigma = 10.0f;     // ぼかしの強さ σ（フル解像度のピクセル単位）
    int        downsample = 2;    // 縮小率（1, 2, 4, 8）。縮小してからぼかすと軽く、同じσでも見た目はほぼ同じ
    BlurFilter filter = BlurFilter::Gaussian;
};

// 1 次元のぼかしカーネル（左右対称なので片側だけ持つ）
struct BlurKernel
{
    static constexpr int kMaxRadius = 96;  // シェーダー側の MAX_RADIUS と一致させる

    BlurFilter filter = BlurFilter::Gaussian;
    float sigma = 0.0f;   // 処理解像度でのσ（ピクセル）
    int   radius = 0;     // 片側の半径 r。1 パスで 2r+1 画素を読む
    std::array<float, kMaxRadius + 1> weights{};  // weights[i] = 中心から i 画素離れた画素の重み

    static BlurKernel Make(BlurFilter filter, float sigma);
};

class GaussianBlur
{
public:
    static constexpr UINT kLevelCount = 4;  // 縮小率 1/1, 1/2, 1/4, 1/8 の作業用テクスチャ
    static constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

    // width / height はぼかす元画像（フル解像度）のサイズ
    void Initialize(ID3D12Device* device, DescriptorHeap& srvHeap, UINT width, UINT height, UINT frameCount);

    // source（kShaderResourceState で読める状態）をぼかすコマンドを記録し、結果のテクスチャを返す。
    // 呼び出し前に srvHeap をコマンドリストに設定しておくこと。
    GpuTexture& Apply(ID3D12GraphicsCommandList* commandList, GpuTexture& source,
                      D3D12_GPU_DESCRIPTOR_HANDLE sourceSrv, const BlurSettings& settings, UINT frameIndex);

    // 直前の Apply の結果（SRV）と、使ったカーネル・処理解像度
    D3D12_GPU_DESCRIPTOR_HANDLE ResultSrv() const;
    const BlurKernel& LastKernel() const { return m_kernel; }
    UINT LastWidth() const { return m_levels[m_lastLevel].width; }
    UINT LastHeight() const { return m_levels[m_lastLevel].height; }

private:
    // 定数バッファ b1：重みを float4 に 4 つずつ詰める（HLSL の cbuffer 配列は要素ごとに 16 バイト境界のため）
    struct WeightsConstants
    {
        float weights[(BlurKernel::kMaxRadius + 1 + 3) / 4 * 4];
    };

    struct Level
    {
        UINT width = 0;
        UINT height = 0;
        GpuTexture texA;
        GpuTexture texB;
        UINT srvA = 0, uavA = 0, srvB = 0, uavB = 0;
    };

    static UINT LevelFromDownsample(int downsample);

    DescriptorHeap* m_srvHeap = nullptr;

    ComPtr<ID3D12RootSignature> m_rootSignature;
    ComPtr<ID3D12PipelineState> m_downsamplePipeline;
    ComPtr<ID3D12PipelineState> m_horizontalPipeline;
    ComPtr<ID3D12PipelineState> m_verticalPipeline;

    std::array<Level, kLevelCount> m_levels;

    ComPtr<ID3D12Resource> m_constantBuffer;   // フレームごとに別の領域を使う（CPU が書き換えても GPU と衝突しない）
    BYTE* m_constantBufferMapped = nullptr;
    UINT  m_constantBufferStride = 0;

    BlurKernel m_kernel;
    UINT       m_lastLevel = 0;
};
