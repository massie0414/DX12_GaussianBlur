// フルスクリーン三角形の頂点シェーダー出力（ScenePS / CompositePS と共有）
struct FullscreenVSOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;  // 左上 (0,0) 〜 右下 (1,1)
};
