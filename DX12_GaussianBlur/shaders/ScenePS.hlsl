// 「ゲーム画面」の代わりになるシーン。
// 画素ごとにレイを飛ばして、チェック柄の床と弾む球を描く（簡易レイトレーシング）。
// その上にゲームの HUD（体力ゲージ・タイマー・レーダー・照準）を重ねる。
// 細かい模様や輪郭がはっきりしたものが多いほど、ぼかしの効果がわかりやすい。
#include "Fullscreen.hlsli"

cbuffer SceneConstants : register(b0)
{
    float  gTime;        // ゲーム内の経過時間（秒）。ポーズ中は進まない
    float  gAspect;      // 画面の縦横比（幅 / 高さ）
    float2 gResolution;  // 画面サイズ（ピクセル）
};

static const float PI = 3.14159265f;
static const int   kSphereCount = 6;
static const int   kFloorId = 100;
static const float3 kSunDirection = float3(-0.5535f, 0.7547f, -0.3522f);  // 太陽の方向（正規化済み）
static const float3 kSunColor = float3(1.30f, 1.20f, 1.05f);
static const float3 kFogColor = float3(0.42f, 0.55f, 0.75f);

// 球のパラメーター（軌道の半径, 回る速さ, 球の半径, 弾む速さ）
static const float4 kSphereParams[kSphereCount] =
{
    float4(2.4f,  0.50f, 0.55f, 2.2f),
    float4(3.8f, -0.32f, 0.75f, 1.6f),
    float4(1.2f,  0.85f, 0.40f, 2.8f),
    float4(5.0f,  0.24f, 0.90f, 1.3f),
    float4(3.1f, -0.60f, 0.50f, 2.5f),
    float4(6.0f, -0.18f, 0.65f, 1.9f),
};

// 球の色（リニア空間）
static const float3 kSphereColors[kSphereCount] =
{
    float3(0.80f, 0.06f, 0.04f),  // 赤
    float3(0.90f, 0.50f, 0.02f),  // オレンジ
    float3(0.06f, 0.55f, 0.12f),  // 緑
    float3(0.03f, 0.18f, 0.85f),  // 青
    float3(0.45f, 0.05f, 0.75f),  // 紫
    float3(0.85f, 0.85f, 0.85f),  // 白
};

// ---------------------------------------------------------------------------
// ワールド（レイトレーシング）
// ---------------------------------------------------------------------------

// i 番目の球（xyz: 中心, w: 半径）。円を描いて回りながら弾む
float4 GetSphere(int i)
{
    const float4 param = kSphereParams[i];
    const float  phase = i * (2.0f * PI / kSphereCount);
    const float  angle = gTime * param.y + phase;
    const float  hop = abs(sin(gTime * param.w + phase)) * 1.2f;
    return float4(cos(angle) * param.x, param.z + hop, sin(angle) * param.x, param.z);
}

// カメラはステージの周りをゆっくり回る
void GetCamera(out float3 position, out float3 forward, out float3 right, out float3 up)
{
    const float angle = gTime * 0.15f + 0.6f;
    position = float3(sin(angle) * 9.5f, 3.4f, cos(angle) * 9.5f);
    forward = normalize(float3(0.0f, 0.9f, 0.0f) - position);
    right = normalize(cross(forward, float3(0.0f, 1.0f, 0.0f)));
    up = cross(right, forward);
}

struct Hit
{
    float  t;       // レイの始点からの距離
    float3 normal;
    int    id;      // -1: 何もない（空）, 0〜: 球, kFloorId: 床
};

