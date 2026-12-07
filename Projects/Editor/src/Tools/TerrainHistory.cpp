/// @file    TerrainHistory.cpp
/// @brief   Undo / Redo 用の地形スナップショットの作成・照合・復元。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHistory.hpp"
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::editor {

TerrainHistorySnapshot::TerrainHistorySnapshot(const scene::TerrainComponent& source, std::uint64_t token,
    const TerrainHistorySnapshot* baseline, const TerrainHistorySnapshot* other)
    : lifetime(token)
{
    metadata.columns = source.columns;
    metadata.rows = source.rows;
    metadata.cellSize = source.cellSize;
    metadata.maxHeight = source.maxHeight;
    metadata.surfacePositions = source.surfacePositions;
    metadata.surfaceIndices = source.surfaceIndices;
    metadata.surfaceMaterial = source.surfaceMaterial;
    metadata.terrainAssetPath = source.terrainAssetPath;
    metadata.layerMaterials = source.layerMaterials;
    metadata.heightBlendDepth = source.heightBlendDepth;
    metadata.chunkSize = source.chunkSize;
    metadata.farLodDistance = source.farLodDistance;
    metadata.enabled = source.enabled;
    metadata.heightDirty = source.heightDirty;
    metadata.splatDirty = source.splatDirty;
    metadata.materialParamDirty = source.materialParamDirty;
    metadata.colliderDirty = source.colliderDirty;
    metadata.surfaceRevision = source.surfaceRevision;
    metadata.heightPreview = source.heightPreview;
    metadata.vegetationRevision = source.vegetationRevision;
    metadata.splatPreview = source.splatPreview;
    heights.Capture(source.heightData, baseline ? &baseline->heights : nullptr, other ? &other->heights : nullptr);
    indices.Capture(source.splatIndices, baseline ? &baseline->indices : nullptr, other ? &other->indices : nullptr);
    weights.Capture(source.splatWeights, baseline ? &baseline->weights : nullptr, other ? &other->weights : nullptr);
    holes.Capture(source.holeData, baseline ? &baseline->holes : nullptr, other ? &other->holes : nullptr);
}

bool TerrainHistorySnapshot::Matches(const scene::TerrainComponent& current) const
{
    FBZZ_PROFILE_SCOPE("TerrainAuthoring::ValidateUndoSnapshot");
    return TerrainAuthoringMetadataEqual(metadata, current) && indices.Matches(current.splatIndices)
        && weights.Matches(current.splatWeights) && holes.Matches(current.holeData)
        && heights.Matches(current.heightData);
}

scene::TerrainComponent TerrainHistorySnapshot::Materialize() const
{
    auto terrain = metadata;
    terrain.heightData = heights.Materialize();
    terrain.splatIndices = indices.Materialize();
    terrain.splatWeights = weights.Materialize();
    terrain.holeData = holes.Materialize();
    return terrain;
}

} // namespace fbzz::editor
