/// @file    TerrainToolState.cpp
/// @brief   TerrainToolState のブラシ上限とキー入力による寸法調整の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainToolState.hpp"
#include "TerrainScatter.hpp"
#include <algorithm>

namespace fbzz::editor {

float TerrainToolState::BrushRadiusLimit() const
{
    return mode == TerrainToolMode::Paint ? TERRAIN_PAINT_MAX_BRUSH_RADIUS : 50.0f;
}

bool TerrainToolState::IsInstancePaint() const
{
    return mode == TerrainToolMode::Paint && paintTarget == TerrainPaintTarget::Instances;
}

bool TerrainToolState::IsHeightStampPaint() const
{
    return mode == TerrainToolMode::Paint && paintTarget == TerrainPaintTarget::HeightMap;
}

bool TerrainToolState::IsGrassPaint() const
{
    return mode == TerrainToolMode::Paint && paintTarget == TerrainPaintTarget::Grass;
}

void TerrainToolState::StepBrushByKeys(const TerrainStepKeys& keys)
{
    const bool decrease = keys.decrease;
    const bool increase = keys.increase;
    const bool shift = keys.shift;
    const float radiusLimit = BrushRadiusLimit();
    brush.radius = std::min(brush.radius, radiusLimit);

    // 刻み幅は半径の 1 割。小さい半径でも動くよう下限を設ける。
    const float radiusStep   = std::max(0.5f, brush.radius * 0.1f);
    const float strengthStep = 0.02f;
    if (decrease) {
        if (shift) {
            brush.strength = std::clamp(brush.strength - strengthStep, 0.001f, 1.0f);
        } else {
            brush.radius   = std::clamp(brush.radius   - radiusStep,   0.5f, radiusLimit);
        }
    }
    if (increase) {
        if (shift) {
            brush.strength = std::clamp(brush.strength + strengthStep, 0.001f, 1.0f);
        } else {
            brush.radius   = std::clamp(brush.radius   + radiusStep,   0.5f, radiusLimit);
        }
    }
}

} // namespace fbzz::editor
