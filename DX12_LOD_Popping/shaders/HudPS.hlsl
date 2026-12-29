// GDI で描いた文字 (黒地) を、半透明パネルと影を付けて重ねる。
// 不透明度は RGB の最大値から求める (乗算済みアルファ)
cbuffer HudConstants : register(b1)
{
    float4 panels[4]; // x0, y0, x1, y1
    uint panelCount;
    float uiScale;
    float splitX; // 比較表示の境界線 (0 以下なら描かない)
};
Texture2D<float4> hudTexture : register(t1);

float Coverage(float3 c)
{
    return saturate(max(c.r, max(c.g, c.b)) * 1.45);
}

float4 Over(float4 src, float4 dst)
{
    return src + dst * (1.0 - src.a);
}

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 pixel = position.xy;
    float4 result = 0.0;

    if (splitX > 0.0 && abs(pixel.x - splitX) < 1.5 * uiScale)
        result = float4(0.9, 0.9, 0.9, 1.0);

    [loop]
    for (uint i = 0; i < panelCount; ++i)
    {
        float4 r = panels[i];
        float radius = 7.0 * uiScale;
        float2 q = abs(pixel - (r.xy + r.zw) * 0.5) - ((r.zw - r.xy) * 0.5 - radius);
        float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
        result = Over(float4(0.015, 0.018, 0.024, 1.0) * saturate(0.5 - sd) * 0.72, result);
    }

    int2 p = int2(pixel);
    int offset = max(1, (int)round(uiScale));
    float3 text = hudTexture.Load(int3(p, 0)).rgb;
    float3 shadow = hudTexture.Load(int3(max(p - offset, 0), 0)).rgb;
    result = Over(float4(0.0, 0.0, 0.0, Coverage(shadow) * 0.85), result);
    return Over(float4(text, Coverage(text)), result);
}
