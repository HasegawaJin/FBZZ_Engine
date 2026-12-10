/// @file    RenderSettingsFormatGoldenTests.cpp
/// @brief   描画設定の保存形式 (キー・順序・既定値・型・読み戻し) を固定する黄金テスト。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 項目リスト (SettingField) 駆動へ置き換える前の実装が出力した呼び出し列を、そのまま期待値として埋め込んでいる。
/// 期待値は手書きではなく、置き換え前のコードを実行して得た記録である。
/// 保存形式を意図して変えるときだけ、この期待値を更新する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/FieldRecordingReflector.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include "Core/Platform/DeveloperModeState.hpp"
#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief 保存対象のすべての項目を既定値と違う値にした描画設定を作る。
/// @note 既定値と同じ値の項目があると、書き出しの取り違えを検出できない。値はすべて有効範囲に収める。
renderer::RenderSettings MakeAllNonDefaultRenderSettings()
{
    renderer::RenderSettings value;
    value.plan.pipeline = renderer::RenderingPipeline::DeferredPlus;
    value.modeRequest = {renderer::RenderMode::HYBRID, renderer::PathTracingProfile::GAME, true, true, true};
    value.hybridQuality.reflectionSamples = 8;
    value.hybridQuality.historyLimit = 48;
    value.hybridQuality.spatialRadius = 2;
    value.hybridQuality.glassBoundaryLimit = 12;
    value.hybridQuality.reflectionResolutionDivisor = 2;
    value.hybridQuality.glassStochastic = true;
    value.hybridQuality.maxTraceDistance = 75.5f;
    value.hybridQuality.maxHistoryMiB = 640;
    value.hybridQuality.maxProbeCapturesPerFrame = 3;
    value.hybridQuality.frameBudgetMs = 8.5f;
    value.hybridQuality.asUpdateBudgetMs = 0.5f;
    value.hybridQuality.traceBudgetMs = 2.5f;
    value.hybridQuality.reconstructionBudgetMs = 1.5f;
    value.hybridQuality.probeUpdateBudgetMs = 0.75f;
    value.shadow.enabled = false;
    value.shadow.mapResolution = 4096;
    value.shadow.cascadeCount = 3;
    value.shadow.cascadeSplitLambda = 0.625f;
    value.shadow.cascadeBlend = 0.25f;
    value.shadow.autoFitDistance = 256.0f;
    value.shadow.pcfRadius = 3;
    value.shadow.debugVisualizeCascades = true;
    value.shadow.pcssEnabled = true;
    value.shadow.pcssLightRadius = 4.5f;
    value.shadow.punctualMapResolution = 1024;
    value.shadow.punctualPcfRadius = 2;
    value.shadow.maxShadowedPointLights = 1;
    value.shadow.punctualShadowDistance = 128.0f;
    value.geometry.drawMode = renderer::GeometryDrawMode::GPU_INDIRECT;
    value.geometry.gpuInstancing = false;
    value.geometry.asyncCompute = true;
    value.clustered.enabled = false;
    value.clustered.maxDistance = 512.0f;
    value.clustered.debugHeatmap = true;
    value.clustered.forceAllLights = true;
    value.clustered.manyLights = true;
    value.clustered.manyLightSamples = 16;
    value.particles.budget = 1500;
    value.particles.budgetEnabled = false;
    value.froxelFog.gridX = 32;
    value.froxelFog.gridY = 24;
    value.froxelFog.gridZ = 16;
    value.graph.schedulePolicy = renderer::RenderGraphSchedulePolicy::MinimizeLifetimes;
    value.graph.passOverrides = {{"DeferredLighting", false, false, {"SceneDepth", "GBuffer0"}}, {"Bloom", true, false, {}}};
    return value;
}

/// @brief [render] 節へ保存するすべての項目を既定値と違う値にしたプロジェクト設定を作る。
/// @note RenderSettings の保存対象外の項目 (viewMode 以外の診断表示など) も違う値にし、書き出されないことを記録に残す。
ProjectSettings MakeAllNonDefaultProjectSettings()
{
    ProjectSettings settings;
    renderer::RenderSettings& render = settings.render;
    render = MakeAllNonDefaultRenderSettings();
    render.plan.viewMode = renderer::ViewMode::WireframeLit;
    render.selection.showOutline = false;
    render.graph.passViewerEnabled = true;
    render.selection.outlineWidth = 0.125f;
    render.selection.outlineColor[0] = 0.25f;
    render.selection.outlineColor[1] = 0.5f;
    render.selection.outlineColor[2] = 0.75f;
    render.selection.outlineColor[3] = 0.875f;
    settings.debugView.showColliders = true;
    settings.debugView.showUIRects = true;
    settings.debugView.showDecalBounds = true;
    return settings;
}