Hit TraceScene(float3 origin, float3 direction)
{
    Hit hit;
    hit.t = 1e9f;
    hit.normal = float3(0.0f, 1.0f, 0.0f);
    hit.id = -1;

    // 床（y = 0 の平面）
    if (direction.y < -1e-4f)
    {
        const float t = -origin.y / direction.y;
        if (t > 1e-3f)
        {
            hit.t = t;
            hit.id = kFloorId;
        }
    }

    // 球
    [unroll]
    for (int i = 0; i < kSphereCount; ++i)
    {
        const float4 sphere = GetSphere(i);
        const float3 oc = origin - sphere.xyz;
        const float  b = dot(oc, direction);
        const float  c = dot(oc, oc) - sphere.w * sphere.w;
        const float  h = b * b - c;
        if (h > 0.0f)
        {
            const float t = -b - sqrt(h);
            if (t > 1e-3f && t < hit.t)
            {
                hit.t = t;
                hit.normal = normalize(origin + direction * t - sphere.xyz);
                hit.id = i;
            }
        }
    }
    return hit;
}

// 太陽方向へのやわらかい影。光線が球の中心に最も近づく距離から半影を近似する
float SoftShadow(float3 p, float3 lightDirection)
{
    float shadow = 1.0f;
    [unroll]
    for (int i = 0; i < kSphereCount; ++i)
    {
        const float4 sphere = GetSphere(i);
        const float3 toCenter = sphere.xyz - p;
        const float  along = dot(toCenter, lightDirection);
        if (along > 0.0f)
        {
            const float distance = length(toCenter - lightDirection * along);
            const float penumbra = 0.05f * along + 0.02f;  // 遠い物体の影ほどぼける
            shadow = min(shadow, smoothstep(sphere.w - penumbra, sphere.w + penumbra, distance));
        }
    }
    return shadow;
}

// 球による遮蔽（接地しているところを暗くする簡易アンビエントオクルージョン）
float SphereOcclusion(float3 p, float3 n)
{
    float occlusion = 1.0f;
    [unroll]
    for (int i = 0; i < kSphereCount; ++i)
    {
        const float4 sphere = GetSphere(i);
        const float3 v = sphere.xyz - p;
        const float  len = length(v);
        occlusion *= 1.0f - saturate(dot(n, v / len)) * (sphere.w * sphere.w) / (len * len);
    }
    return occlusion;
}

float3 SkyColor(float3 direction)
{
    const float y = saturate(direction.y);
    float3 sky = lerp(float3(0.42f, 0.55f, 0.75f), float3(0.05f, 0.16f, 0.48f), sqrt(y));
    const float sun = saturate(dot(direction, kSunDirection));
    sky += kSunColor * (pow(sun, 900.0f) * 8.0f + pow(sun, 10.0f) * 0.2f);
    return sky;
}

// 床：チェック柄 + 光るリング
float3 FloorAlbedo(float3 p, float distance, out float3 emissive)
{
    const float2 cell = floor(p.xz);
    float checker = fmod(abs(cell.x + cell.y), 2.0f);
    checker = lerp(checker, 0.5f, saturate(distance / 35.0f));  // 遠くはモアレ防止のため平均の色に近づける
    const float3 albedo = lerp(float3(0.03f, 0.035f, 0.05f), float3(0.55f, 0.57f, 0.60f), checker);

    // ステージの境界を示す光るリング
    const float ring = abs(length(p.xz) - 7.0f);
    emissive = float3(0.1f, 0.9f, 1.4f) * (1.0f - smoothstep(0.03f, 0.08f, ring)) * (1.0f - saturate(distance / 40.0f));
    return albedo;
}

