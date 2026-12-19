// 頂点バッファを使わず、SV_VertexID だけで画面全体を覆う大きな三角形を作る
#include "Fullscreen.hlsli"

FullscreenVSOutput main(uint vertexId : SV_VertexID)
{
    FullscreenVSOutput output;
    // vertexId: 0 → uv (0,0), 1 → uv (2,0), 2 → uv (0,2)
    output.uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(output.uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return output;
}
