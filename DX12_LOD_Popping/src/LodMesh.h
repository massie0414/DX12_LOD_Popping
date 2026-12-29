#pragma once
// =====================================================================================
//  LOD メッシュの生成
//
//  正二十面体を細分割した球を変形させて、1 つの形につき 5 段階のメッシュを作る。
//  細分割で増える頂点は必ず「粗いメッシュの辺の中点」なので、各頂点が粗いメッシュの
//  どこへ移動すればよいか (ジオモーフィングの移動先) を正確に求められる。
// =====================================================================================

#include "LodSelector.h"

#include <DirectXMath.h>
#include <cstdint>
#include <vector>

constexpr int kShapeCount = 3; // 0 = 岩, 1 = うね (カボチャ形), 2 = とげ

struct Vertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT3 morphPosition; // 1 段粗い LOD の面上での位置
    DirectX::XMFLOAT3 morphNormal;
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