const std::vector<std::string> ASSET_DEFAULT_FILE = {
    "schemaVersion: int = 1",
    "render {",
    "  pipeline: string = \"Forward\"",
    "  mode: string = \"Raster\"",
    "  pathProfile: string = \"Reference\"",
    "  rayShadow: bool = false",
    "  rayReflection: bool = false",
    "  rayDiffuseGi: bool = false",
    "  geometryMode: string = \"cpu\"",
    "  gpuInstancing: bool = true",
    "  asyncCompute: bool = false",
    "}",
    "hybrid {",
    "  reflectionSamples: uint32 = 4",
    "  reflectionResolutionDivisor: uint32 = 1",
    "  glassStochastic: bool = false",
    "  historyLimit: uint32 = 32",
    "  spatialRadius: uint32 = 1",
    "  glassBoundaryLimit: uint32 = 16",
    "  maxTraceDistance: float = 0",
    "  maxHistoryMiB: uint32 = 512",
    "  maxProbeCapturesPerFrame: uint32 = 1",
    "  frameBudgetMs: float = 16.6667",
    "  asUpdateBudgetMs: float = 1",
    "  traceBudgetMs: float = 3",
    "  reconstructionBudgetMs: float = 1",
    "  probeUpdateBudgetMs: float = 1",
    "}",
    "shadow {",
    "  enabled: bool = true",
    "  mapResolution: uint32 = 2048",
    "  cascadeCount: int[1..4] = 4",
    "  cascadeSplitLambda: float[0..1] = 0.75",
    "  cascadeBlend: float[0..1] = 0.1",
    "  autoFitDistance: float = 120",
    "  pcfRadius: int[0..8] = 2",
    "  pcssEnabled: bool = false",
    "  pcssLightRadius: float = 3",
    "  punctualMapResolution: uint32 = 2048",
    "  punctualPcfRadius: int[0..8] = 1",
    "  maxShadowedPointLights: int = 2",
    "  punctualShadowDistance: float = 60",
    "}",
    "clustered {",
    "  enabled: bool = true",
    "  maxDistance: float = 200",
    "  manyLights: bool = false",
    "  manyLightSamples: int[1..32] = 8",
    "}",
    "particles {",
    "  enabled: bool = true",
    "  budget: int = 20000",
    "}",
    "froxel {",
    "  gridX: uint32 = 160",
    "  gridY: uint32 = 90",
    "  gridZ: uint32 = 64",
    "}",
    "graph {",
    "  schedulePolicy: string = \"RegistrationOrder\"",
    "  passOverrides: list[0] {",
    "  }",
    "}",
};

