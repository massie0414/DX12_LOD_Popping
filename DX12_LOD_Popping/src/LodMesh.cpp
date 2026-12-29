#include "LodMesh.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

using namespace DirectX;

namespace
{
// 細分割の 1 段階。頂点は「前の段階の頂点」の後ろに「新しい中点」を追加した並びになる
struct Subdivision
{
    std::vector<XMFLOAT3> directions;                 // 単位球上の位置
    std::vector<std::pair<uint32_t, uint32_t>> edges; // 追加した中点の両端 (前の段階の頂点番号)
    std::vector<uint32_t> indices;
};

float Hash(int x, int y, int z)
{
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
}

float ValueNoise(float x, float y, float z)
{
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy), iz = static_cast<int>(fz);
    auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float tx = smooth(x - fx), ty = smooth(y - fy), tz = smooth(z - fz);
    float result = 0.0f;
    for (int i = 0; i < 8; ++i)
    {
        const int dx = i & 1, dy = (i >> 1) & 1, dz = i >> 2;
        const float w = (dx ? tx : 1.0f - tx) * (dy ? ty : 1.0f - ty) * (dz ? tz : 1.0f - tz);
        result += w * Hash(ix + dx, iy + dy, iz + dz);
    }
    return result;
}

// 中心からの半径。これを変えれば別の形になる
float Radius(int shape, const XMFLOAT3& d)
{
    if (shape == 0)
    {
        // 岩: 角ばったノイズを重ねる
        float r = 0.72f;
        float amplitude = 0.42f;
        float frequency = 1.9f;
        for (int octave = 0; octave < 4; ++octave)
        {
            const float n = ValueNoise(d.x * frequency + 11.3f, d.y * frequency + 5.7f, d.z * frequency + 3.1f);
            r += amplitude * (1.0f - std::fabs(n * 2.0f - 1.0f));
            amplitude *= 0.5f;
            frequency *= 2.1f;
        }
        return r * 0.88f;
    }
    if (shape == 1)
    {
        // うね: 経度方向の深い溝。粗い LOD では溝がつぶれる
        const float ring = std::sqrt(std::max(0.0f, 1.0f - d.y * d.y));
        const float wave = std::fabs(std::cos(std::atan2(d.z, d.x) * 5.0f));
        return 0.82f + 0.36f * wave * ring;
    }
    // とげ: 球面に均等に並べた 42 本。粗い LOD では頂点が足りず、とげが消える
    constexpr int kSpikes = 42;
    float spike = 0.0f;
    for (int i = 0; i < kSpikes; ++i)
    {
        const float y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kSpikes;
        const float ring = std::sqrt(1.0f - y * y);
        const float a = static_cast<float>(i) * 2.39996323f;
        const float c = d.x * ring * std::cos(a) + d.y * y + d.z * ring * std::sin(a);
        spike = std::max(spike, std::exp((c - 1.0f) * 55.0f));
    }
    return 0.72f + 0.55f * spike;
}

XMFLOAT3 Average(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f };
}

XMFLOAT3 Normalized(const XMFLOAT3& v)
{
    XMFLOAT3 r;
    XMStoreFloat3(&r, XMVector3Normalize(XMLoadFloat3(&v)));
    return r;
}

