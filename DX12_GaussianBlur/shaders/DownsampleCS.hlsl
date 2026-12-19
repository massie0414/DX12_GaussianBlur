// 縮小バッファの作成：factor × factor 画素の平均を 1 画素にする。
// 縮小してからぼかすと、同じ見た目のぼかしを少ない画素数・小さい半径で計算できる。

cbuffer DownsampleParams : register(b0)
{
    uint gFactor;  // 縮小率（2, 4, 8）
};

Texture2D<float4>   gInput  : register(t0);
RWTexture2D<float4> gOutput : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint outWidth, outHeight;
    gOutput.GetDimensions(outWidth, outHeight);
    if (id.x >= outWidth || id.y >= outHeight)
    {
        return;
    }

    uint inWidth, inHeight;
    gInput.GetDimensions(inWidth, inHeight);
    const uint2 maxCoord = uint2(inWidth, inHeight) - 1;
    const uint2 base = id.xy * gFactor;

    float4 sum = 0.0f;
    for (uint y = 0; y < gFactor; ++y)
    {
        for (uint x = 0; x < gFactor; ++x)
        {
            sum += gInput[min(base + uint2(x, y), maxCoord)];
        }
    }
    gOutput[id.xy] = sum / (float)(gFactor * gFactor);
}