const std::vector<std::string> ASSET_DISTINCT_FILE = {
    "schemaVersion: int = 1",
    "render {",
    "  pipeline: string = \"Deferred+\"",
    "  mode: string = \"Hybrid\"",
    "  pathProfile: string = \"Game\"",
    "  rayShadow: bool = true",
    "  rayReflection: bool = true",
    "  rayDiffuseGi: bool = true",
    "  geometryMode: string = \"indirect\"",
    "  gpuInstancing: bool = false",
    "  asyncCompute: bool = true",
    "}",
    "hybrid {",
    "  reflectionSamples: uint32 = 8",
    "  reflectionResolutionDivisor: uint32 = 2",
    "  glassStochastic: bool = true",
    "  historyLimit: uint32 = 48",
    "  spatialRadius: uint32 = 2",
    "  glassBoundaryLimit: uint32 = 12",
    "  maxTraceDistance: float = 75.5",
    "  maxHistoryMiB: uint32 = 640",
    "  maxProbeCapturesPerFrame: uint32 = 3",
    "  frameBudgetMs: float = 8.5",
    "  asUpdateBudgetMs: float = 0.5",
    "  traceBudgetMs: float = 2.5",
    "  reconstructionBudgetMs: float = 1.5",
    "  probeUpdateBudgetMs: float = 0.75",
    "}",
    "shadow {",
    "  enabled: bool = false",
    "  mapResolution: uint32 = 4096",
    "  cascadeCount: int[1..4] = 3",
    "  cascadeSplitLambda: float[0..1] = 0.625",
    "  cascadeBlend: float[0..1] = 0.25",
    "  autoFitDistance: float = 256",
    "  pcfRadius: int[0..8] = 3",
    "  pcssEnabled: bool = true",
    "  pcssLightRadius: float = 4.5",
    "  punctualMapResolution: uint32 = 1024",
    "  punctualPcfRadius: int[0..8] = 2",
    "  maxShadowedPointLights: int = 1",
    "  punctualShadowDistance: float = 128",
    "}",
    "clustered {",
    "  enabled: bool = false",
    "  maxDistance: float = 512",
    "  manyLights: bool = true",
    "  manyLightSamples: int[1..32] = 16",
    "}",
    "particles {",
    "  enabled: bool = false",
    "  budget: int = 1500",
    "}",
    "froxel {",
    "  gridX: uint32 = 32",
    "  gridY: uint32 = 24",
    "  gridZ: uint32 = 16",
    "}",
    "graph {",
    "  schedulePolicy: string = \"MinimizeLifetimes\"",
    "  passOverrides: list[2] {",
    "    #0 {",
    "      name: string = \"DeferredLighting\"",
    "      enabled: bool = false",
    "      allowCulling: bool = false",
    "      extraReads: strings = [\"SceneDepth\", \"GBuffer0\"]",
    "    }",
    "    #1 {",
    "      name: string = \"Bloom\"",
    "      enabled: bool = true",
    "      allowCulling: bool = false",
    "      extraReads: strings = []",
    "    }",
    "  }",
    "}",
};

const std::vector<std::string> ASSET_DEFAULT_INSPECTOR = {
    "render {",
    "  pipeline: enum{Forward|Deferred|Forward+|Deferred+} = 0",
    "  mode: enum{Raster|Hybrid|PathTracing} = 0",
    "  pathProfile: enum{Reference|Game} = 0",
    "  rayShadow: bool = false",
    "  rayReflection: bool = false",
    "  rayDiffuseGi: bool = false",
    "  geometryMode: enum{cpu|indirect|mesh|instances} = 0",
    "  gpuInstancing: bool = true",
    "  asyncCompute: bool = false",
    "}",
    "hybrid {",
    "  hybridPreset: enum{Custom|Low|Balanced|High|Performance} = 0",
    "  reflectionSamples: int[1..64] = 4",
    "  reflectionResolutionDivisor: int[1..2] = 1",
    "  glassStochastic: bool = false",
    "  historyLimit: int[1..64] = 32",
    "  spatialRadius: int[0..2] = 1",
    "  glassBoundaryLimit: int[1..16] = 16",
    "  maxTraceDistance: float = 0",
    "  maxHistoryMiB: int[1..16384] = 512",
    "  maxProbeCapturesPerFrame: int[0..16] = 1",
    "  frameBudgetMs: float = 16.6667",
    "  asUpdateBudgetMs: float = 1",
    "  traceBudgetMs: float = 3",
    "  reconstructionBudgetMs: float = 1",
    "  probeUpdateBudgetMs: float = 1",
    "}",
    "shadow {",
    "  enabled: bool = true",
    "  mapResolution: int[1..2147483647] = 2048",
    "  cascadeCount: int[1..4] = 4",
    "  cascadeSplitLambda: float[0..1] = 0.75",
    "  cascadeBlend: float[0..1] = 0.1",
    "  autoFitDistance: float = 120",
    "  pcfRadius: int[0..8] = 2",
    "  pcssEnabled: bool = false",
    "  pcssLightRadius: float = 3",
    "  punctualMapResolution: int[1..2147483647] = 2048",
    "  punctualPcfRadius: int[0..8] = 1",
    "  maxShadowedPointLights: int = 2",
    "  punctualShadowDistance: float = 60",
    "}",
    "clustered {",
    "  enabled: bool = true",
    "  maxDistance: float = 200",
    "  manyLights: bool = false",
    "  manyLightSamples: int[1..32] = 8",
    "}",
    "particles {",
    "  enabled: bool = true",
    "  budget: int = 20000",
    "}",
    "froxel {",
    "  gridX: int[1..2147483647] = 160",
    "  gridY: int[1..2147483647] = 90",
    "  gridZ: int[1..2147483647] = 64",
    "}",
    "graph {",
    "  schedulePolicy: enum{RegistrationOrder|MinimizeLifetimes} = 0",
    "  passOverrides: list[0] {",
    "  }",
    "}",
};

