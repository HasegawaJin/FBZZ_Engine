/// @file    TerrainOperators.cpp
/// @brief   Terrain データ編集 Operator 群の登録順を決める入口 (RegisterTerrainOperators)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note Terrain の columns/rows は heightData / splatIndices / splatWeights / holeData のサイズと一体で、数値だけ変えると TerrainRenderPass/PhysicsSystem が不整合な配列を読む。Inspector と同じく TerrainComponent::Resize() を通し、変更前後を丸ごと Undo へ保持する。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>
#include "TerrainBrushOperatorsInternal.hpp"
#include "TerrainOperatorsInternal.hpp"

namespace fbzz::editor {

void RegisterTerrainScatterOperators(OperatorRegistry& registry);
void RegisterTerrainGrassOperators(OperatorRegistry& registry);

using namespace terrain_ops;

void RegisterTerrainOperators(OperatorRegistry& registry)
{
    RegisterTerrainBrushOperators(registry);
    RegisterTerrainDrainageOperator(registry);
    RegisterTerrainResizeOperator(registry);
    RegisterRiverRuleOperator(registry);
    RegisterTerrainReliefOperator(registry);
    RegisterTerrainSeamOperator(registry);
    RegisterTerrainAuthoringOperators(registry);
    RegisterTerrainMapOperators(registry);
    RegisterNaturalTerrainOperators(registry);
    RegisterTerrainScatterOperators(registry);
    RegisterTerrainAssetOperators(registry);
    RegisterTerrainGrassOperators(registry);
}

} // namespace fbzz::editor
