/// @file    WaterMediumTable.cpp
/// @brief   水中媒質の GPU テーブルの行数の計測と、水域・除外領域・プルーム・格子セルの行への詰め込み。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <Graphics/RHI/Resources/Format.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer::water_medium {
namespace {
/// @brief 検索用の格子 (空間グリッド) の 1 つのセル。そのセルと重なる水域の番号を持つ。
struct GridCell {
    std::vector<uint32_t> bodies; ///< このセルと重なる、パック対象の水域配列内の番号。
};

[[nodiscard]] uint32_t CellCoordinate(float value, float minimum, float span)
{
    // ワールド座標の値を、全体の範囲の中での格子のセル番号へ変換する。範囲の外へはみ出した値は、端のセルに収める。
    const double normalized = (static_cast<double>(value) - minimum) / span;
    const double scaled = std::floor(normalized * GRID_RESOLUTION);
    return static_cast<uint32_t>(std::clamp(scaled, 0.0, static_cast<double>(GRID_RESOLUTION - 1u)));
}

using GridCells = std::array<GridCell, GRID_CELL_COUNT>;

/// @brief 表の各部分の開始位置 (行番号)。
struct TableOffsets {
    uint64_t rowCount;        ///< 表全体の行数。
    uint64_t gridHeaderStart; ///< 格子セルの先頭位置の行の開始位置。
    uint32_t exclusionStart;  ///< 排除ボックスの行の開始位置。
    uint32_t plumeStart;      ///< プルームの行の開始位置。
    uint32_t candidateStart;  ///< 候補の番号の行の開始位置。
};

/// @brief 全水域の物理的な高さの範囲と、光学の計算の最大の高さ。
struct VerticalBounds {
    float physicalMinimumY = std::numeric_limits<float>::infinity();   ///< 物理的な高さの最小。
    float physicalMaximumY = -std::numeric_limits<float>::infinity();  ///< 物理的な高さの最大。
    float opticalMaximumY = -std::numeric_limits<float>::infinity();   ///< 光学の計算を行う水域の最大の高さ。
    bool hasPhysicalBounds = false;       ///< 物理的な範囲が有効か。
    bool hasTighterOpticalMaximum = false; ///< 光学の最大の高さが、全体より低いか。
};

/// @brief 水域の優先度の順位と、排除ボックス・プルームの通し番号。水域を順に書くあいだ持ち回る。
struct BodyRowCursor {
    int32_t lastPriority = 0;       ///< 直前の水域の優先度。
    bool hasLastPriority = false;   ///< 直前の水域があるか。
    float priorityRank = 0.0f;      ///< 優先度の順位。同じ優先度の水域は同じ値。
    uint32_t exclusionIndex = 0;    ///< 次の水域が使う排除ボックスの通し番号。
    uint32_t plumeIndex = 0;        ///< 次の水域が使うプルームの通し番号。
};

/// @brief 水域が重なる格子のセルへ、水域の番号を登録する。シェーダーが、画素の位置から、そこに影響する水域を素早く探すために使う。
void AssignGridCells(const std::vector<BodyCandidate>& bodies, GridCells& cells)
{
    for (uint32_t bodyIndex = 0; bodyIndex < bodies.size(); ++bodyIndex) {
        const BodyCandidate& body = bodies[bodyIndex];
        for (uint32_t z = body.cellMinZ; z <= body.cellMaxZ; ++z) {
            for (uint32_t x = body.cellMinX; x <= body.cellMaxX; ++x) {
                cells[z * GRID_RESOLUTION + x].bodies.push_back(bodyIndex);
            }
        }
    }
}

/// @brief 全水域の物理的な高さの範囲と、光学の計算を行う水域の最大の高さを求める。
/// @note コースティクス (水面で屈折した光が底に作る明るい模様) だけを持つ水域は、境界の描画やコースティクスのパスには必要だが、光を進める計算 (光学) の範囲は広げない。そのため、光学の最大の高さが、全体より低いときは、専用のモードで伝える。
VerticalBounds ComputeVerticalBounds(const std::vector<BodyCandidate>& bodies)
{
    VerticalBounds bounds;
    for (const auto& body : bodies) {
        bounds.physicalMinimumY = (std::min)(bounds.physicalMinimumY, body.physicalMinimumY);
        bounds.physicalMaximumY = (std::max)(bounds.physicalMaximumY, body.physicalMaximumY);
        if (body.medium->opticalEnabled) {
            bounds.opticalMaximumY = (std::max)(bounds.opticalMaximumY, body.physicalMaximumY);
        }
    }
    bounds.hasPhysicalBounds = IsFinite(bounds.physicalMinimumY) && IsFinite(bounds.physicalMaximumY)
        && bounds.physicalMinimumY < bounds.physicalMaximumY;
    bounds.hasTighterOpticalMaximum = bounds.hasPhysicalBounds && IsFinite(bounds.opticalMaximumY)
        && bounds.opticalMaximumY >= bounds.physicalMinimumY && bounds.opticalMaximumY < bounds.physicalMaximumY;
    return bounds;
}

/// @brief 表のヘッダーを書く。最初の値 0x574D は、'WM' (Water Medium) を表す印で、シェーダーが表の形式を確かめるために使う。
/// 続いて、全体の範囲・格子の大きさ・各部分の開始位置・アトラスの大きさを書く。
void AppendHeaderRows(std::vector<math::Vector4>& outRows, const math::Vector4& globalBounds, size_t bodyCount,
    const TableOffsets& offsets, const VerticalBounds& vertical)
{
    float verticalBoundsMode = vertical.hasPhysicalBounds ? 1.0f : 0.0f;
    if (vertical.hasTighterOpticalMaximum) {
        verticalBoundsMode = 2.0f;
    }
    outRows.emplace_back(static_cast<float>(0x574Du), 1.0f,
                         static_cast<float>(bodyCount), static_cast<float>(offsets.rowCount));
    outRows.emplace_back(globalBounds);
    outRows.emplace_back(static_cast<float>(GRID_RESOLUTION), static_cast<float>(GRID_RESOLUTION),
                          static_cast<float>(offsets.gridHeaderStart), verticalBoundsMode);
    outRows.emplace_back(vertical.hasTighterOpticalMaximum ? vertical.opticalMaximumY : 0.0f,
                         static_cast<float>(offsets.exclusionStart), static_cast<float>(offsets.plumeStart),
                         static_cast<float>(offsets.candidateStart));
    outRows.emplace_back(static_cast<float>(ATLAS_RESOLUTION), static_cast<float>(ATLAS_RESOLUTION),
                         vertical.hasPhysicalBounds ? vertical.physicalMinimumY : 0.0f,
                         vertical.hasPhysicalBounds ? vertical.physicalMaximumY : 0.0f);
}

/// @brief 水域 1 つぶんの行を書く。水域ごとに、アトラスのどのタイルを使うかを決め、タイルの UV の範囲を求めて書く。
/// ワールドからローカルへの変換・光の吸収と散乱・水面と底の高さ・深さの限界・コースティクスの強さ・光を進める段数 (16 から 64 に収める)・範囲・排除ボックスとプルームの範囲・優先順位と種類も書く。
void AppendBodyRows(std::vector<math::Vector4>& outRows, const BodyCandidate& candidate, uint32_t tileX, uint32_t tileY,
    uint32_t tileResolution, BodyRowCursor& cursor)
{
    const WaterMediumInput& medium = *candidate.medium;
    // 水域を、優先度の順に並べた順位を数える。優先度が同じ水域は、同じ順位にする。
    if (!cursor.hasLastPriority || candidate.priority != cursor.lastPriority) {
        if (cursor.hasLastPriority) {
            cursor.priorityRank -= 1.0f;
        }
        cursor.lastPriority = candidate.priority;
        cursor.hasLastPriority = true;
    }
    const float inverseAtlas = 1.0f / static_cast<float>(ATLAS_RESOLUTION);
    const float uMin = static_cast<float>(tileX * tileResolution) * inverseAtlas;
    const float vMin = static_cast<float>(tileY * tileResolution) * inverseAtlas;
    const float uMax = static_cast<float>((tileX + 1u) * tileResolution) * inverseAtlas;
    const float vMax = static_cast<float>((tileY + 1u) * tileResolution) * inverseAtlas;

    const float certifiedDisplacement = medium.analyticRectangle && !candidate.variableDepth
        ? candidate.certifiedDisplacement : 0.0f;
    // w の値が正のときは、水域の内部が必ず水で満たされていることを保証する値。負のときは、地形の深度をまとめて保存する場合の半ステップで、受け側のライティングにだけ使う。
    outRows.emplace_back(medium.localHalfExtent.x, medium.localHalfExtent.y,
                          candidate.variableDepth ? 1.0f : 0.0f,
                          candidate.variableDepth ? -candidate.depthQuantization : certifiedDisplacement);
    outRows.insert(outRows.end(), medium.worldToLocalRows.begin(), medium.worldToLocalRows.end());
    outRows.push_back(medium.absorptionPhaseG);
    outRows.push_back(medium.scatteringLight);
    outRows.emplace_back(medium.surfaceY, medium.bottomY, medium.depthLimit, medium.maxDistance);
    outRows.emplace_back(medium.transitionDepth, medium.causticsIntensity, medium.distortion,
                         static_cast<float>(std::clamp(medium.lightSteps, 16, 64)));
    outRows.emplace_back(uMin, vMin, uMax, vMax);
    outRows.push_back(candidate.bounds);
    outRows.emplace_back(static_cast<float>(cursor.exclusionIndex),
                         static_cast<float>(candidate.exclusionIndices.size()),
                         static_cast<float>(cursor.plumeIndex),
                         static_cast<float>(candidate.plumeIndices.size()));
    float bodyKind = medium.analyticRectangle ? 1.0f : 0.0f;
    if (candidate.horizon) {
        bodyKind = 2.0f;
    }
    outRows.emplace_back(cursor.priorityRank, medium.opticalEnabled ? 1.0f : 0.0f,
                         medium.causticsEnabled ? 1.0f : 0.0f, bodyKind);
    cursor.exclusionIndex += static_cast<uint32_t>(candidate.exclusionIndices.size());
    cursor.plumeIndex += static_cast<uint32_t>(candidate.plumeIndices.size());
}

/// @brief 排除ボックスの行、続けてプルームの行を、水域の順に書く。
void AppendExclusionAndPlumeRows(std::vector<math::Vector4>& outRows, const std::vector<BodyCandidate>& bodies)
{
    for (const BodyCandidate& body : bodies) {
        for (uint32_t index : body.exclusionIndices) {
            const WaterMediumExclusionInput& exclusion = body.medium->exclusions[index];
            outRows.insert(outRows.end(), exclusion.worldToLocalRows.begin(), exclusion.worldToLocalRows.end());
            outRows.emplace_back(exclusion.halfExtent.x, exclusion.halfExtent.y, exclusion.halfExtent.z, 0.0f);
        }
    }
    for (const BodyCandidate& body : bodies) {
        for (uint32_t index : body.plumeIndices) {
            const WaterMediumPlumeInput& plume = body.medium->plumes[index];
            outRows.push_back(plume.worldPositionRadius);
            outRows.push_back(plume.scatteringDensity);
        }
    }
}

/// @brief 格子のセルごとの候補の先頭位置と数を書き、続いて候補の番号を書く。
void AppendGridRows(std::vector<math::Vector4>& outRows, const GridCells& cells)
{
    uint32_t firstCandidate = 0;
    for (const GridCell& cell : cells) {
        outRows.emplace_back(static_cast<float>(firstCandidate), static_cast<float>(cell.bodies.size()), 0.0f, 0.0f);
        firstCandidate += static_cast<uint32_t>(cell.bodies.size());
    }
    for (const GridCell& cell : cells) {
        for (uint32_t bodyIndex : cell.bodies) {
            outRows.emplace_back(static_cast<float>(bodyIndex), 0.0f, 0.0f, 0.0f);
        }
    }
}
}

