/// @file    ColliderDebugHeightField.cpp
/// @brief   高さ場の当たり判定を、距離に応じた粗さの格子で表す。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "ColliderDebugGeometryDetail.hpp"
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::physics::collider_debug_detail
{
    namespace
    {
        constexpr int TILE_CELLS = 32; ///< 格子の粗さを 1 つに決めるタイルの、一辺のセル数。
        constexpr float SPACING_PER_DISTANCE = 0.07f; ///< 視点からの距離 1 m あたりの、格子の間隔 [m]。画面上の間隔をおよそ一定にする。
        constexpr float DIAGONAL_SPACING_RATIO = 0.4f; ///< セルがこの割合より大きく見える近さで、三角形の対角線も出す。

        /// @brief 同じ粗さで描く、セルの範囲。
        struct Tile
        {
            int columnBegin = 0; ///< 先頭の列。
            int columnEnd = 0; ///< 末尾の列の次。頂点の列としては末尾。
            int rowBegin = 0; ///< 先頭の行。
            int rowEnd = 0; ///< 末尾の行の次。頂点の行としては末尾。
            float distance = 0.0f; ///< 視点から、タイルを包むおよその球の表面までの距離 [m]。
        };

        /// @brief 列 column から step 先まで、または行方向に同じだけ伸びる線の、両側のセルが両方とも穴 (または範囲外) か。
        /// @param[in] alongColumns true なら列方向へ伸びる線、false なら行方向へ伸びる線。
        bool IsLineOverHole(const HeightFieldCollider& field, int column, int row, int length, bool alongColumns)
        {
            const auto isSolid = [&field](int cellColumn, int cellRow) {
                return cellColumn >= 0 && cellRow >= 0 && cellColumn < field.GetCols() - 1 && cellRow < field.GetRows() - 1
                    && !field.IsHoleCell(cellColumn, cellRow);
            };
            for (int offset = 0; offset < length; ++offset)
            {
                const int cellColumn = alongColumns ? column + offset : column;
                const int cellRow = alongColumns ? row : row + offset;
                const int neighborColumn = alongColumns ? cellColumn : cellColumn - 1;
                const int neighborRow = alongColumns ? cellRow - 1 : cellRow;
                if (isSolid(cellColumn, cellRow) || isSolid(neighborColumn, neighborRow)) {
                    return false;
                }
            }
            return true;
        }

        std::vector<Tile> CollectTiles(const HeightFieldCollider& field, const ColliderDebugView& view)
        {
            std::vector<Tile> tiles;
            const int lastColumn = field.GetCols() - 1;
            const int lastRow = field.GetRows() - 1;
            for (int row = 0; row < lastRow; row += TILE_CELLS)
            {
                for (int column = 0; column < lastColumn; column += TILE_CELLS)
                {
                    Tile tile{column, std::min(column + TILE_CELLS, lastColumn), row, std::min(row + TILE_CELLS, lastRow)};
                    const math::Vector3 firstCorner = field.WorldVertex(tile.columnBegin, tile.rowBegin);
                    const math::Vector3 lastCorner = field.WorldVertex(tile.columnEnd, tile.rowEnd);
                    const math::Vector3 rightCorner = field.WorldVertex(tile.columnEnd, tile.rowBegin);
                    const math::Vector3 bottomCorner = field.WorldVertex(tile.columnBegin, tile.rowEnd);
                    if (view.frustum) {
                        // 高さは全頂点を調べず、高さ場全体の範囲で代える。広めに取るだけなので、見えるタイルを落とさない。
                        AABB bounds = AABB{firstCorner, firstCorner}.Merge({lastCorner, lastCorner}).Merge({rightCorner, rightCorner}).Merge({bottomCorner, bottomCorner});
                        bounds.min.y = field.GetAABB().min.y;
                        bounds.max.y = field.GetAABB().max.y;
                        if (!view.frustum->IntersectsAABB(bounds.Center(), bounds.Extents())) {
                            continue;
                        }
                    }
                    const math::Vector3 center = field.WorldVertex((tile.columnBegin + tile.columnEnd) / 2, (tile.rowBegin + tile.rowEnd) / 2);
                    const float radius = std::max((lastCorner - firstCorner).Length(), (bottomCorner - rightCorner).Length()) * 0.5f;
                    tile.distance = std::max((center - view.cameraPosition).Length() - radius, 0.0f);
                    tiles.push_back(tile);
                }
            }
            // 線の上限に届いても、手前から順に残す。
            std::sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) { return a.distance < b.distance; });
            return tiles;
        }

        /// @brief 視点を使わないときの粗さ。全体が線の上限に収まる最小の 2 のべき乗を選ぶ。
        int UniformStep(const HeightFieldCollider& field)
        {
            int step = 1;
            while (static_cast<std::size_t>(field.GetCols() / step + 1) * static_cast<std::size_t>(field.GetRows() / step + 1) * 3
                > MAX_SURFACE_LINES) {
                step *= 2;
            }
            return step;
        }

        int StepForDistance(float distance, float worldCellSize)
        {
            int step = 1;
            while (step < TILE_CELLS && static_cast<float>(step) * worldCellSize < distance * SPACING_PER_DISTANCE) {
                step *= 2;
            }
            return step;
        }

        /// @brief 1 本の格子線を、step ごとの頂点を結ぶ線分で出す。
        /// @param[in,out] outline 高さ場の外周の線の追加先。
        /// @param[in,out] surface 外周以外の線の追加先。
        void AppendGridLines(const HeightFieldCollider& field, const Tile& tile, int step,
                             ColliderDebugGeometry& outline, ColliderDebugGeometry& surface)
        {
            const int lastColumn = field.GetCols() - 1;
            const int lastRow = field.GetRows() - 1;
            // タイルの終わりの線は次のタイルが出す。高さ場の端だけは自分で出す。
            const int rowLimit = tile.rowEnd == lastRow ? lastRow : tile.rowEnd - 1;
            for (int line = tile.rowBegin; line <= rowLimit; line = line < lastRow ? std::min(line + step, lastRow) : line + 1)
            {
                auto& target = line == 0 || line == lastRow ? outline : surface;
                for (int column = tile.columnBegin; column < tile.columnEnd; column += step)
                {
                    const int end = std::min(column + step, tile.columnEnd);
                    if (!IsLineOverHole(field, column, line, end - column, true)) {
                        AppendLine(target, field.WorldVertex(column, line), field.WorldVertex(end, line));
                    }
                }
            }
            const int columnLimit = tile.columnEnd == lastColumn ? lastColumn : tile.columnEnd - 1;
            for (int line = tile.columnBegin; line <= columnLimit; line = line < lastColumn ? std::min(line + step, lastColumn) : line + 1)
            {
                auto& target = line == 0 || line == lastColumn ? outline : surface;
                for (int row = tile.rowBegin; row < tile.rowEnd; row += step)
                {
                    const int end = std::min(row + step, tile.rowEnd);
                    if (!IsLineOverHole(field, line, row, end - row, false)) {
                        AppendLine(target, field.WorldVertex(line, row), field.WorldVertex(line, end));
                    }
                }
            }
        }

        /// @brief セルを 2 枚の三角形に分ける対角線を出す。向きは衝突の判定に使う三角形と同じ。
        void AppendDiagonals(const HeightFieldCollider& field, const Tile& tile, ColliderDebugGeometry& surface)
        {
            for (int row = tile.rowBegin; row < tile.rowEnd; ++row) {
                for (int column = tile.columnBegin; column < tile.columnEnd; ++column) {
                    if (!field.IsHoleCell(column, row)) {
                        AppendLine(surface, field.WorldVertex(column + 1, row), field.WorldVertex(column, row + 1));
                    }
                }
            }
        }
    }

    ColliderDebugGeometry BuildHeightFieldGeometry(const HeightFieldCollider& field, const ColliderDebugView& view)
    {
        if (field.GetCols() < 2 || field.GetRows() < 2) {
            return {};
        }

        const float worldCellSize = (field.WorldVertex(1, 0) - field.WorldVertex(0, 0)).Length();
        const int uniformStep = UniformStep(field);
        ColliderDebugGeometry outline;
        ColliderDebugGeometry surface;
        for (const Tile& tile : CollectTiles(field, view))
        {
            if (surface.lines.size() >= MAX_SURFACE_LINES || outline.lines.size() >= MAX_OUTLINE_LINES) {
                break;
            }
            const int step = view.enabled ? StepForDistance(tile.distance, worldCellSize) : uniformStep;
            AppendGridLines(field, tile, step, outline, surface);

            const bool nearEnough = tile.distance * SPACING_PER_DISTANCE < worldCellSize * DIAGONAL_SPACING_RATIO;
            if (step == 1 && (!view.enabled || nearEnough)) {
                AppendDiagonals(field, tile, surface);
            }
        }

        outline.outlineLineCount = outline.lines.size();
        outline.lines.insert(outline.lines.end(), surface.lines.begin(), surface.lines.end());
        return outline;
    }
}