float3 ShadeHit(float3 origin, float3 direction, Hit hit, out float reflectivity)
{
    const float3 p = origin + direction * hit.t;
    const float3 n = hit.normal;

    float3 albedo;
    float3 emissive = 0.0f;
    float  specularPower;
    float  specularStrength;
    float  minReflectivity;
    float  maxReflectivity;
    if (hit.id == kFloorId)
    {
        albedo = FloorAlbedo(p, hit.t, emissive);
        specularPower = 40.0f;
        specularStrength = 0.2f;
        minReflectivity = 0.04f;
        maxReflectivity = 0.35f;
    }
    else
    {
        albedo = kSphereColors[hit.id];
        specularPower = 120.0f;
        specularStrength = 1.0f;
        minReflectivity = 0.08f;
        maxReflectivity = 0.6f;
    }

    const float  shadow = SoftShadow(p + n * 1e-3f, kSunDirection);
    const float  nDotL = saturate(dot(n, kSunDirection));
    const float  occlusion = SphereOcclusion(p, n);
    const float3 halfVector = normalize(kSunDirection - direction);
    const float  specular = pow(saturate(dot(n, halfVector)), specularPower) * specularStrength * nDotL * shadow;
    const float3 ambient = lerp(float3(0.10f, 0.08f, 0.07f), float3(0.16f, 0.22f, 0.32f), n.y * 0.5f + 0.5f);

    float3 color = albedo * (kSunColor * nDotL * shadow + ambient * occlusion) + kSunColor * specular + emissive;

    // フレネル：浅い角度で見るほど映り込みが強くなる
    const float fresnel = pow(1.0f - saturate(dot(-direction, n)), 5.0f);
    reflectivity = lerp(minReflectivity, maxReflectivity, fresnel);

    // 霧
    const float fog = 1.0f - exp(-hit.t * 0.03f);
    color = lerp(color, kFogColor, fog);
    reflectivity *= 1.0f - fog;
    return color;
}

float3 RenderWorld(float2 pixel)
{
    float2 ndc = pixel / gResolution * 2.0f - 1.0f;
    ndc.y = -ndc.y;

    float3 cameraPosition, forward, right, up;
    GetCamera(cameraPosition, forward, right, up);

    float3 origin = cameraPosition;
    float3 direction = normalize(forward * 1.9f + right * (ndc.x * gAspect) + up * ndc.y);

    // 1 回だけ反射を追跡する
    float3 color = 0.0f;
    float  throughput = 1.0f;
    [loop]
    for (int bounce = 0; bounce < 2; ++bounce)
    {
        const Hit hit = TraceScene(origin, direction);
        if (hit.id < 0)
        {
            color += throughput * SkyColor(direction);
            break;
        }

        float reflectivity;
        const float3 shaded = ShadeHit(origin, direction, hit, reflectivity);
        if (bounce == 1)
        {
            reflectivity = 0.0f;  // 反射先ではそれ以上反射させない
        }
        color += throughput * (1.0f - reflectivity) * shaded;
        throughput *= reflectivity;

        origin = origin + direction * hit.t + hit.normal * 1e-3f;
        direction = reflect(direction, hit.normal);
    }
    return color;
}

// ---------------------------------------------------------------------------
// HUD（1280×720 を基準にした座標で描く）
// ---------------------------------------------------------------------------

float SdBox(float2 p, float2 halfSize)
{
    const float2 d = abs(p) - halfSize;
    return length(max(d, 0.0f)) + min(max(d.x, d.y), 0.0f);
}

float SdRoundBox(float2 p, float2 center, float2 halfSize, float radius)
{
    return SdBox(p - center, halfSize - radius) - radius;
}

// 符号付き距離 → 被覆率（1 画素ぶんの幅で滑らかに切り替えてアンチエイリアスする）
float Coverage(float distance, float pixelSize)
{
    return saturate(0.5f - distance / pixelSize);
}

void Over(inout float3 color, float3 layer, float alpha)
{
    color = lerp(color, layer, saturate(alpha));
}