const std::vector<std::string> ASSET_DISTINCT_INSPECTOR = {
    "render {",
    "  pipeline: enum{Forward|Deferred|Forward+|Deferred+} = 3",
    "  mode: enum{Raster|Hybrid|PathTracing} = 1",
    "  pathProfile: enum{Reference|Game} = 1",
    "  rayShadow: bool = true",
    "  rayReflection: bool = true",
    "  rayDiffuseGi: bool = true",
    "  geometryMode: enum{cpu|indirect|mesh|instances} = 1",
    "  gpuInstancing: bool = false",
    "  asyncCompute: bool = true",
    "}",
    "hybrid {",
    "  hybridPreset: enum{Custom|Low|Balanced|High|Performance} = 0",
    "  reflectionSamples: int[1..64] = 8",
    "  reflectionResolutionDivisor: int[1..2] = 2",
    "  glassStochastic: bool = true",
    "  historyLimit: int[1..64] = 48",
    "  spatialRadius: int[0..2] = 2",
    "  glassBoundaryLimit: int[1..16] = 12",
    "  maxTraceDistance: float = 75.5",
    "  maxHistoryMiB: int[1..16384] = 640",
    "  maxProbeCapturesPerFrame: int[0..16] = 3",
    "  frameBudgetMs: float = 8.5",
    "  asUpdateBudgetMs: float = 0.5",
    "  traceBudgetMs: float = 2.5",
    "  reconstructionBudgetMs: float = 1.5",
    "  probeUpdateBudgetMs: float = 0.75",
    "}",
    "shadow {",
    "  enabled: bool = false",
    "  mapResolution: int[1..2147483647] = 4096",
    "  cascadeCount: int[1..4] = 3",
    "  cascadeSplitLambda: float[0..1] = 0.625",
    "  cascadeBlend: float[0..1] = 0.25",
    "  autoFitDistance: float = 256",
    "  pcfRadius: int[0..8] = 3",
    "  pcssEnabled: bool = true",
    "  pcssLightRadius: float = 4.5",
    "  punctualMapResolution: int[1..2147483647] = 1024",
    "  punctualPcfRadius: int[0..8] = 2",
    "  maxShadowedPointLights: int = 1",
    "  punctualShadowDistance: float = 128",
    "}",
    "clustered {",
    "  enabled: bool = false",
    "  maxDistance: float = 512",
    "  manyLights: bool = true",
    "  manyLightSamples: int[1..32] = 16",
    "}",
    "particles {",
    "  enabled: bool = false",
    "  budget: int = 1500",
    "}",
    "froxel {",
    "  gridX: int[1..2147483647] = 32",
    "  gridY: int[1..2147483647] = 24",
    "  gridZ: int[1..2147483647] = 16",
    "}",
    "graph {",
    "  schedulePolicy: enum{RegistrationOrder|MinimizeLifetimes} = 1",
    "  passOverrides: list[2] {",
    "    #0 {",
    "      name: string = \"DeferredLighting\"",
    "      enabled: bool = false",
    "      allowCulling: bool = false",
    "      extraReads: strings = [\"SceneDepth\", \"GBuffer0\"]",
    "    }",
    "    #1 {",
    "      name: string = \"Bloom\"",
    "      enabled: bool = true",
    "      allowCulling: bool = false",
    "      extraReads: strings = []",
    "    }",
    "  }",
    "}",
};

