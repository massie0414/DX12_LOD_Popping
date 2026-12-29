#include "LodMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <random>

using namespace DirectX;

namespace
{
// ---- LOD ごとの設定 (添字は LOD 番号) ----
constexpr int kCrownSubdivision[kLodCount] = { 2, 2, 1, 1, 0 };  // 樹冠の塊の細分割
constexpr int kTrunkSubdivision[kLodCount] = { 3, 2, 1, 1, 0 };  // 幹と太い枝
constexpr int kBranchSubdivision[kLodCount] = { 2, 1, 0, -1, -1 }; // 中くらいの枝 (-1 = なし)
constexpr int kTwigSubdivision[kLodCount] = { 1, 0, -1, -1, -1 };  // 小枝
constexpr int kLeavesPerCluster[kLodCount] = { 16, 4, 1, 0, 0 };
constexpr float kLeafSize[kLodCount] = { 0.135f, 0.24f, 0.43f, 0.0f, 0.0f }; // 枚数が減る分だけ大きくする
constexpr float kCrownScale[kLodCount] = { 0.50f, 0.58f, 0.78f, 1.0f, 1.08f }; // 葉が減る分だけ塊を膨らませる
constexpr float kCrownColor[kLodCount] = { 0.30f, 0.38f, 0.62f, 1.0f, 1.0f };
constexpr float kBarkBump[kLodCount] = { 1.0f, 0.6f, 0.0f, 0.0f, 0.0f };
constexpr int kFirstFacetedLod = 3; // この LOD 以降は面ごとに平らな陰影にする
constexpr int kClusterCount = 900;

constexpr float kTwoPi = XM_2PI;

XMVECTOR V(float x, float y, float z)
{
    return XMVectorSet(x, y, z, 0.0f);
}
float Dot(FXMVECTOR a, FXMVECTOR b)
{
    return XMVectorGetX(XMVector3Dot(a, b));
}
float Length(FXMVECTOR a)
{
    return XMVectorGetX(XMVector3Length(a));
}

// 標準ライブラリの実装に左右されない乱数
class Random
{
public:
    explicit Random(uint32_t seed) : m_engine(seed) {}
    float Range(float a, float b) { return a + (b - a) * static_cast<float>(m_engine() % 65536u) / 65535.0f; }
    XMVECTOR Direction()
    {
        const float y = Range(-1.0f, 1.0f);
        const float a = Range(0.0f, kTwoPi);
        const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
        return V(r * std::cos(a), y, r * std::sin(a));
    }

private:
    std::mt19937 m_engine;
};

float Hash(int x, int y, int z)
{
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
}

float Noise(FXMVECTOR p)
{
    XMFLOAT3 q;
    XMStoreFloat3(&q, p);
    const float fx = std::floor(q.x), fy = std::floor(q.y), fz = std::floor(q.z);
    auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float tx = smooth(q.x - fx), ty = smooth(q.y - fy), tz = smooth(q.z - fz);
    float result = 0.0f;
    for (int i = 0; i < 8; ++i)
    {
        const int dx = i & 1, dy = (i >> 1) & 1, dz = i >> 2;
        const float w = (dx ? tx : 1.0f - tx) * (dy ? ty : 1.0f - ty) * (dz ? tz : 1.0f - tz);
        result += w * Hash(static_cast<int>(fx) + dx, static_cast<int>(fy) + dy, static_cast<int>(fz) + dz);
    }
    return result;
}

// ---- 木の設計図 ----
struct Blob // 樹冠の塊 (楕円体)
{
    XMFLOAT3 center;
    XMFLOAT3 radius;
};
struct Tube // 幹や枝 (2 次ベジェ曲線に沿った管)
{
    XMFLOAT3 p0, p1, p2;
    float r0, r1;
    bool trunk;

