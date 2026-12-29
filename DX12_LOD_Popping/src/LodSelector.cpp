#include "LodSelector.h"

#include <algorithm>

namespace
{
// 単純な距離による選択
int LodFromDistance(const LodSettings& s, float distance)
{
    int lod = 0;
    while (lod < kLodCount - 1 && distance >= s.Boundary(lod))
    {
        ++lod;
    }
    return lod;
}

// 境界を (1 ± hysteresis) 倍の位置まで越えて、初めて切り替える
int LodWithHysteresis(const LodSettings& s, float distance, int current)
{
    if (current < 0)
    {
        return LodFromDistance(s, distance);
    }
    while (current < kLodCount - 1 && distance > s.Boundary(current) * (1.0f + s.hysteresis))
    {
        ++current;
    }
    while (current > 0 && distance < s.Boundary(current - 1) * (1.0f - s.hysteresis))
    {
        --current;
    }
    return current;
}
} // namespace

LodResult SelectLod(LodMethod method, const LodSettings& settings, float distance, LodState& state)
{
    LodResult result;
    const int previous = state.lod;

    switch (method)
    {
    case LodMethod::Popping:
        result.lod = LodFromDistance(settings, distance);
        result.popped = previous >= 0 && previous != result.lod;
        break;

    case LodMethod::Hysteresis:
        result.lod = LodWithHysteresis(settings, distance, previous);
        result.popped = previous >= 0 && previous != result.lod;
        break;

    case LodMethod::CrossFade:
    case LodMethod::GeoMorph:
        // 境界の手前で blend を 0 -> 1 に動かす。境界ではちょうど blend = 1、
        // つまり「すでに lod + 1 と同じ見た目」なので、差し替えても不連続にならない。
        result.lod = LodFromDistance(settings, distance);
        if (result.lod < kLodCount - 1)
        {
            const float end = settings.Boundary(result.lod);
            const float width = end * settings.blendBand;
            result.blend = std::clamp((distance - (end - width)) / width, 0.0f, 1.0f);
        }
        break;
    }

    state.lod = result.lod;
    return result;
}
