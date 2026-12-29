#include "Common.hlsli"

// カメラの足元を中心とする大きな四角形
void main(uint id : SV_VertexID, out float4 position : SV_Position, out float3 worldPos : WORLDPOS)
{
    static const float2 corners[6] = { float2(-1, -1), float2(-1, 1), float2(1, 1),
                                       float2(-1, -1), float2(1, 1), float2(1, -1) };
    float2 p = corners[id] * 450.0 + cameraPos.xz;
    worldPos = float3(p.x, 0.0, p.y);
    position = mul(float4(worldPos, 1.0), viewProj);
}