    XMVECTOR Axis(float v) const
    {
        const float w = 1.0f - v;
        return XMLoadFloat3(&p0) * (w * w) + XMLoadFloat3(&p1) * (2.0f * w * v) + XMLoadFloat3(&p2) * (v * v);
    }
};
struct Leaf
{
    XMFLOAT3 position, along, side, normal, color;
};
struct Tree
{
    std::vector<Blob> blobs;
    std::vector<Tube> mainTubes, branches, twigs;
    std::vector<Leaf> leaves; // kLeavesPerCluster[0] 枚ずつ、かたまりごとに並ぶ
};

Tube MakeTube(FXMVECTOR a, FXMVECTOR b, float r0, float r1, FXMVECTOR bend, bool trunk = false)
{
    Tube t = {};
    XMStoreFloat3(&t.p0, a);
    XMStoreFloat3(&t.p1, (a + b) * 0.5f + bend);
    XMStoreFloat3(&t.p2, b);
    t.r0 = r0;
    t.r1 = r1;
    t.trunk = trunk;
    return t;
}

Tree DesignTree(int shape)
{
    Random random(1200u + static_cast<uint32_t>(shape) * 77u);
    Tree tree;

    // 左、中央上、右の 3 つの塊。形 0 が基準で、ほかは少しずらす
    const float j = shape == 0 ? 0.0f : 1.0f;
    auto jitter = [&](float amount) { return random.Range(-amount, amount) * j; };
    const Blob base[] = {
        { { -0.98f, 1.78f, 0.05f }, { 0.74f, 0.56f, 0.70f } },
        { { 0.02f, 2.36f, 0.00f }, { 0.96f, 0.70f, 0.86f } },
        { { 1.02f, 1.84f, -0.05f }, { 0.74f, 0.58f, 0.70f } },
    };
    for (const Blob& b : base)
    {
        const float s = 1.0f + jitter(0.15f);
        tree.blobs.push_back({ { b.center.x + jitter(0.15f), b.center.y + jitter(0.22f), b.center.z + jitter(0.4f) },
                               { b.radius.x * s, b.radius.y * s, b.radius.z * s } });
    }

    // 幹と、それぞれの塊へ伸びる太い枝
    const XMVECTOR fork = V(jitter(0.1f), 0.92f + jitter(0.1f), jitter(0.08f));
    tree.mainTubes.push_back(MakeTube(V(0, -0.06f, 0), fork, 0.21f, 0.17f, V(0.05f, 0, 0.02f), true));
    for (const Blob& b : tree.blobs)
    {
        const XMVECTOR target = XMLoadFloat3(&b.center) - V(0, b.radius.y * 0.25f, 0);
        const XMVECTOR start = fork - V(0, 0.09f, 0);
        tree.mainTubes.push_back(MakeTube(start, target, 0.135f, 0.05f, V(0, -0.07f, 0)));
    }

    // 葉のかたまりの中心を、塊の表面近くにばらまく
    std::vector<XMFLOAT3> clusters, outwards;
    float totalArea = 0.0f;
    for (const Blob& b : tree.blobs)
    {
        totalArea += b.radius.x * b.radius.y;
    }
    while (clusters.size() < static_cast<size_t>(kClusterCount))
    {
        float pick = random.Range(0.0f, totalArea);
        size_t index = 0;
        while (index + 1 < tree.blobs.size() && pick > tree.blobs[index].radius.x * tree.blobs[index].radius.y)
        {
            pick -= tree.blobs[index].radius.x * tree.blobs[index].radius.y;
            ++index;
        }
        const Blob& b = tree.blobs[index];
        const XMVECTOR d = random.Direction();
        if (XMVectorGetY(d) < -0.35f && random.Range(0.0f, 1.0f) < 0.7f)
        {
            continue; // 下側は葉を減らし、枝が見えるようにする
        }
        const float lump = Noise(d * 2.6f + V(static_cast<float>(index) * 9.0f + 20.0f, static_cast<float>(shape) * 5.0f + 20.0f, 20.0f));
        const float r = (0.72f + 0.55f * lump) * random.Range(0.82f, 1.04f);
        const XMVECTOR p = XMLoadFloat3(&b.center) + d * XMLoadFloat3(&b.radius) * r;
        bool buried = false;
        for (size_t k = 0; k < tree.blobs.size(); ++k)
        {
            const Blob& o = tree.blobs[k];
            buried = buried || (k != index && Length((p - XMLoadFloat3(&o.center)) / XMLoadFloat3(&o.radius)) < 0.72f);
        }
        if (buried)
        {
            continue;
        }
        XMFLOAT3 position, outward;
        XMStoreFloat3(&position, p);
        XMStoreFloat3(&outward, XMVector3Normalize(d / XMLoadFloat3(&b.radius)));
        clusters.push_back(position);
        outwards.push_back(outward);
    }

    // 中くらいの枝と小枝。葉のかたまりへ向かって伸ばす
    for (int i = 0; i < 18; ++i)
    {
        const size_t mainIndex = 1 + static_cast<size_t>(i) % tree.blobs.size();
        const Tube& parent = tree.mainTubes[mainIndex];
        const XMVECTOR start = parent.Axis(random.Range(0.45f, 1.0f));
        // いくつか試し、親の枝に近いかたまりを選ぶ
        XMVECTOR best = XMLoadFloat3(&clusters[0]);
        float bestScore = 1e9f;
        for (int k = 0; k < 10; ++k)
        {
            const XMVECTOR c = XMLoadFloat3(&clusters[static_cast<size_t>(random.Range(0.0f, kClusterCount - 1.0f))]);
            const float score = std::fabs(Length(c - start) - 0.75f);
            if (score < bestScore)
            {
                bestScore = score;
                best = c;
            }
        }
        tree.branches.push_back(MakeTube(start, start + (best - start) * 0.92f, 0.045f, 0.014f,
                                         random.Direction() * 0.08f + V(0, 0.05f, 0)));
    }
    for (int i = 0; i < 54; ++i)
    {
        const XMVECTOR start = tree.branches[static_cast<size_t>(i) % tree.branches.size()].Axis(random.Range(0.4f, 1.0f));
        const XMVECTOR end = start + (random.Direction() + V(0, 0.35f, 0)) * random.Range(0.22f, 0.4f);
        tree.twigs.push_back(MakeTube(start, end, 0.013f, 0.005f, random.Direction() * 0.03f));
    }

    // 葉。かたまりの先頭の 1 枚は中心に置き、LOD2 まで残す
    for (size_t c = 0; c < clusters.size(); ++c)
    {
        const XMVECTOR center = XMLoadFloat3(&clusters[c]);
        const XMVECTOR out = XMLoadFloat3(&outwards[c]);
        const float clusterTint = random.Range(0.75f, 1.2f);
        for (int k = 0; k < kLeavesPerCluster[0]; ++k)
        {
            const XMVECTOR p = k == 0 ? center : center + random.Direction() * random.Range(0.05f, 0.17f);
            const XMVECTOR normal = XMVector3Normalize(out + random.Direction() * 0.85f);
            XMVECTOR along = random.Direction() + out * 0.4f;
            along = XMVector3Normalize(along - normal * Dot(along, normal));
            const float light = clusterTint * random.Range(0.8f, 1.2f) *
                                std::clamp(0.62f + 0.42f * XMVectorGetY(out) + 0.9f * Dot(p - center, out), 0.3f, 1.2f);
            Leaf leaf = {};
            XMStoreFloat3(&leaf.position, p);
            XMStoreFloat3(&leaf.along, along);
            XMStoreFloat3(&leaf.side, XMVector3Cross(normal, along));
            // 陰影は塊全体の向きを主に使い、樹冠としてまとまって見えるようにする
            XMStoreFloat3(&leaf.normal, XMVector3Normalize(out + normal * 0.45f));
            const float yellow = random.Range(0.0f, 1.0f);
            XMStoreFloat3(&leaf.color, V(0.27f + 0.14f * yellow, 0.41f + 0.06f * yellow, 0.055f) * light);
            tree.leaves.push_back(leaf);
        }
    }
    return tree;
}

// ---- 曲面を細分割するための共通の仕組み ----
struct Attributes
{
    XMFLOAT3 position, normal, color;
};
struct ParamTriangle
{
    std::array<XMFLOAT3, 3> param;     // 曲面上の座標 (樹冠は方向、管は (u, v, 0))
    std::array<Attributes, 3> morphTo; // 1 段粗い LOD での姿
};
using Evaluate = std::function<Attributes(const XMFLOAT3& param, int lod)>;

XMFLOAT3 Mid(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f };
}
Attributes Mid(const Attributes& a, const Attributes& b)
{
    return { Mid(a.position, b.position), Mid(a.normal, b.normal), Mid(a.color, b.color) };
}

