// 全シェーダー共通の定数と関数
// 行列は DirectXMath と同じ行ベクトル形式 (mul(v, M)) で扱う
#ifndef COMMON_HLSLI
#define COMMON_HLSLI

static const uint FLAG_SHADOW = 1;    // 地面へ投影した影として描く
static const uint FLAG_WIREFRAME = 2; // ワイヤーフレームの重ね描き

cbuffer DrawConstants : register(b0)
{
    uint baseInstance; // SV_InstanceID は 0 から始まるので、開始位置を別に渡す
    uint drawFlags;
};

cbuffer ViewConstants : register(b1)
{
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float3 cameraPos;
    float showLodColor;
    float3 sunDir; // 太陽へ向かう方向
    float fogDensity;
};

struct InstanceData
{
    float3 position;
    float scale;
    float yaw;
    float morph;    // ジオモーフィング: 0 = この LOD の形, 1 = 1 段粗い LOD の形
    float fade;     // クロスフェードの進み具合 (0..1)
    float fadeMode; // 0 = なし, 1 = 消えていく側, 2 = 現れる側
    float3 tint;   // 木ごとの色のばらつき
    float flash;    // ポップした直後の強調表示 (1 -> 0)
    float3 lodColor;
    uint shape;
};
StructuredBuffer<InstanceData> instances : register(t0);

struct ObjectVSOutput
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float3 color : COLOR;
    float3 normal : NORMAL;
    nointerpolation uint instance : INSTANCE;
};

static const float3 kSunColor = float3(1.75, 1.58, 1.32);

float3 SkyColor(float3 dir)
{
    float h = saturate(dir.y);
    float3 c = lerp(float3(0.58, 0.72, 0.88), float3(0.08, 0.24, 0.62), pow(h, 0.55));
    return c + kSunColor * 0.25 * pow(saturate(dot(dir, sunDir)), 64.0);
}

float3 ApplyFog(float3 color, float3 worldPos)
{
    float3 v = worldPos - cameraPos;
    float d = length(v);
    float f = 1.0 - exp(-d * fogDensity);
    return lerp(color, SkyColor(float3(v.x, 0.0, v.z) / max(d, 1e-3)), f);
}

float3 ToDisplay(float3 c)
{
    c = c / (1.0 + c * 0.35);
    return pow(saturate(c), 1.0 / 2.2);
}

float GroundNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float4 h = frac(sin(float4(dot(i, float2(127.1, 311.7)), dot(i + float2(1, 0), float2(127.1, 311.7)),
                               dot(i + float2(0, 1), float2(127.1, 311.7)), dot(i + 1.0, float2(127.1, 311.7)))) * 43758.5453);
    return lerp(lerp(h.x, h.y, f.x), lerp(h.z, h.w, f.x), f.y);
}

// 草地の色。shadow = 1 で日なた、0 で影
float3 GroundColor(float3 worldPos, float shadow)
{
    // 大小のノイズを重ねる。画素より細かくなる距離では平均値に近づける
    float2 p = worldPos.xz;
    float width = max(max(fwidth(p.x), fwidth(p.y)), 1e-5);
    float patches = GroundNoise(p * 0.35) * 0.6 + GroundNoise(p * 1.7) * 0.4;
    float blades = lerp(0.5, GroundNoise(p * float2(26.0, 9.0)), saturate(1.0 - width * 14.0));
    float3 albedo = lerp(float3(0.13, 0.22, 0.045), float3(0.27, 0.34, 0.08), patches);
    albedo *= 0.6 + 0.8 * blades;
    float3 light = kSunColor * sunDir.y * shadow + float3(0.24, 0.31, 0.42);
    return ApplyFog(albedo * light, worldPos);
}

// 画面座標から作るディザ用のしきい値 (Interleaved Gradient Noise)
float DitherNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(floor(pixel), float2(0.06711056, 0.00583715))));
}

// クロスフェード: 2 つの LOD を「互いに重ならない」画素へ振り分ける
void ApplyCrossFade(InstanceData inst, float2 pixel)
{
    if (inst.fadeMode > 0.5)
    {
        float n = DitherNoise(pixel);
        bool keep = (inst.fadeMode < 1.5) ? (n >= inst.fade) : (n < inst.fade);
        if (!keep)
            discard;
    }
}
#endif
