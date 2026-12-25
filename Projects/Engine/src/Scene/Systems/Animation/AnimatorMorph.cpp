/// @file    AnimatorMorph.cpp
/// @brief   モーフターゲットを適用した頂点バッファの更新。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <vector>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::scene {


namespace animator_system_detail {

namespace {

/// @note 頂点形式ごとのベース形状をコピーし、ボーン情報などモーフ対象外の属性も維持する。
template<class Vertex, class Buffer>
void UploadMorphedVertices(const renderer::Mesh& mesh, const SkinnedMeshRenderer& renderer,
    std::vector<Vertex> vertices, Buffer& buffer, renderer::ResourceManager& resources)
{
    for (const auto& target : mesh.morphTargets) {
        const auto weight = renderer.morphWeights.find(target.name);
        if (weight == renderer.morphWeights.end()) {
            continue;
        }
        const auto count = (std::min)(vertices.size(), target.positionDeltas.size());
        for (size_t index = 0; index < count; ++index) {
            vertices[index].position += target.positionDeltas[index] * weight->second;
            vertices[index].normal += target.normalDeltas[index] * weight->second;
            vertices[index].tangent += target.tangentDeltas[index] * weight->second;
        }
    }

    // デルタで基底の向きが消えた頂点を、既定軸へ戻してから転送する。
    for (auto& vertex : vertices) {
        vertex.normal = vertex.normal.NormalizedOr(math::Vector3::UP);
        vertex.tangent = vertex.tangent.NormalizedOr(math::Vector3::RIGHT);
    }
    const auto byteSize = vertices.size() * sizeof(Vertex);
    if (buffer.IsValid()) {
        resources.Update(buffer.Get(), vertices.data(), byteSize);
    } else {
        buffer = resources.Buffers().CreateVertex(vertices.data(), byteSize, sizeof(Vertex));
    }
}

} // namespace

void UpdateMorphVertexBuffers(SkinnedMeshRenderer& smr,
                              renderer::ResourceManager& resources)
{
    if (!smr.model) {
        return;
    }
    if (smr.morphWeights == smr.appliedMorphWeights &&
        smr.morphVertexBuffers.size() == smr.model->meshes.size()) {
        return;
    }
    smr.morphVertexBuffers.resize(smr.model->meshes.size());
    for (size_t meshIndex = 0; meshIndex < smr.model->meshes.size(); ++meshIndex) {
        const auto& mesh = smr.model->meshes[meshIndex];
        if (!mesh || mesh->morphTargets.empty()) {
            continue;
        }

        auto& buffer = smr.morphVertexBuffers[meshIndex];
        if (mesh->isSkinned) {
            UploadMorphedVertices(*mesh, smr, mesh->cpuSkinnedVertices.Values(), buffer, resources);
        } else {
            UploadMorphedVertices(*mesh, smr, mesh->cpuVertices.Values(), buffer, resources);
        }
    }
    smr.appliedMorphWeights = smr.morphWeights;
}

} // namespace animator_system_detail
} // namespace fbzz::scene
