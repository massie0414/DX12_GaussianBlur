#include "GaussianBlur.h"

#include <algorithm>
#include <cmath>
#include <cstring>

// FxCompile がビルド時に生成するシェーダーバイトコード
#include "BlurHorizontalCS.h"
#include "BlurVerticalCS.h"
#include "DownsampleCS.h"

namespace
{
    // シェーダー側の GROUP_SIZE（1 スレッドグループがぼかす方向に担当する画素数）
    constexpr UINT kBlurGroupSize = 256;
    // DownsampleCS の numthreads
    constexpr UINT kDownsampleGroupSize = 8;

    // ルートパラメーターの番号
    enum RootParameter : UINT
    {
        kRootConstants = 0,  // b0: 半径 / 縮小率
        kRootWeights,        // b1: 重み
        kRootInput,          // t0: 入力テクスチャ
        kRootOutput,         // u0: 出力テクスチャ
        kRootParameterCount
    };
}

// ---------------------------------------------------------------------------
// カーネル（重み）の計算
// ---------------------------------------------------------------------------
BlurKernel BlurKernel::Make(BlurFilter filter, float sigma)
{
    BlurKernel kernel;
    kernel.filter = filter;
    kernel.sigma = sigma;

    if (sigma <= 0.0f)
    {
        kernel.radius = 0;
        kernel.weights[0] = 1.0f;  // ぼかさない（自分自身だけ）
        return kernel;
    }

    if (filter == BlurFilter::Gaussian)
    {
        // ガウス関数 w(i) = exp(-i² / 2σ²)。±3σ の範囲に全体の 99.7% が入るので、そこで打ち切る
        kernel.radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, kMaxRadius);

        float sum = 0.0f;
        for (int i = 0; i <= kernel.radius; ++i)
        {
            const float w = std::exp(-static_cast<float>(i * i) / (2.0f * sigma * sigma));
            kernel.weights[i] = w;
            sum += (i == 0) ? w : 2.0f * w;  // i > 0 は左右 2 か所ぶん
        }
        // 合計が 1 になるように正規化（明るさが変わらないようにする）
        for (int i = 0; i <= kernel.radius; ++i)
        {
            kernel.weights[i] /= sum;
        }
    }
    else
    {
        // ボックスフィルタ：同じぐらいのぼかし量になるよう、分散 r(r+1)/3 が σ² と等しくなる半径を選ぶ
        const float r = (std::sqrt(1.0f + 12.0f * sigma * sigma) - 1.0f) * 0.5f;
        kernel.radius = std::clamp(static_cast<int>(std::lround(r)), 0, kMaxRadius);

        const float w = 1.0f / static_cast<float>(2 * kernel.radius + 1);
        for (int i = 0; i <= kernel.radius; ++i)
        {
            kernel.weights[i] = w;
        }
    }
    return kernel;
}

