// 分離可能ガウシアンブラー（コンピュートシェーダー）
//
// 2 次元のガウス関数 G(x, y) = G(x)・G(y) は横方向と縦方向の積に分けられる（分離可能）。
// そのため、半径 r のぼかしを (2r+1)² 回ではなく「横 (2r+1) 回 → 縦 (2r+1) 回」の読み込みで計算できる。
// BlurHorizontalCS.hlsl / BlurVerticalCS.hlsl が BLUR_HORIZONTAL / BLUR_VERTICAL を定義してこのファイルを読み込む。

#define GROUP_SIZE 256  // 1 スレッドグループが担当する画素数（ぼかす方向に並ぶ）
#define MAX_RADIUS 96   // 半径の上限（C++ 側の BlurKernel::kMaxRadius と一致させる）

// ルート定数
cbuffer BlurParams : register(b0)
{
    int gRadius;  // 片側の半径 r（0 〜 MAX_RADIUS）
};

// 重み：中心から i 画素離れた画素の重みが gWeights[i / 4][i % 4]。
// cbuffer の配列は要素ごとに 16 バイト境界に置かれるため、float4 に 4 つずつ詰めている。
cbuffer BlurWeights : register(b1)
{
    float4 gWeights[(MAX_RADIUS + 1 + 3) / 4];
};

Texture2D<float4>   gInput  : register(t0);
RWTexture2D<float4> gOutput : register(u0);

// グループ内で共有するキャッシュ：担当する GROUP_SIZE 画素 + 前後にはみ出す r 画素ずつ。
// 各画素を (2r+1) 回テクスチャから読む代わりに、1 回だけ読んでここから何度も使う。
groupshared float4 gCache[GROUP_SIZE + 2 * MAX_RADIUS];

float Weight(int i)
{
    return gWeights[i >> 2][i & 3];
}

#if defined(BLUR_HORIZONTAL)
static const int2 kAxis = int2(1, 0);
#define THREADS_X GROUP_SIZE
#define THREADS_Y 1
#elif defined(BLUR_VERTICAL)
static const int2 kAxis = int2(0, 1);
#define THREADS_X 1
#define THREADS_Y GROUP_SIZE
#else
#error "BLUR_HORIZONTAL or BLUR_VERTICAL must be defined"
#endif

[numthreads(THREADS_X, THREADS_Y, 1)]
void main(int3 groupThreadId : SV_GroupThreadID, int3 dispatchThreadId : SV_DispatchThreadID)
{
    uint width, height;
    gInput.GetDimensions(width, height);
    const int2 maxCoord = int2(width, height) - 1;

    const int  t = dot(groupThreadId.xy, kAxis);  // グループ内での位置（0 〜 GROUP_SIZE-1）
    const int2 p = dispatchThreadId.xy;           // このスレッドが担当する画素

    // (1) 自分の画素をキャッシュに読み込む。画像の外は一番近い端の画素を使う（クランプ）
    gCache[t + gRadius] = gInput[(uint2)clamp(p, int2(0, 0), maxCoord)];

    // (2) グループの先頭 r スレッドは手前側、末尾 r スレッドは奥側にはみ出す画素も読む
    if (t < gRadius)
    {
        gCache[t] = gInput[(uint2)clamp(p - gRadius * kAxis, int2(0, 0), maxCoord)];
    }
    if (t >= GROUP_SIZE - gRadius)
    {
        gCache[t + 2 * gRadius] = gInput[(uint2)clamp(p + gRadius * kAxis, int2(0, 0), maxCoord)];
    }

    // グループ内の全スレッドが読み込みを終えるまで待つ
    GroupMemoryBarrierWithGroupSync();

    // (3) 重み付き平均。左右（上下）対称なので ±i の画素に同じ重みを掛ける
    const int center = t + gRadius;
    float4 sum = Weight(0) * gCache[center];
    for (int i = 1; i <= gRadius; ++i)
    {
        sum += Weight(i) * (gCache[center - i] + gCache[center + i]);
    }

    if (all(p <= maxCoord))
    {
        gOutput[(uint2)p] = sum;
    }
}
