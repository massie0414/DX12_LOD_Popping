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
    float3 v = normalize(cameraPos - input.worldPos);
    float3 h = normalize(v + sunDir);

    float3 albedo = lerp(inst.albedo, inst.lodColor, showLodColor * 0.85);
    // 中心から遠い (出っ張った) 部分ほど明るくして、形の違いを見やすくする
    albedo *= lerp(0.55, 1.15, saturate((length(input.localPos) - 0.65) / 0.6));

    float3 ambient = lerp(float3(0.12, 0.12, 0.09), float3(0.26, 0.33, 0.44), n.y * 0.5 + 0.5);
    float3 color = albedo * (kSunColor * saturate(dot(n, sunDir)) + ambient);
    color += kSunColor * 0.12 * pow(saturate(dot(n, h)), 40.0) * saturate(dot(n, sunDir) * 4.0);
    color = ApplyFog(color, input.worldPos);

    // ポップした物体を赤く光らせる
    color = lerp(color, float3(3.0, 0.15, 0.05), inst.flash * 0.75);
    return float4(ToDisplay(color), 1.0);
}