uint32_t TableLayout::ChooseTileResolution(uint32_t bodyCount)
{
    // 水域の数に応じて、アトラスの 1 区画 (タイル) の解像度を選ぶ。水域が少ないほど細かく (512 / 256 / 128)、多いほど粗くして、1 枚のアトラスに全部入るようにする。
    if (bodyCount <= 4u) {
        return 512u;
    }
    if (bodyCount <= 16u) {
        return 256u;
    }
    if (bodyCount <= 64u) {
        return 128u;
    }
    return MINIMUM_TILE_RESOLUTION;
}

uint64_t TableLayout::Measure(std::vector<BodyCandidate>& bodies)
{
    // GPU の表 (水中の媒質の情報を行で並べた物) が何行になるかを数える。同時に、全水域を包む範囲と、各水域が重なる格子のセルの範囲を求める。範囲が不正なときは UINT64_MAX を返す。
    m_globalBounds = {
        std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()
    };
    m_exclusionCount = 0;
    m_plumeCount = 0;
    // 排除ボックスとプルームを、水域の順に並べて書く。
    for (const BodyCandidate& body : bodies) {
        m_globalBounds.x = (std::min)(m_globalBounds.x, body.bounds.x);
        m_globalBounds.y = (std::min)(m_globalBounds.y, body.bounds.y);
        m_globalBounds.z = (std::max)(m_globalBounds.z, body.bounds.z);
        m_globalBounds.w = (std::max)(m_globalBounds.w, body.bounds.w);
        m_exclusionCount += body.exclusionIndices.size();
        m_plumeCount += body.plumeIndices.size();
    }

    const float spanX = m_globalBounds.z - m_globalBounds.x;
    const float spanZ = m_globalBounds.w - m_globalBounds.y;
    if (!IsFinite(spanX) || !IsFinite(spanZ)
        || !(spanX > MINIMUM_BOUNDS_SPAN) || !(spanZ > MINIMUM_BOUNDS_SPAN)) {
        return UINT64_MAX;
    }

    m_candidateCount = 0;
    for (BodyCandidate& body : bodies) {
        body.cellMinX = CellCoordinate(body.bounds.x, m_globalBounds.x, spanX);
        body.cellMinZ = CellCoordinate(body.bounds.y, m_globalBounds.y, spanZ);
        body.cellMaxX = CellCoordinate(body.bounds.z, m_globalBounds.x, spanX);
        body.cellMaxZ = CellCoordinate(body.bounds.w, m_globalBounds.y, spanZ);
        const uint64_t cellsX = body.cellMaxX - body.cellMinX + 1u;
        const uint64_t cellsZ = body.cellMaxZ - body.cellMinZ + 1u;
        m_candidateCount += cellsX * cellsZ;
    }

    return HEADER_ROWS + static_cast<uint64_t>(bodies.size()) * BODY_ROWS
        + m_exclusionCount * EXCLUSION_ROWS + m_plumeCount * PLUME_ROWS
        + GRID_CELL_COUNT + m_candidateCount;
}