const std::vector<std::string> ASSET_DEFAULT_FILE_NO_DEVELOPER_MODE = {
    "schemaVersion: int = 1",
    "render {",
    "  pipeline: string = \"Forward\"",
    "  mode: string = \"Raster\" (disabled)",
    "  pathProfile: string = \"Reference\" (disabled)",
    "  rayShadow: bool = false (disabled)",
    "  rayReflection: bool = false (disabled)",
    "  rayDiffuseGi: bool = false (disabled)",
    "  geometryMode: string = \"cpu\"",
    "  gpuInstancing: bool = true",
    "  asyncCompute: bool = false",
    "}",
    "hybrid {",
    "  reflectionSamples: uint32 = 4 (disabled)",
    "  reflectionResolutionDivisor: uint32 = 1 (disabled)",
    "  glassStochastic: bool = false (disabled)",
    "  historyLimit: uint32 = 32 (disabled)",
    "  spatialRadius: uint32 = 1 (disabled)",
    "  glassBoundaryLimit: uint32 = 16 (disabled)",
    "  maxTraceDistance: float = 0 (disabled)",
    "  maxHistoryMiB: uint32 = 512 (disabled)",
    "  maxProbeCapturesPerFrame: uint32 = 1 (disabled)",
    "  frameBudgetMs: float = 16.6667 (disabled)",
    "  asUpdateBudgetMs: float = 1 (disabled)",
    "  traceBudgetMs: float = 3 (disabled)",
    "  reconstructionBudgetMs: float = 1 (disabled)",
    "  probeUpdateBudgetMs: float = 1 (disabled)",
    "}",
    "shadow {",
    "  enabled: bool = true",
    "  mapResolution: uint32 = 2048",
    "  cascadeCount: int[1..4] = 4",
    "  cascadeSplitLambda: float[0..1] = 0.75",
    "  cascadeBlend: float[0..1] = 0.1",
    "  autoFitDistance: float = 120",
    "  pcfRadius: int[0..8] = 2",
    "  pcssEnabled: bool = false",
    "  pcssLightRadius: float = 3",
    "  punctualMapResolution: uint32 = 2048",
    "  punctualPcfRadius: int[0..8] = 1",
    "  maxShadowedPointLights: int = 2",
    "  punctualShadowDistance: float = 60",
    "}",
    "clustered {",
    "  enabled: bool = true",
    "  maxDistance: float = 200",
    "  manyLights: bool = false",
    "  manyLightSamples: int[1..32] = 8",
    "}",
    "particles {",
    "  enabled: bool = true",
    "  budget: int = 20000",
    "}",
    "froxel {",
    "  gridX: uint32 = 160",
    "  gridY: uint32 = 90",
    "  gridZ: uint32 = 64",
    "}",
    "graph {",
    "  schedulePolicy: string = \"RegistrationOrder\"",
    "  passOverrides: list[0] {",
    "  }",
    "}",
};

const std::vector<std::string> PROJECT_RENDER_DEFAULT_SORTED = {
    "  clusteredDebugHeatmap: bool = false",
    "  clusteredEnabled: bool = true",
    "  clusteredForceAllLights: bool = false",
    "  clusteredMaxDistance: float = 200",
    "  geometryMode: string = \"cpu\"",
    "  manyLightSamples: int = 8",
    "  manyLightsEnabled: bool = false",
    "  mode: string = \"Raster\"",
    "  outlineColor: vec4 = (1, 0.82, 0.22, 1)",
    "  outlineWidth: float = 0.045",
    "  particleBudget: int = 20000",
    "  particleBudgetEnabled: bool = true",
    "  passOverride: list[0] {",
    "  passViewerEnabled: bool = false",
    "  pathProfile: string = \"Reference\"",
    "  pcssEnabled: bool = false",
    "  pcssLightRadius: float = 3",
    "  pipeline: string = \"Forward\"",
    "  pipelineAsset: string = \"\"",
    "  rayDiffuseGi: bool = false",
    "  rayReflection: bool = false",
    "  rayShadow: bool = false",
    "  schedulePolicy: string = \"RegistrationOrder\"",
    "  shadow: bool = true",
    "  shadowAutoFitDistance: float = 120",
    "  shadowCascadeBlend: float = 0.1",
    "  shadowCascadeCount: int = 4",
    "  shadowCascadeSplitLambda: float = 0.75",
    "  shadowPcfRadius: int = 2",
    "  shadowResolution: int = 2048",
    "  showColliders: bool = false",
    "  showDecalBounds: bool = false",
    "  showSelectionOutline: bool = true",
    "  showUIRects: bool = false",
    "  viewMode: int = 0",
    "  }",
    "render {",
    "}",
};