class MeshBuilder
{
public:
    explicit MeshBuilder(LodMeshes& out) : m_out(out) {}

    void Begin()
    {
        m_range.baseVertex = static_cast<int32_t>(m_out.vertices.size());
        m_range.firstIndex = static_cast<uint32_t>(m_out.indices.size());
    }
    MeshRange End()
    {
        m_range.indexCount = static_cast<uint32_t>(m_out.indices.size()) - m_range.firstIndex;
        return m_range;
    }
    uint32_t Add(const Attributes& now, const Attributes& coarse)
    {
        m_out.vertices.push_back(
            { now.position, now.normal, now.color, coarse.position, coarse.normal, coarse.color });
        return static_cast<uint32_t>(m_out.vertices.size()) - 1u - static_cast<uint32_t>(m_range.baseVertex);
    }
    void Triangle(uint32_t a, uint32_t b, uint32_t c) { m_out.indices.insert(m_out.indices.end(), { a, b, c }); }

private:
    LodMeshes& m_out;
    MeshRange m_range;
};

// 三角形 1 枚を 4 枚に分ける。子の頂点は親の頂点か辺の中点なので、
// 親の値の平均をとれば「親の三角形の上の同じ場所」が正確に求まる
std::vector<ParamTriangle> Split(const std::vector<ParamTriangle>& source)
{
    std::vector<ParamTriangle> result;
    result.reserve(source.size() * 4);
    for (const ParamTriangle& t : source)
    {
        std::array<XMFLOAT3, 6> p = { t.param[0], t.param[1], t.param[2] };
        std::array<Attributes, 6> m = { t.morphTo[0], t.morphTo[1], t.morphTo[2] };
        for (size_t i = 0; i < 3; ++i)
        {
            p[3 + i] = Mid(p[i], p[(i + 1) % 3]);
            m[3 + i] = Mid(m[i], m[(i + 1) % 3]);
        }
        static constexpr size_t kChildren[4][3] = { { 0, 3, 5 }, { 3, 1, 4 }, { 5, 4, 2 }, { 3, 4, 5 } };
        for (const auto& c : kChildren)
        {
            result.push_back({ { p[c[0]], p[c[1]], p[c[2]] }, { m[c[0]], m[c[1]], m[c[2]] } });
        }
    }
    return result;
}