// ---------------------------------------------------------------------------
// 初期化
// ---------------------------------------------------------------------------
void GaussianBlur::Initialize(ID3D12Device* device, DescriptorHeap& srvHeap, UINT width, UINT height, UINT frameCount)
{
    m_srvHeap = &srvHeap;

    // ルートシグネチャ：3 つのコンピュートシェーダーで共通
    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 1;
    srvRange.BaseShaderRegister = 0;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE uavRange = srvRange;
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;

    D3D12_ROOT_PARAMETER parameters[kRootParameterCount]{};
    parameters[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[kRootConstants].Constants.ShaderRegister = 0;
    parameters[kRootConstants].Constants.Num32BitValues = 4;
    parameters[kRootWeights].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[kRootWeights].Descriptor.ShaderRegister = 1;
    parameters[kRootInput].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[kRootInput].DescriptorTable.NumDescriptorRanges = 1;
    parameters[kRootInput].DescriptorTable.pDescriptorRanges = &srvRange;
    parameters[kRootOutput].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[kRootOutput].DescriptorTable.NumDescriptorRanges = 1;
    parameters[kRootOutput].DescriptorTable.pDescriptorRanges = &uavRange;
    for (D3D12_ROOT_PARAMETER& parameter : parameters)
    {
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }

    D3D12_ROOT_SIGNATURE_DESC rootDesc{};
    rootDesc.NumParameters = kRootParameterCount;
    rootDesc.pParameters = parameters;
    m_rootSignature = CreateRootSignature(device, rootDesc);

    m_downsamplePipeline = CreateComputePipeline(device, m_rootSignature.Get(), ShaderBytecode(g_DownsampleCS));
    m_horizontalPipeline = CreateComputePipeline(device, m_rootSignature.Get(), ShaderBytecode(g_BlurHorizontalCS));
    m_verticalPipeline = CreateComputePipeline(device, m_rootSignature.Get(), ShaderBytecode(g_BlurVerticalCS));

    // 縮小率ごとの作業用テクスチャ（A と B を交互に使う）
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = kFormat;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = kFormat;
    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

    const wchar_t* namesA[kLevelCount] = { L"Blur A (1/1)", L"Blur A (1/2)", L"Blur A (1/4)", L"Blur A (1/8)" };
    const wchar_t* namesB[kLevelCount] = { L"Blur B (1/1)", L"Blur B (1/2)", L"Blur B (1/4)", L"Blur B (1/8)" };
    for (UINT i = 0; i < kLevelCount; ++i)
    {
        const UINT factor = 1u << i;
        Level& level = m_levels[i];
        level.width = DivRoundUp(width, factor);
        level.height = DivRoundUp(height, factor);

        level.texA = CreateTexture2D(device, kFormat, level.width, level.height,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, namesA[i]);
        level.texB = CreateTexture2D(device, kFormat, level.width, level.height,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, namesB[i]);

        level.srvA = srvHeap.Allocate();
        level.uavA = srvHeap.Allocate();
        level.srvB = srvHeap.Allocate();
        level.uavB = srvHeap.Allocate();
        device->CreateShaderResourceView(level.texA.resource.Get(), &srvDesc, srvHeap.Cpu(level.srvA));
        device->CreateUnorderedAccessView(level.texA.resource.Get(), nullptr, &uavDesc, srvHeap.Cpu(level.uavA));
        device->CreateShaderResourceView(level.texB.resource.Get(), &srvDesc, srvHeap.Cpu(level.srvB));
        device->CreateUnorderedAccessView(level.texB.resource.Get(), nullptr, &uavDesc, srvHeap.Cpu(level.uavB));
    }

    // 重み用の定数バッファ（アップロードヒープに置いて、常に Map しておく）
    m_constantBufferStride = AlignUp(sizeof(WeightsConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RESOURCE_DESC bufferDesc = BufferDesc(static_cast<UINT64>(m_constantBufferStride) * frameCount);
    THROW_IF_FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(&m_constantBuffer)));
    m_constantBuffer->SetName(L"Blur Weights");
    const D3D12_RANGE noRead{ 0, 0 };
    THROW_IF_FAILED(m_constantBuffer->Map(0, &noRead, reinterpret_cast<void**>(&m_constantBufferMapped)));
}

UINT GaussianBlur::LevelFromDownsample(int downsample)
{
    switch (downsample)
    {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    default: return 3;
    }
}

// ---------------------------------------------------------------------------
// ぼかしの実行（コマンドの記録）
// ---------------------------------------------------------------------------
GpuTexture& GaussianBlur::Apply(ID3D12GraphicsCommandList* commandList, GpuTexture& source,
                                D3D12_GPU_DESCRIPTOR_HANDLE sourceSrv, const BlurSettings& settings, UINT frameIndex)
{
    m_lastLevel = LevelFromDownsample(settings.downsample);
    Level& level = m_levels[m_lastLevel];
    const UINT factor = 1u << m_lastLevel;

    // σ はフル解像度のピクセル単位で指定されるので、処理解像度に合わせて縮める
    m_kernel = BlurKernel::Make(settings.filter, settings.sigma / static_cast<float>(factor));

    // 重みを定数バッファへ書き込む（このフレーム用の領域）
    WeightsConstants constants{};
    std::memcpy(constants.weights, m_kernel.weights.data(), sizeof(float) * (m_kernel.radius + 1));
    BYTE* destination = m_constantBufferMapped + static_cast<size_t>(m_constantBufferStride) * frameIndex;
    std::memcpy(destination, &constants, sizeof(constants));

    commandList->SetComputeRootSignature(m_rootSignature.Get());
    commandList->SetComputeRootConstantBufferView(
        kRootWeights, m_constantBuffer->GetGPUVirtualAddress() + static_cast<UINT64>(m_constantBufferStride) * frameIndex);

    // (1) 縮小：factor × factor 画素の平均を 1 画素にする
    GpuTexture* input = &source;
    D3D12_GPU_DESCRIPTOR_HANDLE inputSrv = sourceSrv;
    if (factor > 1)
    {
        source.Transition(commandList, kShaderResourceState);
        level.texA.Transition(commandList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        commandList->SetPipelineState(m_downsamplePipeline.Get());
        commandList->SetComputeRoot32BitConstant(kRootConstants, factor, 0);
        commandList->SetComputeRootDescriptorTable(kRootInput, sourceSrv);
        commandList->SetComputeRootDescriptorTable(kRootOutput, m_srvHeap->Gpu(level.uavA));
        commandList->Dispatch(DivRoundUp(level.width, kDownsampleGroupSize), DivRoundUp(level.height, kDownsampleGroupSize), 1);

        input = &level.texA;
        inputSrv = m_srvHeap->Gpu(level.srvA);
    }

    // (2) 横方向のぼかし：input → B
    input->Transition(commandList, kShaderResourceState);
    level.texB.Transition(commandList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    commandList->SetPipelineState(m_horizontalPipeline.Get());
    commandList->SetComputeRoot32BitConstant(kRootConstants, static_cast<UINT>(m_kernel.radius), 0);
    commandList->SetComputeRootDescriptorTable(kRootInput, inputSrv);
    commandList->SetComputeRootDescriptorTable(kRootOutput, m_srvHeap->Gpu(level.uavB));
    commandList->Dispatch(DivRoundUp(level.width, kBlurGroupSize), level.height, 1);

    // (3) 縦方向のぼかし：B → A
    level.texB.Transition(commandList, kShaderResourceState);
    level.texA.Transition(commandList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    commandList->SetPipelineState(m_verticalPipeline.Get());
    commandList->SetComputeRootDescriptorTable(kRootInput, m_srvHeap->Gpu(level.srvB));
    commandList->SetComputeRootDescriptorTable(kRootOutput, m_srvHeap->Gpu(level.uavA));
    commandList->Dispatch(level.width, DivRoundUp(level.height, kBlurGroupSize), 1);

    return level.texA;
}

D3D12_GPU_DESCRIPTOR_HANDLE GaussianBlur::ResultSrv() const
{
    return m_srvHeap->Gpu(m_levels[m_lastLevel].srvA);
}
