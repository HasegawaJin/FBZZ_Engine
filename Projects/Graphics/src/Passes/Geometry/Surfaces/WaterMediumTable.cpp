/// @file    WaterMediumTable.cpp
/// @brief   水中媒質の GPU テーブルの行数の計測と、水域・除外領域・プルーム・格子セルの行への詰め込み。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <Graphics/Renderer/Resources/Format.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer::water_medium {
namespace {
struct GridCell {
    std::vector<uint32_t> bodies; ///< このセルと重なる、パック対象の水域配列内の番号。
};

[[nodiscard]] uint32_t CellCoordinate(float value, float minimum, float span)
{
    const double normalized = (static_cast<double>(value) - minimum) / span;
    const double scaled = std::floor(normalized * GRID_RESOLUTION);
    return static_cast<uint32_t>(std::clamp(scaled, 0.0, static_cast<double>(GRID_RESOLUTION - 1u)));
}
}

uint32_t TableLayout::ChooseTileResolution(uint32_t bodyCount)
{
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
    m_globalBounds = {
        std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()
    };
    m_exclusionCount = 0;
    m_plumeCount = 0;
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
    const uint64_t gridHeaderStart = HEADER_ROWS + static_cast<uint64_t>(bodies.size()) * BODY_ROWS
        + m_exclusionCount * EXCLUSION_ROWS + m_plumeCount * PLUME_ROWS;
    const uint64_t candidateStart = gridHeaderStart + GRID_CELL_COUNT;
    const uint64_t rowCount = candidateStart + m_candidateCount;
    if (rowCount > MAXIMUM_TABLE_ROWS || rowCount > std::numeric_limits<uint32_t>::max()) {
        return false;
    }

    std::array<GridCell, GRID_CELL_COUNT> cells;
    for (uint32_t bodyIndex = 0; bodyIndex < bodies.size(); ++bodyIndex) {
        const BodyCandidate& body = bodies[bodyIndex];
        for (uint32_t z = body.cellMinZ; z <= body.cellMaxZ; ++z) {
            for (uint32_t x = body.cellMinX; x <= body.cellMaxX; ++x) {
                cells[z * GRID_RESOLUTION + x].bodies.push_back(bodyIndex);
            }
        }
    }

    outRows.clear();
    outRows.reserve(static_cast<size_t>(rowCount));
    outViewBodies.clear();
    outViewBodies.reserve(bodies.size());
    const uint32_t exclusionStart = HEADER_ROWS + static_cast<uint32_t>(bodies.size()) * BODY_ROWS;
    const uint32_t plumeStart = exclusionStart + static_cast<uint32_t>(m_exclusionCount) * EXCLUSION_ROWS;
    // Candidate indices follow all grid-cell headers; the shader adds each cell's relative candidate offset.
    const uint32_t candidateStartRow = static_cast<uint32_t>(candidateStart);
    float physicalMinimumY = std::numeric_limits<float>::infinity();
    float physicalMaximumY = -std::numeric_limits<float>::infinity();
    float opticalMaximumY = -std::numeric_limits<float>::infinity();
    for (const auto& body : bodies) {
        physicalMinimumY = (std::min)(physicalMinimumY, body.physicalMinimumY);
        physicalMaximumY = (std::max)(physicalMaximumY, body.physicalMaximumY);
        if (body.medium->opticalEnabled) {
            opticalMaximumY = (std::max)(opticalMaximumY, body.physicalMaximumY);
        }
    }
    const bool hasPhysicalBounds = IsFinite(physicalMinimumY) && IsFinite(physicalMaximumY)
        && physicalMinimumY < physicalMaximumY;
    // A caustics-only owner remains visible to interface and caustic passes, but cannot extend the optical march.
    const bool hasTighterOpticalMaximum = hasPhysicalBounds && IsFinite(opticalMaximumY)
        && opticalMaximumY >= physicalMinimumY && opticalMaximumY < physicalMaximumY;
    float verticalBoundsMode = hasPhysicalBounds ? 1.0f : 0.0f;
    if (hasTighterOpticalMaximum) {
        verticalBoundsMode = 2.0f;
    }
    outRows.emplace_back(static_cast<float>(0x574Du), 1.0f,
                         static_cast<float>(bodies.size()), static_cast<float>(rowCount));
    outRows.emplace_back(m_globalBounds);
    outRows.emplace_back(static_cast<float>(GRID_RESOLUTION), static_cast<float>(GRID_RESOLUTION),
                          static_cast<float>(gridHeaderStart), verticalBoundsMode);
    outRows.emplace_back(hasTighterOpticalMaximum ? opticalMaximumY : 0.0f,
                         static_cast<float>(exclusionStart), static_cast<float>(plumeStart),
                         static_cast<float>(candidateStartRow));
    outRows.emplace_back(static_cast<float>(ATLAS_RESOLUTION), static_cast<float>(ATLAS_RESOLUTION),
                         hasPhysicalBounds ? physicalMinimumY : 0.0f, hasPhysicalBounds ? physicalMaximumY : 0.0f);

    int32_t lastPriority = 0;
    bool hasLastPriority = false;
    float priorityRank = 0.0f;
    uint32_t exclusionIndex = 0;
    uint32_t plumeIndex = 0;
    for (uint32_t bodyIndex = 0; bodyIndex < bodies.size(); ++bodyIndex) {
        const BodyCandidate& candidate = bodies[bodyIndex];
        const WaterMediumInput& medium = *candidate.medium;
        if (!hasLastPriority || candidate.priority != lastPriority) {
            if (hasLastPriority) {
                priorityRank -= 1.0f;
            }
            lastPriority = candidate.priority;
            hasLastPriority = true;
        }
        const uint32_t tileCount = ATLAS_RESOLUTION / tileResolution;
        const uint32_t tileX = bodyIndex % tileCount;
        const uint32_t tileY = bodyIndex / tileCount;
        const float inverseAtlas = 1.0f / static_cast<float>(ATLAS_RESOLUTION);
        const float uMin = static_cast<float>(tileX * tileResolution) * inverseAtlas;
        const float vMin = static_cast<float>(tileY * tileResolution) * inverseAtlas;
        const float uMax = static_cast<float>((tileX + 1u) * tileResolution) * inverseAtlas;
        const float vMax = static_cast<float>((tileY + 1u) * tileResolution) * inverseAtlas;

        const float certifiedDisplacement = medium.analyticRectangle && !candidate.variableDepth
            ? candidate.certifiedDisplacement : 0.0f;
        // Positive row w certifies a wet interior; negative w is the Terrain packed-depth half-step for receiver lighting only.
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
        outRows.emplace_back(static_cast<float>(exclusionIndex),
                             static_cast<float>(candidate.exclusionIndices.size()),
                             static_cast<float>(plumeIndex),
                             static_cast<float>(candidate.plumeIndices.size()));
        float bodyKind = medium.analyticRectangle ? 1.0f : 0.0f;
        if (candidate.horizon) {
            bodyKind = 2.0f;
        }
        outRows.emplace_back(priorityRank, medium.opticalEnabled ? 1.0f : 0.0f,
                             medium.causticsEnabled ? 1.0f : 0.0f, bodyKind);
        exclusionIndex += static_cast<uint32_t>(candidate.exclusionIndices.size());
        plumeIndex += static_cast<uint32_t>(candidate.plumeIndices.size());
        outViewBodies.push_back({ candidate.inputIndex, tileX, tileY, candidate.bounds });
    }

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
    return outRows.size() == rowCount && outViewBodies.size() == bodies.size();
}
}