// 1 つの曲面について、粗い LOD から順にメッシュを作る。
// 粗い LOD に存在しない曲面 (細い枝) は、collapse の 1 点へ縮んで消える
void BuildSurface(std::vector<ParamTriangle> triangles, const int (&subdivision)[kLodCount], const Evaluate& evaluate,
                  const XMFLOAT3& collapse, std::vector<ParamTriangle> (&perLod)[kLodCount],
                  std::vector<std::array<Attributes, 3>> (&values)[kLodCount])
{
    int current = -1;
    for (int lod = kLodCount - 1; lod >= 0; --lod)
    {
        if (subdivision[lod] < 0)
        {
            continue;
        }
        const bool first = current < 0;
        if (first)
        {
            current = 0;
        }
        for (; current < subdivision[lod]; ++current)
        {
            triangles = Split(triangles);
        }

        for (ParamTriangle& t : triangles)
        {
            std::array<Attributes, 3> now = { evaluate(t.param[0], lod), evaluate(t.param[1], lod),
                                              evaluate(t.param[2], lod) };
            if (lod >= kFirstFacetedLod)
            {
                // 面ごとに 1 つの法線を使い、角ばった見た目にする
                const XMVECTOR a = XMLoadFloat3(&now[0].position);
                XMVECTOR n = XMVector3Normalize(XMVector3Cross(XMLoadFloat3(&now[1].position) - a,
                                                               XMLoadFloat3(&now[2].position) - a));
                if (Dot(n, XMLoadFloat3(&now[0].normal) + XMLoadFloat3(&now[1].normal) + XMLoadFloat3(&now[2].normal)) < 0.0f)
                {
                    n = -n;
                }
                for (Attributes& a3 : now)
                {
                    XMStoreFloat3(&a3.normal, n);
                }
            }
            ParamTriangle record = t;
            if (first)
            {
                record.morphTo = now;
                if (lod < kLodCount - 1)
                {
                    for (Attributes& m : record.morphTo)
                    {
                        m.position = collapse;
                    }
                }
            }
            perLod[lod].push_back(record);
            values[lod].push_back(now);
            t.morphTo = now; // 次の (細かい) LOD の移動先になる
        }
    }
}

