#include "Common.hlsli"

// 頂点バッファなしの全画面三角形 (Reversed-Z なので z = 0 が最遠)
void main(uint id : SV_VertexID, out float4 position : SV_Position, out float3 farPos : FARPOS)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * float2(2, -2) + float2(-1, 1), 0.0, 1.0);
    float4 p = mul(float4(position.xy, 0.0001, 1.0), invViewProj);
    farPos = p.xyz / p.w;
}
