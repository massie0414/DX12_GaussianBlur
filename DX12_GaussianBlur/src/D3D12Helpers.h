#pragma once

// D3D12 を使うための小さなヘルパー群（d3dx12.h を使わずに済ませるための最小限のもの）

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <climits>
#include <cstdio>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// エラー処理
// ---------------------------------------------------------------------------

inline void ThrowIfFailedImpl(HRESULT hr, const char* expression, const char* file, int line)
{
    if (FAILED(hr))
    {
        char message[1024];
        sprintf_s(message, "HRESULT 0x%08X\n%s\n%s(%d)", static_cast<unsigned>(hr), expression, file, line);
        throw std::runtime_error(message);
    }
}

// HRESULT が失敗なら、式とファイル・行番号を含む例外を投げる
#define THROW_IF_FAILED(expression) ThrowIfFailedImpl((expression), #expression, __FILE__, __LINE__)

constexpr UINT AlignUp(UINT value, UINT alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr UINT DivRoundUp(UINT value, UINT divisor) { return (value + divisor - 1) / divisor; }

// ピクセルシェーダーとコンピュートシェーダーの両方から読める状態
constexpr D3D12_RESOURCE_STATES kShaderResourceState =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// ---------------------------------------------------------------------------
// 構造体の初期化ヘルパー
// ---------------------------------------------------------------------------

inline D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = type;
    properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    properties.CreationNodeMask = 1;
    properties.VisibleNodeMask = 1;
    return properties;
}

inline D3D12_RESOURCE_DESC BufferDesc(UINT64 size)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

inline D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT format, UINT width, UINT height, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = flags;
    return desc;
}

inline D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

// FxCompile が生成したヘッダー（const BYTE g_Xxx[] = {...}）からシェーダーバイトコードを作る
template <size_t N>
D3D12_SHADER_BYTECODE ShaderBytecode(const BYTE (&code)[N])
{
    return { code, N };
}

// ---------------------------------------------------------------------------
// 現在のリソース状態を覚えておき、必要なときだけバリアを張るテクスチャ
// ---------------------------------------------------------------------------
struct GpuTexture
{
    ComPtr<ID3D12Resource> resource;
    D3D12_RESOURCE_STATES  state = D3D12_RESOURCE_STATE_COMMON;
    UINT width = 0;
    UINT height = 0;

    void Transition(ID3D12GraphicsCommandList* commandList, D3D12_RESOURCE_STATES newState)
    {
        if (state == newState)
        {
            return;
        }
        const D3D12_RESOURCE_BARRIER barrier = TransitionBarrier(resource.Get(), state, newState);
        commandList->ResourceBarrier(1, &barrier);
        state = newState;
    }
};

inline GpuTexture CreateTexture2D(ID3D12Device* device, DXGI_FORMAT format, UINT width, UINT height,
                                  D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initialState, const wchar_t* name)
{
    GpuTexture texture;
    const D3D12_HEAP_PROPERTIES heap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc = Texture2DDesc(format, width, height, flags);
    THROW_IF_FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr,
                                                    IID_PPV_ARGS(&texture.resource)));
    texture.resource->SetName(name);
    texture.state = initialState;
    texture.width = width;
    texture.height = height;
    return texture;
}

// ---------------------------------------------------------------------------
// ディスクリプタヒープ（先頭から順に割り当てるだけの単純なもの）
// ---------------------------------------------------------------------------
class DescriptorHeap
{
public:
    void Initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT capacity, bool shaderVisible)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = type;
        desc.NumDescriptors = capacity;
        desc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        THROW_IF_FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap)));
        m_increment = device->GetDescriptorHandleIncrementSize(type);
        m_capacity = capacity;
        m_count = 0;
    }

    UINT Allocate()
    {
        if (m_count >= m_capacity)
        {
            throw std::runtime_error("ディスクリプタヒープの容量が足りません");
        }
        return m_count++;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index) const
    {
        D3D12_CPU_DESCRIPTOR_HANDLE handle = m_heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(index) * m_increment;
        return handle;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index) const
    {
        D3D12_GPU_DESCRIPTOR_HANDLE handle = m_heap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(index) * m_increment;
        return handle;
    }

    ID3D12DescriptorHeap* Get() const { return m_heap.Get(); }

private:
    ComPtr<ID3D12DescriptorHeap> m_heap;
    UINT m_increment = 0;
    UINT m_capacity = 0;
    UINT m_count = 0;
};

// ---------------------------------------------------------------------------
// ルートシグネチャ・パイプラインの作成
// ---------------------------------------------------------------------------

inline ComPtr<ID3D12RootSignature> CreateRootSignature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC& desc)
{
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;
    const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
    if (FAILED(hr))
    {
        std::string message = "ルートシグネチャのシリアライズに失敗しました";
        if (error)
        {
            message += "\n";
            message.append(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize());
        }
        throw std::runtime_error(message);
    }

    ComPtr<ID3D12RootSignature> rootSignature;
    THROW_IF_FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                IID_PPV_ARGS(&rootSignature)));
    return rootSignature;
}

// フルスクリーン三角形を描くためのパイプライン設定（深度なし・ブレンドなし・カリングなし）
inline D3D12_GRAPHICS_PIPELINE_STATE_DESC FullscreenPipelineDesc(ID3D12RootSignature* rootSignature,
                                                                 D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps,
                                                                 DXGI_FORMAT renderTargetFormat)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rootSignature;
    desc.VS = vs;
    desc.PS = ps;

    D3D12_RENDER_TARGET_BLEND_DESC& blend = desc.BlendState.RenderTarget[0];
    blend.BlendEnable = FALSE;
    blend.LogicOpEnable = FALSE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_ZERO;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;

    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;

    D3D12_DEPTH_STENCIL_DESC& depth = desc.DepthStencilState;
    depth.DepthEnable = FALSE;
    depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    depth.StencilEnable = FALSE;
    depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    const D3D12_DEPTH_STENCILOP_DESC stencilOp = {
        D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS };
    depth.FrontFace = stencilOp;
    depth.BackFace = stencilOp;

    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = renderTargetFormat;
    desc.SampleDesc.Count = 1;
    return desc;
}

inline ComPtr<ID3D12PipelineState> CreateComputePipeline(ID3D12Device* device, ID3D12RootSignature* rootSignature,
                                                         D3D12_SHADER_BYTECODE cs)
{
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rootSignature;
    desc.CS = cs;
    ComPtr<ID3D12PipelineState> pipeline;
    THROW_IF_FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)));
    return pipeline;
}