std::vector<ParamTriangle> IcosahedronTriangles()
{
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    const XMFLOAT3 p[] = { { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t },  { 0, 1, t },
                           { 0, -1, -t }, { 0, 1, -t }, { t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
    const int f[] = { 0, 11, 5, 0, 5,  1, 0, 1, 7, 0, 7,  10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                      3, 9,  4, 3, 4,  2, 3, 2, 6, 3, 6,  8,  3, 8,  9,  4, 9, 5, 2, 4,  11, 6, 2,  10, 8, 6, 7, 9, 8, 1 };
    std::vector<ParamTriangle> result;
    for (size_t i = 0; i < std::size(f); i += 3)
    {
        result.push_back({ { p[f[i]], p[f[i + 1]], p[f[i + 2]] }, {} });
    }
    return result;
}

std::vector<ParamTriangle> TubeTriangles(int sides, int segments)
{
    std::vector<ParamTriangle> result;
    for (int s = 0; s < segments; ++s)
    {
        for (int i = 0; i < sides; ++i)
        {
            const float u0 = static_cast<float>(i) / sides, u1 = static_cast<float>(i + 1) / sides;
            const float v0 = static_cast<float>(s) / segments, v1 = static_cast<float>(s + 1) / segments;
            result.push_back({ { XMFLOAT3(u0, v0, 0), XMFLOAT3(u0, v1, 0), XMFLOAT3(u1, v1, 0) }, {} });
            result.push_back({ { XMFLOAT3(u0, v0, 0), XMFLOAT3(u1, v1, 0), XMFLOAT3(u1, v0, 0) }, {} });
        }
    }
    return result;
}

Attributes EvaluateCrown(const Blob& blob, float seed, const XMFLOAT3& param, int lod)
{
    const XMVECTOR d = XMVector3Normalize(XMLoadFloat3(&param));
    const float bump = Noise(d * 2.3f + V(seed, seed * 1.7f + 13.0f, 31.0f)) - 0.5f;
    const float r = kCrownScale[lod] * (1.0f + 0.30f * bump);
    Attributes a = {};
    XMStoreFloat3(&a.position, XMLoadFloat3(&blob.center) + d * XMLoadFloat3(&blob.radius) * r);
    XMStoreFloat3(&a.normal, XMVector3Normalize(d / XMLoadFloat3(&blob.radius)));
    const float light = kCrownColor[lod] * (0.80f + 0.22f * XMVectorGetY(d));
    XMStoreFloat3(&a.color, V(0.27f, 0.37f, 0.05f) * light);
    return a;
}

XMVECTOR TubePosition(const Tube& tube, float u, float v, int lod)
{
    const XMVECTOR axis = tube.Axis(v);
    const XMVECTOR tangent = XMVector3Normalize(tube.Axis(v + 0.01f) - tube.Axis(v - 0.01f));
    // 基準の向きを管ごとに固定し、途中でねじれないようにする
    const XMVECTOR chord = XMVector3Normalize(XMLoadFloat3(&tube.p2) - XMLoadFloat3(&tube.p0));
    const XMVECTOR reference = std::fabs(XMVectorGetZ(chord)) < 0.7f ? V(0, 0, 1) : V(1, 0, 0);
    const XMVECTOR x = XMVector3Normalize(XMVector3Cross(tangent, reference));
    const XMVECTOR y = XMVector3Cross(tangent, x);
    const float angle = u * kTwoPi;
    const XMVECTOR radial = x * std::cos(angle) + y * std::sin(angle);

    float r = tube.r0 + (tube.r1 - tube.r0) * v;
    if (tube.trunk)
    {
        // 根張り
        r *= 1.0f + std::exp(-v * 6.0f) * (0.75f + 0.35f * std::cos(angle * 5.0f) * (lod < kFirstFacetedLod ? 1.0f : 0.0f));
    }
    // 縦に走る樹皮の溝
    const float groove = Noise(radial * 5.0f + V(17.0f, v * 2.5f + 17.0f, 17.0f)) +
                         0.5f * Noise(radial * 11.0f + V(41.0f, v * 5.0f + 41.0f, 41.0f)) - 0.75f;
    return axis + radial * (r * (1.0f + 0.42f * groove * kBarkBump[lod]));
}

Attributes EvaluateTube(const Tube& tube, const XMFLOAT3& param, int lod)
{
    const float u = param.x, v = param.y;
    const float du = 0.012f, dv = 0.02f;
    const XMVECTOR p = TubePosition(tube, u, v, lod);
    XMVECTOR n = XMVector3Normalize(XMVector3Cross(TubePosition(tube, u + du, v, lod) - TubePosition(tube, u - du, v, lod),
                                                   TubePosition(tube, u, v + dv, lod) - TubePosition(tube, u, v - dv, lod)));
    if (Dot(n, p - tube.Axis(v)) < 0.0f)
    {
        n = -n;
    }
    Attributes a = {};
    XMStoreFloat3(&a.position, p);
    XMStoreFloat3(&a.normal, n);
    XMVECTOR color = V(0.25f, 0.125f, 0.055f);
    if (kBarkBump[lod] > 0.0f)
    {
        // 細かい LOD では、溝の暗がりと根元のコケを付ける
        const float depth = Length(p - tube.Axis(v)) / std::max(0.001f, tube.r0 + (tube.r1 - tube.r0) * v);
        color = XMVectorLerp(V(0.07f, 0.042f, 0.022f), V(0.27f, 0.165f, 0.085f), std::clamp(depth * 2.2f - 1.7f, 0.0f, 1.0f));
        if (tube.trunk)
        {
            const float moss = std::clamp((Noise(p * 7.0f + V(50, 50, 50)) - 0.45f) * 4.0f, 0.0f, 1.0f) * std::exp(-v * 3.0f);
            color = XMVectorLerp(color, V(0.20f, 0.25f, 0.05f), moss * 0.8f);
        }
    }
    XMStoreFloat3(&a.color, color);
    return a;
}

// ひし形の葉 1 枚 (三角形 2 枚)。size = 0 なら 1 点に縮む
std::array<Attributes, 4> EvaluateLeaf(const Leaf& leaf, float size)
{
    const XMVECTOR p = XMLoadFloat3(&leaf.position);
    const XMVECTOR along = XMLoadFloat3(&leaf.along) * size;
    const XMVECTOR side = XMLoadFloat3(&leaf.side) * (size * 0.25f);
    const XMVECTOR corners[4] = { p - along * 0.5f, p + side, p + along * 0.5f, p - side };
    std::array<Attributes, 4> result = {};
    for (size_t i = 0; i < 4; ++i)
    {
        XMStoreFloat3(&result[i].position, corners[i]);
        result[i].normal = leaf.normal;
        result[i].color = leaf.color;
    }
    return result;
}
} // namespace

LodMeshes BuildLodMeshes()
{
    LodMeshes out;
    MeshBuilder builder(out);

    for (int shape = 0; shape < kShapeCount; ++shape)
    {
        const Tree tree = DesignTree(shape);
        std::vector<ParamTriangle> triangles[kLodCount];
        std::vector<std::array<Attributes, 3>> values[kLodCount];

        for (size_t i = 0; i < tree.blobs.size(); ++i)
        {
            const Blob& blob = tree.blobs[i];
            const float seed = static_cast<float>(shape * 10) + static_cast<float>(i) * 3.3f + 10.0f;
            BuildSurface(IcosahedronTriangles(), kCrownSubdivision,
                         [&](const XMFLOAT3& p, int lod) { return EvaluateCrown(blob, seed, p, lod); }, blob.center,
                         triangles, values);
        }
        auto addTubes = [&](const std::vector<Tube>& tubes, const int (&subdivision)[kLodCount], int sides, int segments) {
            for (const Tube& tube : tubes)
            {
                BuildSurface(TubeTriangles(sides, segments), subdivision,
                             [&](const XMFLOAT3& p, int lod) { return EvaluateTube(tube, p, lod); }, tube.p0, triangles,
                             values);
            }
        };
        addTubes(tree.mainTubes, kTrunkSubdivision, 5, 2);
        addTubes(tree.branches, kBranchSubdivision, 3, 2);
        addTubes(tree.twigs, kTwigSubdivision, 3, 1);

        for (int lod = 0; lod < kLodCount; ++lod)
        {
            builder.Begin();
            for (size_t t = 0; t < triangles[lod].size(); ++t)
            {
                uint32_t index[3] = {};
                for (size_t k = 0; k < 3; ++k)
                {
                    index[k] = builder.Add(values[lod][t][k], triangles[lod][t].morphTo[k]);
                }
                builder.Triangle(index[0], index[1], index[2]);
            }

            // 葉: 次の LOD に残る葉は大きくなり、残らない葉は 1 点に縮んで消える
            for (size_t i = 0; i < tree.leaves.size(); ++i)
            {
                const int rank = static_cast<int>(i % static_cast<size_t>(kLeavesPerCluster[0]));
                if (rank >= kLeavesPerCluster[lod])
                {
                    continue;
                }
                const bool survives = lod + 1 < kLodCount && rank < kLeavesPerCluster[lod + 1];
                const auto now = EvaluateLeaf(tree.leaves[i], kLeafSize[lod]);
                const auto coarse = EvaluateLeaf(tree.leaves[i], survives ? kLeafSize[lod + 1] : 0.0f);
                uint32_t index[4] = {};
                for (size_t k = 0; k < 4; ++k)
                {
                    index[k] = builder.Add(now[k], coarse[k]);
                }
                builder.Triangle(index[0], index[1], index[2]);
                builder.Triangle(index[0], index[2], index[3]);
            }
            out.ranges[shape][lod] = builder.End();
        }
    }
    return out;
}
