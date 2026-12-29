#pragma once
// =====================================================================================
//  LOD の選択。このサンプルの中心となる部分で、D3D12 には依存しない。
//
//  距離は「物体までの距離 / 物体の大きさ」で測る。大きな物体ほど遠くまで細かい LOD を使う。
// =====================================================================================

constexpr int kLodCount = 5; // LOD0 (最も細かい) 〜 LOD4 (最も粗い)

enum class LodMethod
{
    Popping,    // 境界を越えた瞬間に差し替える -> ポッピングが起きる
    Hysteresis, // 境界に遊びを持たせる -> 境界付近のちらつきだけを防ぐ
    CrossFade,  // 2 つの LOD をディザで混ぜながら入れ替える
    GeoMorph,   // 頂点を少しずつ動かして、粗い LOD の形へ変形させる
};
constexpr int kLodMethodCount = 4;

struct LodSettings
{
    float distanceScale = 0.8f; // 境界距離の倍率。小さいほど近くで粗くなり、ポッピングが目立つ
    float blendBand = 0.35f;    // 境界の手前のうち、クロスフェード / モーフィングに使う割合
    float hysteresis = 0.08f;   // 境界の遊び (±8%)

    // LOD(i) と LOD(i+1) の境界距離。6, 12, 24, 48 に倍率を掛けた値
    float Boundary(int i) const { return 6.0f * static_cast<float>(1 << i) * distanceScale; }
};

// 物体ごとに覚えておく状態
struct LodState
{
    int lod = -1; // -1 = まだ選択していない
    float flash = 0.0f;
};

struct LodResult
{
    int lod = 0;
    float blend = 0.0f;  // lod から lod + 1 への移行の進み具合 (0..1)。CrossFade と GeoMorph で使う
    bool popped = false; // 見た目が不連続に切り替わったか
};

LodResult SelectLod(LodMethod method, const LodSettings& settings, float distance, LodState& state);
