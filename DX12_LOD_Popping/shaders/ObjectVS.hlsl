#include "Common.hlsli"

struct VSInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float3 color : COLOR;
    float3 morphPosition : MORPHPOSITION; // 1 段粗い LOD での位置、法線、色
    float3 morphNormal : MORPHNORMAL;
    float3 morphColor : MORPHCOLOR;
    uint instanceId : SV_InstanceID;
};

float3 RotateY(float3 v, float a)
{
    float s, c;
    sincos(a, s, c);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

ObjectVSOutput main(VSInput input)
{
    uint index = baseInstance + input.instanceId;
    InstanceData inst = instances[index];

    // ---- ジオモーフィング ----
    // morph = 1 のとき、形も法線も色も 1 段粗い LOD と完全に一致する。
    // その瞬間にメッシュを差し替えるので、切り替わりが見えない。
    float3 local = lerp(input.position, input.morphPosition, inst.morph);
    float3 normal = lerp(input.normal, input.morphNormal, inst.morph);

    ObjectVSOutput o;
    o.color = lerp(input.color, input.morphColor, inst.morph);
    o.normal = RotateY(normal, inst.yaw); // 補間結果を一致させるため、正規化はピクセルシェーダーで行う
    o.worldPos = RotateY(local, inst.yaw) * inst.scale + inst.position;
    o.instance = index;

    if (drawFlags & FLAG_SHADOW)
    {
        float h = max(o.worldPos.y, 0.0);
        o.worldPos = float3(o.worldPos.x - sunDir.x / sunDir.y * h, 0.0, o.worldPos.z - sunDir.z / sunDir.y * h);
    }
    o.position = mul(float4(o.worldPos, 1.0), viewProj);
    if (drawFlags & (FLAG_SHADOW | FLAG_WIREFRAME))
    {
        o.position.z *= 1.0008; // Reversed-Z なので、わずかに手前へずれる
    }
    return o;
}