const std::vector<std::string> PROJECT_RENDER_DISTINCT_SORTED = {
    "      allowCulling: bool = false",
    "      allowCulling: bool = false",
    "      enabled: bool = false",
    "      enabled: bool = true",
    "      extraReads: strings = [\"SceneDepth\", \"GBuffer0\"]",
    "      extraReads: strings = []",
    "      name: string = \"Bloom\"",
    "      name: string = \"DeferredLighting\"",
    "    #0 {",
    "    #1 {",
    "    }",
    "    }",
    "  clusteredDebugHeatmap: bool = true",
    "  clusteredEnabled: bool = false",
    "  clusteredForceAllLights: bool = true",
    "  clusteredMaxDistance: float = 512",
    "  geometryMode: string = \"indirect\"",
    "  manyLightSamples: int = 16",
    "  manyLightsEnabled: bool = true",
    "  mode: string = \"Hybrid\"",
    "  outlineColor: vec4 = (0.25, 0.5, 0.75, 0.875)",
    "  outlineWidth: float = 0.125",
    "  particleBudget: int = 1500",
    "  particleBudgetEnabled: bool = false",
    "  passOverride: list[2] {",
    "  passViewerEnabled: bool = true",
    "  pathProfile: string = \"Game\"",
    "  pcssEnabled: bool = true",
    "  pcssLightRadius: float = 4.5",
    "  pipeline: string = \"Deferred+\"",
    "  pipelineAsset: string = \"\"",
    "  rayDiffuseGi: bool = true",
    "  rayReflection: bool = true",
    "  rayShadow: bool = true",
    "  schedulePolicy: string = \"MinimizeLifetimes\"",
    "  shadow: bool = false",
    "  shadowAutoFitDistance: float = 256",
    "  shadowCascadeBlend: float = 0.25",
    "  shadowCascadeCount: int = 3",
    "  shadowCascadeSplitLambda: float = 0.625",
    "  shadowPcfRadius: int = 3",
    "  shadowResolution: int = 4096",
    "  showColliders: bool = true",
    "  showDecalBounds: bool = true",
    "  showSelectionOutline: bool = false",
    "  showUIRects: bool = true",
    "  viewMode: int = 2",
    "  }",
    "render {",
    "}",
};

/// @brief 資産の Reflect 呼び出し列を記録して行ごとに返す。
std::vector<std::string> RecordAsset(asset::RenderPipelineAsset& pipeline, bool fileSerializer)
{
    testkit::FieldRecordingReflector recorder(fileSerializer);
    pipeline.Reflect(recorder);
    return recorder.Lines();
}

/// @brief ProjectSettings 全体の記録から "render { ... }" の 1 ブロックを取り出し、字下げを外して返す。
std::vector<std::string> ExtractRenderBlock(const std::vector<std::string>& all)
{
    std::vector<std::string> block;
    size_t start = all.size();
    std::string baseIndent;
    for (size_t i = 0; i < all.size(); ++i) {
        const size_t indentLength = all[i].find_first_not_of(' ');
        if (indentLength != std::string::npos && all[i].compare(indentLength, std::string::npos, "render {") == 0) {
            start = i;
            baseIndent = all[i].substr(0, indentLength);
            break;
        }
    }
    for (size_t i = start; i < all.size(); ++i) {
        block.push_back(all[i].substr(std::min(baseIndent.size(), all[i].size())));
        if (all[i] == baseIndent + "}") {
            break;
        }
    }
    return block;
}

/// @brief 呼び出し順に依存しない比較のため、行を並べ替えて返す。
std::vector<std::string> Sorted(std::vector<std::string> lines)
{
    std::sort(lines.begin(), lines.end());
    return lines;
}

class RenderSettingsFormatGoldenTest : public testkit::EngineFixture {};

} // namespace

/// @brief 既定値の資産をファイル保存経路で記録すると、置き換え前と同じキー・順序・型・値になる。
TEST_F(RenderSettingsFormatGoldenTest, AssetDefaultsMatchFileGolden)
{
    core::developer_mode_detail::DeveloperModeState state;
    state.forcedByLaunch = true;
    core::developer_mode_detail::ScopedDeveloperModeState scope(state);
    asset::RenderPipelineAsset pipeline;
    EXPECT_EQ(RecordAsset(pipeline, true), ASSET_DEFAULT_FILE);
}

