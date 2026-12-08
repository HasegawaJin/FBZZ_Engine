/// @file    WaterMediumResources.cpp
/// @brief   ビューごとの水中媒質のテーブルとアトラスを、上限つきで準備する (PrepareWaterMediumResources)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {
namespace {

void AppendDisabled(std::vector<uint64_t>& disabled, std::unordered_set<uint64_t>& seen, uint64_t key)
{
    if (seen.insert(key).second) {
        disabled.push_back(key);
    }
}

void DisableBodies(const std::vector<water_medium::BodyCandidate>& bodies,
                   std::vector<uint64_t>& disabled,
                   std::unordered_set<uint64_t>& seen)
{
    for (const water_medium::BodyCandidate& body : bodies) {
        AppendDisabled(disabled, seen, body.ownerKey);
    }
}

void ClearPreparedState(RenderPassContext& ctx, RenderViewResources& viewTargets)
{
    ctx.waterMediumPlanned = false;
    ctx.waterInterfacePlanned = false;
    ctx.waterOpticalDryTiles = {};
    ctx.waterMediumQualityLimited = false;
    ctx.handles.waterMediumAtlasRT = &viewTargets.waterMediumAtlasRT;
    ctx.handles.waterInterfaceRT = &viewTargets.waterInterfaceRT;
    ctx.handles.waterMediumTable = {};
    ctx.handles.waterMediumBodyCount = 0;
    ctx.handles.waterMediumTileResolution = 0;
    ctx.handles.waterMediumBodies.clear();
    ctx.handles.waterMediumDisabledOwnerKeys.clear();
    ctx.handles.waterMediumQualityLimitedOwnerKeys.clear();
}

void ReportDisabledOwners(const RenderViewResources& viewTargets,
                          const ResourceManager& resources,
                          uint64_t sceneGeneration,
                          std::vector<uint64_t> ownerKeys)
{
    std::sort(ownerKeys.begin(), ownerKeys.end());
    ownerKeys.erase(std::unique(ownerKeys.begin(), ownerKeys.end()), ownerKeys.end());

    struct DiagnosticState {
        const ResourceManager* resources = nullptr;  ///< 診断の対象の資源管理器 (非所有)。
        uint64_t sceneGeneration = 0;  ///< 診断したシーンの世代。
        std::vector<uint64_t> ownerKeys;  ///< 診断対象の所有者キー。
    };
    static std::mutex diagnosticMutex;
    static std::unordered_map<const RenderViewResources*, DiagnosticState> diagnosticStates;

    bool changed = false;
    {
        const std::lock_guard<std::mutex> lock(diagnosticMutex);
        DiagnosticState& state = diagnosticStates[&viewTargets];
        changed = state.resources != &resources || state.sceneGeneration != sceneGeneration
            || state.ownerKeys != ownerKeys;
        state.resources = &resources;
        state.sceneGeneration = sceneGeneration;
        state.ownerKeys = ownerKeys;
        if (diagnosticStates.size() > 32u) {
            for (auto it = diagnosticStates.begin(); it != diagnosticStates.end();) {
                if (it->first != &viewTargets) {
                    it = diagnosticStates.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
    }
    if (!changed || ownerKeys.empty()) {
        return;
    }

    std::string visibleKeys;
    constexpr size_t MAXIMUM_LOGGED_KEYS = 16u;
    const size_t visibleCount = (std::min)(ownerKeys.size(), MAXIMUM_LOGGED_KEYS);
    for (size_t index = 0; index < visibleCount; ++index) {
        if (index > 0u) {
            visibleKeys += ",";
        }
        visibleKeys += std::to_string(ownerKeys[index]);
    }
    const size_t omittedCount = ownerKeys.size() - visibleCount;
    FBZZ_LOG_WARN("Water medium disabled %zu owner(s) in scene generation %llu; owner keys: %s%s",
                  ownerKeys.size(), static_cast<unsigned long long>(sceneGeneration),
                  visibleKeys.c_str(), omittedCount > 0u ? " (additional keys omitted)" : "");
}

} // namespace

bool PrepareWaterMediumResources(RenderPassContext& ctx, RenderViewResources& viewTargets)
{
    using namespace water_medium;
    ClearPreparedState(ctx, viewTargets);
    const auto finish = [&](bool prepared) {
        ReportDisabledOwners(viewTargets,
                             ctx.resources,
                             ctx.renderInputs ? ctx.renderInputs->sceneGeneration : 0u,
                             ctx.handles.waterMediumDisabledOwnerKeys);
        return prepared;
    };
    if (!ctx.renderInputs || ctx.width == 0u || ctx.height == 0u) {
        return finish(false);
    }

    std::vector<BodyCandidate> bodies;
    bodies.reserve((std::min)(ctx.renderInputs->View().water.size(), static_cast<size_t>(MAXIMUM_BODIES)));
    std::unordered_set<uint64_t> disabledKeys;
    std::unordered_set<uint64_t> duplicateKeys;
    std::unordered_set<uint64_t> seenKeys;
    for (size_t inputIndex = 0; inputIndex < ctx.renderInputs->View().water.size(); ++inputIndex) {
        const RenderWaterInput& input = ctx.renderInputs->View().water[inputIndex];
        const WaterMediumInput& medium = input.medium;
        // A hidden alias must not invalidate a visible body with the same stable owner key.
        if (input.layer >= 32u || (ctx.cullingMask & (1u << input.layer)) == 0u) {
            continue;
        }
        if (!medium.opticalEnabled && !medium.causticsEnabled && medium.exclusions.empty()) {
            continue;
        }
        if (seenKeys.contains(medium.stableOwnerKey)) {
            duplicateKeys.insert(medium.stableOwnerKey);
        }
        else {
            seenKeys.insert(medium.stableOwnerKey);
        }
        if (inputIndex > std::numeric_limits<uint32_t>::max() || !HasValidSource(input)) {
            AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, medium.stableOwnerKey);
            continue;
        }
        bodies.push_back({ static_cast<uint32_t>(inputIndex), medium.stableOwnerKey, medium.priority, &medium, {} });
        bodies.back().variableDepth = input.constants.terrainInfoParams.x > 0.5f && !medium.depthIsUniform;
        // Signed UNORM16 spans twice the depth range; half a quantization step is range / 65535.
        bodies.back().depthQuantization = (std::max)(input.constants.terrainInfoParams.y, 0.0f) / 65535.0f;
    }

    if (!duplicateKeys.empty()) {
        std::erase_if(bodies, [&](const BodyCandidate& body) {
            if (!duplicateKeys.contains(body.ownerKey)) {
                return false;
            }
            AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, body.ownerKey);
            return true;
        });
    }
    if (bodies.empty()) {
        return finish(false);
    }

    math::Frustum generatedFrustum;
    const math::Frustum* frustum = ctx.cameraFrustum;
    if (!frustum) {
        generatedFrustum = math::Frustum::FromViewProjection(ctx.camera.GetGpuViewProjection());
        frustum = &generatedFrustum;
    }
    math::Vector4 viewBounds;
    if (!ComputeCameraXZBounds(ctx.camera, viewBounds)) {
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }

    std::vector<BodyCandidate> visible;
    visible.reserve(bodies.size());
    for (BodyCandidate& body : bodies) {
        const RenderWaterInput& input = ctx.renderInputs->View().water[body.inputIndex];
        body.horizon = input.farOceanEnabled && input.medium.analyticRectangle;
        if (!body.horizon && ctx.frustumCullingEnabled && !IsVisibleInFrustum(input, *frustum)) {
            continue;
        }
        const float horizontalMargin = IsFinite(input.margin.horizontal)
            ? (std::max)(input.margin.horizontal, 0.0f) : 0.0f;
        if (body.horizon) {
            math::Vector2 localMinimum, localMaximum;
            if (!ResolveWaterHorizonRectangle(input, ctx.camera, localMinimum, localMaximum)) {
                AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, body.ownerKey);
                continue;
            }
            body.bounds = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
            for (float x : {localMinimum.x, localMaximum.x}) {
                for (float z : {localMinimum.y, localMaximum.y}) {
                    const auto world = input.constants.worldMatrix * math::Vector4{x, 0.0f, z, 1.0f};
                    body.bounds.x = (std::min)(body.bounds.x, world.x - horizontalMargin);
                    body.bounds.y = (std::min)(body.bounds.y, world.z - horizontalMargin);
                    body.bounds.z = (std::max)(body.bounds.z, world.x + horizontalMargin);
                    body.bounds.w = (std::max)(body.bounds.w, world.z + horizontalMargin);
                }
            }
        } else if (!ClipToViewAndLightRange(*body.medium, viewBounds, horizontalMargin, body.bounds)) {
            continue;
        }
        if (!body.BuildQueryBounds(input) || !body.GatherRelevantFeatures()) {
            AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, body.ownerKey);
            continue;
        }
        visible.push_back(body);
    }
    bodies = std::move(visible);
    if (bodies.empty()) {
        return finish(false);
    }

    std::sort(bodies.begin(), bodies.end(), [](const BodyCandidate& left, const BodyCandidate& right) {
        if (left.priority != right.priority) {
            return left.priority > right.priority;
        }
        return left.ownerKey < right.ownerKey;
    });
    if (bodies.size() > MAXIMUM_BODIES) {
        for (size_t i = MAXIMUM_BODIES; i < bodies.size(); ++i) {
            AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, bodies[i].ownerKey);
        }
        bodies.resize(MAXIMUM_BODIES);
    }

    if (!WaterMediumPipelineResourcesReady(ctx.resources)) {
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }
    const RenderTargetDesc targetDesc{ 1u, Format::RGBA32F, true, true };
    viewTargets.waterMediumAtlasRT.Ensure(ctx.resources, ATLAS_RESOLUTION, ATLAS_RESOLUTION, targetDesc);
    viewTargets.waterInterfaceRT.Ensure(ctx.resources, ctx.width, ctx.height, targetDesc);
    if (!viewTargets.waterMediumAtlasRT.IsValid() || !viewTargets.waterInterfaceRT.IsValid()) {
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }

    TableLayout layout;
    uint64_t rowCount = layout.Measure(bodies);
    while (!bodies.empty() && rowCount > MAXIMUM_TABLE_ROWS) {
        AppendDisabled(ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys, bodies.back().ownerKey);
        bodies.pop_back();
        rowCount = bodies.empty() ? 0u : layout.Measure(bodies);
    }
    if (bodies.empty() || rowCount == 0u || rowCount > MAXIMUM_TABLE_ROWS) {
        return finish(false);
    }

    const uint32_t tileResolution = TableLayout::ChooseTileResolution(static_cast<uint32_t>(bodies.size()));
    std::vector<math::Vector4> rows;
    if (!layout.Pack(bodies, tileResolution, rows, ctx.handles.waterMediumBodies)) {
        ctx.handles.waterMediumBodies.clear();
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }
    const ResourceHandle<StructuredBufferTag> table = viewTargets.waterMediumTablePool.Acquire(
        ctx.resources, rows.size(), static_cast<uint32_t>(sizeof(math::Vector4)));
    if (!table.IsValid()) {
        ctx.handles.waterMediumBodies.clear();
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }
    ctx.resources.Update(table, rows.data(), rows.size() * sizeof(math::Vector4));
    if (!ctx.resources.Get(table)) {
        ctx.handles.waterMediumBodies.clear();
        DisableBodies(bodies, ctx.handles.waterMediumDisabledOwnerKeys, disabledKeys);
        return finish(false);
    }

    ctx.handles.waterMediumTable = table;
    ScreenTileRows screenTiles{};
    if (BuildScreenTileRows(ctx, bodies, screenTiles)) {
        for (size_t word = 0; word < ctx.waterOpticalDryTiles.size(); ++word) {
            const uint32_t wet = static_cast<uint32_t>(screenTiles[word * 2])
                | (static_cast<uint32_t>(screenTiles[word * 2 + 1]) << 16u);
            ctx.waterOpticalDryTiles[word] = ~wet;
        }
    }
    ctx.handles.waterMediumBodyCount = static_cast<uint32_t>(bodies.size());
    ctx.handles.waterMediumTileResolution = tileResolution;
    ctx.waterMediumQualityLimited = tileResolution < MAXIMUM_TILE_RESOLUTION;
    if (ctx.waterMediumQualityLimited) {
        ctx.handles.waterMediumQualityLimitedOwnerKeys.reserve(bodies.size());
        for (const BodyCandidate& body : bodies) {
            ctx.handles.waterMediumQualityLimitedOwnerKeys.push_back(body.ownerKey);
        }
    }
    ctx.waterMediumPlanned = true;
    ctx.waterInterfacePlanned = true;
    return finish(true);
}

} // namespace fbzz::renderer
