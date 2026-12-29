#include "Common.hlsli"

float4 main(ObjectVSOutput input) : SV_Target
{
    InstanceData inst = instances[input.instance];
    ApplyCrossFade(inst, input.position.xy);

    if (drawFlags & FLAG_WIREFRAME)
    {
        return float4(0.02, 0.03, 0.05, 1.0);
    }

    float3 n = normalize(input.normal);
    float3 albedo = input.color * inst.tint;
    float luminance = dot(input.color, float3(0.3, 0.6, 0.1));
    albedo = lerp(albedo, inst.lodColor * saturate(luminance * 2.5 + 0.15), showLodColor * 0.9);

    // 葉は光を通すので、太陽に背を向けた面にも少し光を回り込ませる
    float diffuse = saturate(dot(n, sunDir) * 0.8 + 0.2);
    float3 ambient = lerp(float3(0.14, 0.15, 0.08), float3(0.30, 0.38, 0.50), n.y * 0.5 + 0.5);
    float3 color = albedo * (kSunColor * 1.35 * diffuse + ambient);
    color = ApplyFog(color, input.worldPos);

    // ポップした物体を赤く光らせる
    color = lerp(color, float3(3.0, 0.15, 0.05), inst.flash * 0.75);
    return float4(ToDisplay(color), 1.0);
}
