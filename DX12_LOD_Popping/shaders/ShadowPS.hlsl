#include "Common.hlsli"

// 影は「影になった地面の色」をそのまま上書きする (不透明なので重なっても濃くならない)
float4 main(ObjectVSOutput input) : SV_Target
{
    ApplyCrossFade(instances[input.instance], input.position.xy);
    return float4(ToDisplay(GroundColor(input.worldPos, 0.12)), 1.0);
}