/// @brief すべての項目を既定値と違う値にした資産でも、キー・順序・型・値が置き換え前と同じになる。
TEST_F(RenderSettingsFormatGoldenTest, AssetNonDefaultMatchesFileGolden)
{
    core::developer_mode_detail::DeveloperModeState state;
    state.forcedByLaunch = true;
    core::developer_mode_detail::ScopedDeveloperModeState scope(state);
    asset::RenderPipelineAsset pipeline;
    ASSERT_TRUE(pipeline.Capture(MakeAllNonDefaultRenderSettings()));
    EXPECT_EQ(RecordAsset(pipeline, true), ASSET_DISTINCT_FILE);
}

/// @brief Inspector 経路 (列挙はコンボ、整数は範囲つき) の呼び出し列も置き換え前と同じになる。
TEST_F(RenderSettingsFormatGoldenTest, AssetMatchesInspectorGolden)
{
    core::developer_mode_detail::DeveloperModeState state;
    state.forcedByLaunch = true;
    core::developer_mode_detail::ScopedDeveloperModeState scope(state);
    asset::RenderPipelineAsset defaults;
    EXPECT_EQ(RecordAsset(defaults, false), ASSET_DEFAULT_INSPECTOR);
    asset::RenderPipelineAsset distinct;
    ASSERT_TRUE(distinct.Capture(MakeAllNonDefaultRenderSettings()));
    EXPECT_EQ(RecordAsset(distinct, false), ASSET_DISTINCT_INSPECTOR);
}

/// @brief 開発者モードが無効のとき、モード要求 5 項目とハイブリッド品質 14 項目だけが無効表示になる。
TEST_F(RenderSettingsFormatGoldenTest, DeveloperModeOffMarksOnlyGatedFields)
{
    core::developer_mode_detail::DeveloperModeState state;
    core::developer_mode_detail::ScopedDeveloperModeState scope(state);
    asset::RenderPipelineAsset pipeline;
    EXPECT_EQ(RecordAsset(pipeline, true), ASSET_DEFAULT_FILE_NO_DEVELOPER_MODE);
}

/// @brief ProjectSettings の [render] 節は、置き換え前と同じキー・型・値の集合を記録する。
/// @note 項目リストの並びが資産側と同じになったため、呼び出し順は変わる。保存される TOML のキーは並び替えられるので、順序は比較しない。
TEST_F(RenderSettingsFormatGoldenTest, ProjectRenderSectionMatchesGolden)
{
    ProjectSettings defaults;
    testkit::FieldRecordingReflector defaultRecorder(true);
    defaults.Reflect(defaultRecorder);
    EXPECT_EQ(Sorted(ExtractRenderBlock(defaultRecorder.Lines())), PROJECT_RENDER_DEFAULT_SORTED);

    ProjectSettings distinct = MakeAllNonDefaultProjectSettings();
    testkit::FieldRecordingReflector distinctRecorder(true);
    distinct.Reflect(distinctRecorder);
    EXPECT_EQ(Sorted(ExtractRenderBlock(distinctRecorder.Lines())), PROJECT_RENDER_DISTINCT_SORTED);
}

/// @brief ProjectSettings を TOML へ書いて読み戻すと、[render] 節の記録が元と一致する。
TEST_F(RenderSettingsFormatGoldenTest, ProjectRenderSectionSurvivesTomlRoundTrip)
{
    ProjectSettings original = MakeAllNonDefaultProjectSettings();
    const std::string text = original.ToToml();
    ProjectSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(text));
    testkit::FieldRecordingReflector expected(true);
    original.Reflect(expected);
    testkit::FieldRecordingReflector actual(true);
    loaded.Reflect(actual);
    EXPECT_EQ(ExtractRenderBlock(actual.Lines()), ExtractRenderBlock(expected.Lines()));
}

/// @brief 資産へ取り込んだ設定を書いて同じ型で読み戻すと、記録が元と一致する。
TEST_F(RenderSettingsFormatGoldenTest, AssetCaptureCopiesEveryOwnedField)
{
    core::developer_mode_detail::DeveloperModeState state;
    state.forcedByLaunch = true;
    core::developer_mode_detail::ScopedDeveloperModeState scope(state);
    asset::RenderPipelineAsset first;
    ASSERT_TRUE(first.Capture(MakeAllNonDefaultRenderSettings()));
    renderer::RenderSettings copied;
    first.ApplyTo(copied);
    asset::RenderPipelineAsset second;
    ASSERT_TRUE(second.Capture(copied));
    EXPECT_EQ(RecordAsset(second, true), RecordAsset(first, true));
}

} // namespace fbzz::tests