// 7 セグメント表示（a〜g）の点灯パターン
static const uint kSegments[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

// 7 セグメントの数字までの距離。p は数字のローカル座標（幅 1 × 高さ 2、左下が原点、上が +y）
float SdDigit(float2 p, uint digit)
{
    const uint   mask = kSegments[digit];
    const float2 horizontal = float2(0.30f, 0.08f);
    const float2 vertical = float2(0.08f, 0.32f);
    float d = 1e9f;
    if (mask & 0x01) d = min(d, SdBox(p - float2(0.5f, 2.0f), horizontal));  // a（上）
    if (mask & 0x02) d = min(d, SdBox(p - float2(1.0f, 1.5f), vertical));    // b（右上）
    if (mask & 0x04) d = min(d, SdBox(p - float2(1.0f, 0.5f), vertical));    // c（右下）
    if (mask & 0x08) d = min(d, SdBox(p - float2(0.5f, 0.0f), horizontal));  // d（下）
    if (mask & 0x10) d = min(d, SdBox(p - float2(0.0f, 0.5f), vertical));    // e（左下）
    if (mask & 0x20) d = min(d, SdBox(p - float2(0.0f, 1.5f), vertical));    // f（左上）
    if (mask & 0x40) d = min(d, SdBox(p - float2(0.5f, 1.0f), horizontal));  // g（中央）
    return d;
}

// 左上が topLeft、幅 size（高さ 2×size）の数字までの距離（ピクセル単位）
float SdDigitAt(float2 px, float2 topLeft, float size, uint digit)
{
    const float2 p = float2(px.x - topLeft.x, topLeft.y + 2.0f * size - px.y) / size;
    return SdDigit(p, digit) * size;
}

// 目盛り付きのゲージ
void DrawGauge(inout float3 color, float2 px, float pixelSize, float2 center, float2 halfSize, float value,
               float3 emptyColor, float3 fullColor)
{
    Over(color, float3(0.01f, 0.01f, 0.012f), Coverage(SdRoundBox(px, center, halfSize, 4.0f), pixelSize) * 0.85f);

    const float  inner = Coverage(SdRoundBox(px, center, halfSize - 2.0f, 3.0f), pixelSize);
    const float  fillRight = center.x - halfSize.x + 2.0f * halfSize.x * value;
    const float  fill = inner * saturate((fillRight - px.x) / pixelSize + 0.5f);
    const float3 barColor = lerp(emptyColor, fullColor, value) * (1.0f + 0.35f * saturate((center.y - px.y) / halfSize.y));
    Over(color, barColor, fill);

    // 10% ごとの目盛り
    const float spacing = halfSize.x * 0.2f;
    const float tick = abs(frac((px.x - (center.x - halfSize.x)) / spacing + 0.5f) - 0.5f) * spacing;
    Over(color, float3(0.0f, 0.0f, 0.0f), Coverage(tick - 0.6f, pixelSize) * inner * 0.45f);
}

float3 DrawHud(float3 color, float2 px, float pixelSize, float canvasWidth)
{
    // --- 体力・エネルギーのゲージ（左上） ---
    {
        Over(color, float3(0.0f, 0.0f, 0.0f), Coverage(SdRoundBox(px, float2(178.0f, 52.0f), float2(154.0f, 36.0f), 10.0f), pixelSize) * 0.5f);

        const float health = 0.68f + 0.06f * sin(gTime * 1.1f);
        const float energy = 0.45f + 0.35f * (0.5f + 0.5f * sin(gTime * 0.7f));
        Over(color, float3(0.95f, 0.08f, 0.10f), Coverage(SdRoundBox(px, float2(46.0f, 38.0f), float2(8.0f, 8.0f), 3.0f), pixelSize));
        Over(color, float3(0.10f, 0.45f, 1.00f), Coverage(SdRoundBox(px, float2(46.0f, 66.0f), float2(8.0f, 8.0f), 3.0f), pixelSize));
        DrawGauge(color, px, pixelSize, float2(196.0f, 38.0f), float2(118.0f, 9.0f), health,
                  float3(0.90f, 0.10f, 0.05f), float3(0.15f, 0.85f, 0.25f));
        DrawGauge(color, px, pixelSize, float2(196.0f, 66.0f), float2(118.0f, 9.0f), energy,
                  float3(0.10f, 0.30f, 0.90f), float3(0.20f, 0.80f, 1.00f));
    }

    // --- 経過時間（上中央、7 セグメント表示） ---
    {
        const float cx = canvasWidth * 0.5f;
        Over(color, float3(0.0f, 0.0f, 0.0f), Coverage(SdRoundBox(px, float2(cx, 40.0f), float2(70.0f, 26.0f), 10.0f), pixelSize) * 0.5f);

        const uint  total = (uint)gTime;
        const uint  minutes = (total / 60) % 100;
        const uint  seconds = total % 60;
        const float size = 13.0f;
        const float top = 27.0f;
        float d = 1e9f;
        d = min(d, SdDigitAt(px, float2(cx - 52.0f, top), size, minutes / 10));
        d = min(d, SdDigitAt(px, float2(cx - 30.0f, top), size, minutes % 10));
        d = min(d, SdRoundBox(px, float2(cx, top + 8.0f), float2(2.2f, 2.2f), 1.0f));   // コロン
        d = min(d, SdRoundBox(px, float2(cx, top + 18.0f), float2(2.2f, 2.2f), 1.0f));
        d = min(d, SdDigitAt(px, float2(cx + 17.0f, top), size, seconds / 10));
        d = min(d, SdDigitAt(px, float2(cx + 39.0f, top), size, seconds % 10));
        Over(color, float3(1.0f, 0.80f, 0.30f), Coverage(d, pixelSize));
    }

    // --- レーダー（右下） ---
    {
        const float2 center = float2(canvasWidth - 96.0f, 720.0f - 96.0f);
        const float  radius = 72.0f;
        const float2 v = px - center;
        const float  r = length(v);
        if (r < radius + 2.0f)
        {
            const float3 green = float3(0.25f, 1.0f, 0.55f);
            const float  disk = Coverage(r - radius, pixelSize);
            Over(color, float3(0.0f, 0.04f, 0.02f), disk * 0.65f);

            // 同心円と十字
            const float rings = min(abs(r - radius + 1.0f), min(abs(r - radius * 0.66f), abs(r - radius * 0.33f)));
            Over(color, green, Coverage(rings - 0.6f, pixelSize) * disk * 0.55f);
            Over(color, green, Coverage(min(abs(v.x), abs(v.y)) - 0.5f, pixelSize) * disk * 0.3f);

            // 回転するスキャンライン（後ろに残像を引く）
            const float behind = frac((gTime * 2.2f - atan2(v.y, v.x)) / (2.0f * PI));
            Over(color, green, exp(-behind * 7.0f) * disk * 0.45f);

            // 球の位置（カメラの向きを上にして表示）
            float3 cameraPosition, forward, right, up;
            GetCamera(cameraPosition, forward, right, up);
            const float2 forward2 = normalize(forward.xz);
            const float2 right2 = normalize(right.xz);
            [unroll]
            for (int i = 0; i < kSphereCount; ++i)
            {
                const float2 relative = GetSphere(i).xz - cameraPosition.xz;
                const float2 local = float2(dot(relative, right2), dot(relative, forward2));
                const float2 blip = center + float2(local.x, -local.y) * (radius / 16.0f);
                Over(color, kSphereColors[i] * 1.5f + 0.2f, Coverage(length(px - blip) - 4.0f, pixelSize) * disk);
            }
            Over(color, float3(1.0f, 1.0f, 1.0f), Coverage(r - 3.0f, pixelSize));  // 自分
        }
    }

    // --- 照準（中央） ---
    {
        const float2 center = float2(canvasWidth * 0.5f, 360.0f);
        const float2 q = abs(px - center);
        float d = min(SdBox(q - float2(15.0f, 0.0f), float2(7.0f, 1.0f)), SdBox(q - float2(0.0f, 15.0f), float2(1.0f, 7.0f)));
        d = min(d, length(px - center) - 1.8f);
        Over(color, float3(0.0f, 0.0f, 0.0f), Coverage(d - 1.5f, pixelSize) * 0.6f);  // 縁取り
        Over(color, float3(1.0f, 1.0f, 1.0f), Coverage(d, pixelSize));
    }

    return color;
}

float4 main(FullscreenVSOutput input) : SV_Target
{
    float3 color = RenderWorld(input.position.xy);

    // HUD は 720p 基準の座標で配置し、画面の高さに合わせて拡大する
    const float scale = gResolution.y / 720.0f;
    color = DrawHud(color, input.position.xy / scale, 1.0f / scale, gResolution.x / scale);

    return float4(color, 1.0f);
}