Subdivision Icosahedron()
{
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    Subdivision s;
    s.directions = { { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t },  { 0, 1, t },
                     { 0, -1, -t }, { 0, 1, -t }, { t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
    for (XMFLOAT3& d : s.directions)
    {
        d = Normalized(d);
    }
    s.indices = { 0, 11, 5, 0, 5,  1, 0, 1, 7, 0, 7,  10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                  3, 9,  4, 3, 4,  2, 3, 2, 6, 3, 6,  8,  3, 8,  9,  4, 9, 5, 2, 4,  11, 6, 2,  10, 8, 6, 7, 9, 8, 1 };
    // 外側から見て時計回り (D3D の表面) にそろえる
    for (size_t i = 0; i < s.indices.size(); i += 3)
    {
        const XMVECTOR a = XMLoadFloat3(&s.directions[s.indices[i]]);
        const XMVECTOR b = XMLoadFloat3(&s.directions[s.indices[i + 1]]);
        const XMVECTOR c = XMLoadFloat3(&s.directions[s.indices[i + 2]]);
        if (XMVectorGetX(XMVector3Dot(XMVector3Cross(b - a, c - a), a)) < 0.0f)
        {
            std::swap(s.indices[i + 1], s.indices[i + 2]);
        }
    }
    return s;
}

// 三角形 1 枚を 4 枚に分ける
Subdivision Subdivide(const Subdivision& coarse)
{
    Subdivision fine;
    fine.directions = coarse.directions;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> midpoints;

    auto midpoint = [&](uint32_t a, uint32_t b) {
        const auto key = std::minmax(a, b);
        const auto [it, inserted] =
            midpoints.try_emplace({ key.first, key.second }, static_cast<uint32_t>(fine.directions.size()));
        if (inserted)
        {
            fine.directions.push_back(Normalized(Average(coarse.directions[a], coarse.directions[b])));
            fine.edges.emplace_back(a, b);
        }
        return it->second;
    };

    for (size_t i = 0; i < coarse.indices.size(); i += 3)
    {
        const uint32_t a = coarse.indices[i], b = coarse.indices[i + 1], c = coarse.indices[i + 2];
        const uint32_t ab = midpoint(a, b), bc = midpoint(b, c), ca = midpoint(c, a);
        fine.indices.insert(fine.indices.end(), { a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca });
    }
    return fine;
}

std::vector<XMFLOAT3> ComputeNormals(const std::vector<XMFLOAT3>& positions, const std::vector<uint32_t>& indices)
{
    std::vector<XMFLOAT3> normals(positions.size(), XMFLOAT3(0, 0, 0));
    for (size_t i = 0; i < indices.size(); i += 3)
    {
        const XMVECTOR a = XMLoadFloat3(&positions[indices[i]]);
        const XMVECTOR b = XMLoadFloat3(&positions[indices[i + 1]]);
        const XMVECTOR c = XMLoadFloat3(&positions[indices[i + 2]]);
        const XMVECTOR n = XMVector3Cross(b - a, c - a); // 長さが面積に比例するので、そのまま重みになる
        for (int k = 0; k < 3; ++k)
        {
            XMFLOAT3& dst = normals[indices[i + k]];
            XMStoreFloat3(&dst, XMLoadFloat3(&dst) + n);
        }
    }
    for (XMFLOAT3& n : normals)
    {
        n = Normalized(n);
    }
    return normals;
}
} // namespace

LodMeshes BuildLodMeshes()
{
    // levels[0] は正二十面体 (20 面)。LOD4 = levels[1] (80 面) 〜 LOD0 = levels[5] (20480 面)
    std::vector<Subdivision> levels = { Icosahedron() };
    for (int i = 0; i < kLodCount; ++i)
    {
        levels.push_back(Subdivide(levels.back()));
    }

    LodMeshes out;
    for (int shape = 0; shape < kShapeCount; ++shape)
    {
        std::vector<XMFLOAT3> coarsePositions, coarseNormals;

        // 粗い LOD から順に作り、1 段粗い結果を移動先として使う
        for (int lod = kLodCount - 1; lod >= 0; --lod)
        {
            const Subdivision& level = levels[kLodCount - lod];
            std::vector<XMFLOAT3> positions;
            positions.reserve(level.directions.size());
            for (const XMFLOAT3& d : level.directions)
            {
                const float r = Radius(shape, d);
                positions.push_back({ d.x * r, d.y * r, d.z * r });
            }
            std::vector<XMFLOAT3> normals = ComputeNormals(positions, level.indices);

            MeshRange& range = out.ranges[shape][lod];
            range.baseVertex = static_cast<int32_t>(out.vertices.size());
            range.firstIndex = static_cast<uint32_t>(out.indices.size());
            range.indexCount = static_cast<uint32_t>(level.indices.size());
            out.indices.insert(out.indices.end(), level.indices.begin(), level.indices.end());

            const size_t coarseCount = coarsePositions.size();
            for (size_t i = 0; i < positions.size(); ++i)
            {
                Vertex v = { positions[i], normals[i], positions[i], normals[i] };
                if (coarseCount > 0)
                {
                    if (i < coarseCount)
                    {
                        // 粗い LOD にもある頂点: 位置は同じで、法線だけが違う
                        v.morphNormal = coarseNormals[i];
                    }
                    else
                    {
                        // 新しく増えた頂点: 粗い LOD の辺の中点へ移動する
                        const auto [a, b] = level.edges[i - coarseCount];
                        v.morphPosition = Average(coarsePositions[a], coarsePositions[b]);
                        v.morphNormal = Average(coarseNormals[a], coarseNormals[b]);
                    }
                }
                out.vertices.push_back(v);
            }
            coarsePositions = std::move(positions);
            coarseNormals = std::move(normals);
        }
    }
    return out;
}
