#pragma once
// =====================================================================================
//  木の LOD メッシュの生成
//
//  LOD0 は枝と 1 万枚以上の葉を持つ木、LOD4 は角ばった塊 3 つと Y 字の幹だけの木になる。
//  どの LOD の頂点にも「1 段粗い LOD のどこへ移動すればよいか」を持たせてあり、
//  ジオモーフィングで動かし切ると、粗い LOD と完全に同じ見た目になる。
// =====================================================================================

#include "LodSelector.h"

#include <DirectXMath.h>
#include <cstdint>
#include <vector>

constexpr int kShapeCount = 3; // 枝ぶりの違う 3 種類の木

// 木は根元が原点。大きさ 1 のときの中心の高さ (LOD の距離はここから測る)
constexpr float kTreeCenterHeight = 1.5f;

struct Vertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT3 color;
    DirectX::XMFLOAT3 morphPosition; // 1 段粗い LOD での位置、法線、色
    DirectX::XMFLOAT3 morphNormal;
    DirectX::XMFLOAT3 morphColor;
};

struct MeshRange
{
    uint32_t indexCount = 0;
    uint32_t firstIndex = 0;
    int32_t baseVertex = 0;
};

struct LodMeshes
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    MeshRange ranges[kShapeCount][kLodCount];
};

LodMeshes BuildLodMeshes();
