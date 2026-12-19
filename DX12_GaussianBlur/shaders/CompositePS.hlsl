// 元のゲーム画面と、ぼかしたゲーム画面を合成してバックバッファへ書く。
// バックバッファの RTV は sRGB なので、ここではリニアな色のまま出力すればよい。
#include "Fullscreen.hlsli"

cbuffer CompositeConstants : register(b0)
{
    float3 gTint;   // ぼかした画面に掛ける色（暗くしてメニューの文字を読みやすくする）
    float  gBlend;  // 0: 元の画面 〜 1: ぼかした画面
};

Texture2D<float4> gScene   : register(t0);
Texture2D<float4> gBlurred : register(t1);  // 縮小バッファの場合は小さいテクスチャ
SamplerState      gLinearClamp : register(s0);

float4 main(FullscreenVSOutput input) : SV_Target
{
    float3 color = gScene.SampleLevel(gLinearClamp, input.uv, 0.0f).rgb;

    if (gBlend > 0.0f)
    {
        // 縮小バッファでぼかした結果も、バイリニア補間で画面サイズに拡大される
        const float3 blurred = gBlurred.SampleLevel(gLinearClamp, input.uv, 0.0f).rgb * gTint;
        color = lerp(color, blurred, gBlend);
    }
    return float4(color, 1.0f);
}