bool TableLayout::Pack(const std::vector<BodyCandidate>& bodies, uint32_t tileResolution,
    std::vector<math::Vector4>& outRows, std::vector<RenderPassHandles::WaterMediumViewBody>& outViewBodies) const
{
    // 水域の情報を、シェーダーが読む表 (Vector4 の行の並び) へ詰める。並びは、ヘッダー・水域ごとの行・排除ボックス・プルーム・格子のセルの先頭・候補の番号の順。
    // 表が大きすぎるときは偽を返す。シェーダー側の読み方と同じ並びにしなければならない。
    const uint64_t gridHeaderStart = HEADER_ROWS + static_cast<uint64_t>(bodies.size()) * BODY_ROWS
        + m_exclusionCount * EXCLUSION_ROWS + m_plumeCount * PLUME_ROWS;
    const uint64_t candidateStart = gridHeaderStart + GRID_CELL_COUNT;
    const uint64_t rowCount = candidateStart + m_candidateCount;
    if (rowCount > MAXIMUM_TABLE_ROWS || rowCount > std::numeric_limits<uint32_t>::max()) {
        return false;
    }

    GridCells cells;
    AssignGridCells(bodies, cells);

    outRows.clear();
    outRows.reserve(static_cast<size_t>(rowCount));
    outViewBodies.clear();
    outViewBodies.reserve(bodies.size());
    const uint32_t exclusionStart = HEADER_ROWS + static_cast<uint32_t>(bodies.size()) * BODY_ROWS;
    // 候補の番号は、全セルのヘッダーの後ろに並ぶ。シェーダーは、各セルの先頭位置 (ここからの相対) を足して読む。
    const TableOffsets offsets{rowCount, gridHeaderStart, exclusionStart,
        exclusionStart + static_cast<uint32_t>(m_exclusionCount) * EXCLUSION_ROWS, static_cast<uint32_t>(candidateStart)};
    AppendHeaderRows(outRows, m_globalBounds, bodies.size(), offsets, ComputeVerticalBounds(bodies));

    // 水域ごとの行を書く。同時に、水域が使うアトラスのタイルの位置を記録する。
    BodyRowCursor cursor;
    const uint32_t tileCount = ATLAS_RESOLUTION / tileResolution;
    for (uint32_t bodyIndex = 0; bodyIndex < bodies.size(); ++bodyIndex) {
        const BodyCandidate& candidate = bodies[bodyIndex];
        const uint32_t tileX = bodyIndex % tileCount;
        const uint32_t tileY = bodyIndex / tileCount;
        AppendBodyRows(outRows, candidate, tileX, tileY, tileResolution, cursor);
        outViewBodies.push_back({ candidate.inputIndex, tileX, tileY, candidate.bounds });
    }
    AppendExclusionAndPlumeRows(outRows, bodies);
    AppendGridRows(outRows, cells);
    return outRows.size() == rowCount && outViewBodies.size() == bodies.size();
}
}
