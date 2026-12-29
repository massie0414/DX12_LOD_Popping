#include "Common.hlsli"

float4 main(float4 position : SV_Position, float3 worldPos : WORLDPOS) : SV_Target
{
    return float4(ToDisplay(GroundColor(worldPos, 1.0)), 1.0);
}
