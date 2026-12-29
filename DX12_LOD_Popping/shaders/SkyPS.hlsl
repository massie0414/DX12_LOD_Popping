#include "Common.hlsli"

float4 main(float4 position : SV_Position, float3 farPos : FARPOS) : SV_Target
{
    return float4(ToDisplay(SkyColor(normalize(farPos - cameraPos))), 1.0);
}
