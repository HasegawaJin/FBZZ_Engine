/// @file    RenderPipelineAsset.cpp
/// @brief   描画設定の所有範囲、型付きの保存形式、代替設定への解決。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <Core/Logger/Logger.hpp>
#include "HybridQualityToml.hpp"
#include "RenderPipelineAssetCodec.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace fbzz::asset {
namespace {

void CopyOwned(const renderer::RenderSettings& source, renderer::RenderSettings& target)
{
    target.pipeline = source.pipeline;
    target.modeRequest = source.modeRequest;
    target.hybridQuality = source.hybridQuality;
    target.shadowEnabled = source.shadowEnabled;
    const bool cascadeDebug = target.shadow.debugVisualizeCascades;
    target.shadow = source.shadow;
    target.shadow.debugVisualizeCascades = cascadeDebug;
    target.geometryDrawMode = source.geometryDrawMode;
    target.gpuInstancing = source.gpuInstancing;
    target.asyncCompute = source.asyncCompute;
    target.clustered.enabled = source.clustered.enabled;
    target.clustered.maxDistance = source.clustered.maxDistance;
    target.clustered.manyLights = source.clustered.manyLights;
    target.clustered.manyLightSamples = source.clustered.manyLightSamples;
    target.particleBudget = source.particleBudget;
    target.particleBudgetEnabled = source.particleBudgetEnabled;
    target.froxelFog.gridX = source.froxelFog.gridX;
    target.froxelFog.gridY = source.froxelFog.gridY;
    target.froxelFog.gridZ = source.froxelFog.gridZ;
    target.schedulePolicy = source.schedulePolicy;
    target.passOverrides = source.passOverrides;
}

/// @brief 保存名の並び。添字が列挙値の整数表現で、既存の .fzdata の綴りと同じ。
constexpr const char* PIPELINE_NAMES[] = {"Forward", "Deferred", "Forward+", "Deferred+"};
constexpr const char* MODE_NAMES[] = {"Raster", "Hybrid", "PathTracing"};
constexpr const char* PATH_PROFILE_NAMES[] = {"Reference", "Game"};
constexpr const char* GEOMETRY_NAMES[] = {"cpu", "indirect", "mesh", "instances"};
constexpr const char* SCHEDULE_POLICY_NAMES[] = {"RegistrationOrder", "MinimizeLifetimes"};

} // namespace

namespace {

/// @brief シャドウマップとフロクセルの寸法に使える符号付き整数の上限。
constexpr auto MAX_SIGNED_DIMENSION = static_cast<uint32_t>(std::numeric_limits<int>::max());

/// @brief アセットに保存できる描画モード・パイプライン・スケジュール方針の範囲か調べる。
/// @param[in] value 調べる設定。
/// @return 範囲内なら true。
bool RenderModesValid(const renderer::RenderSettings& value)
{
    // アセットに保存できる描画モードとレンダーグラフの設定を確認する。
    if (static_cast<unsigned>(value.geometryDrawMode) > static_cast<unsigned>(renderer::GeometryDrawMode::GPU_INSTANCE_INDIRECT)) {
        return false;
    }
    if (!renderer::IsHybridQualityValid(value.hybridQuality)) {
        return false;
    }
    return static_cast<unsigned>(value.pipeline) <= static_cast<unsigned>(renderer::RenderingPipeline::DeferredPlus)
        && static_cast<unsigned>(value.modeRequest.mode) <= static_cast<unsigned>(renderer::RenderMode::PATH_TRACING)
        && static_cast<unsigned>(value.modeRequest.pathProfile) <= static_cast<unsigned>(renderer::PathTracingProfile::GAME)
        && static_cast<unsigned>(value.schedulePolicy) <= static_cast<unsigned>(renderer::RenderGraphSchedulePolicy::MinimizeLifetimes);
}

/// @brief シャドウの解像度・カスケード・距離・半径が有効な範囲か調べる。
/// @param[in] shadow 調べるシャドウ設定。
/// @return 有効なら true。
bool ShadowSettingsValid(const renderer::ShadowSettings& shadow)
{
    // シャドウマップとフロクセルの寸法は、符号付き整数で表現できる正の範囲に収める。
    if (!shadow.mapResolution || shadow.mapResolution > MAX_SIGNED_DIMENSION
        || !shadow.punctualMapResolution || shadow.punctualMapResolution > MAX_SIGNED_DIMENSION) {
        return false;
    }
    if (shadow.cascadeCount < 1 || shadow.cascadeCount > renderer::kMaxShadowCascades
        || shadow.pcfRadius < 0 || shadow.punctualPcfRadius < 0 || shadow.maxShadowedPointLights < 0) {
        return false;
    }

    // カスケードの分割比とブレンド率を検証してから、シャドウの距離・半径を調べる。
    if (!std::isfinite(shadow.cascadeSplitLambda) || shadow.cascadeSplitLambda < 0 || shadow.cascadeSplitLambda > 1
        || !std::isfinite(shadow.cascadeBlend) || shadow.cascadeBlend < 0 || shadow.cascadeBlend > 1) {
        return false;
    }
    return std::isfinite(shadow.autoFitDistance) && shadow.autoFitDistance >= 0
        && std::isfinite(shadow.pcssLightRadius) && shadow.pcssLightRadius >= 0
        && std::isfinite(shadow.punctualShadowDistance) && shadow.punctualShadowDistance >= 0;
}

/// @brief クラスター照明・霧グリッド・パスの上書きが有効な範囲か調べる。
/// @param[in] value 調べる設定。
/// @return 有効なら true。
bool ClusteredFroxelAndPassesValid(const renderer::RenderSettings& value)
{
    // クラスター照明と霧グリッドの処理範囲を確認する。
    if (!std::isfinite(value.clustered.maxDistance) || value.clustered.maxDistance <= 0
        || value.clustered.manyLightSamples < 1 || value.clustered.manyLightSamples > 32) {
        return false;
    }
    for (uint32_t dimension : {value.froxelFog.gridX, value.froxelFog.gridY, value.froxelFog.gridZ}) {
        if (!dimension || dimension > MAX_SIGNED_DIMENSION) {
            return false;
        }
    }

    // レンダーグラフの上書きで参照するパスとリソースに名前が必要。
    for (const auto& entry : value.passOverrides) {
        if (entry.name.empty()) {
            return false;
        }
        for (const auto& read : entry.extraReads) if (read.empty()) return false;
    }
    return true;
}

} // namespace

bool IsRenderSettingsValid(const renderer::RenderSettings& value)
{
    return RenderModesValid(value) && ShadowSettingsValid(value.shadow) && ClusteredFroxelAndPassesValid(value);
}

bool RenderPipelineAsset::Capture(const renderer::RenderSettings& source)
{
    if (!IsRenderSettingsValid(source)) {
        return false;
    }
    renderer::RenderSettings captured;
    CopyOwned(source, captured);
    m_settings = std::move(captured);
    m_preservedToml.clear();
    m_preservedPassIndices.clear();
    return true;
}

void RenderPipelineAsset::ApplyTo(renderer::RenderSettings& target) const
{
    CopyOwned(m_settings, target);
}

namespace {

/// @brief render / hybrid セクション (パイプライン・モード・ジオメトリ・ハイブリッド品質) を登録する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
void ReflectRenderAndHybrid(scene::IReflector& reflector, renderer::RenderSettings& settings)
{
    {
        util::ObjectScope scope(reflector, "render");
        util::LabeledEnumField(reflector, "pipeline", settings.pipeline, PIPELINE_NAMES);
        // UI の編集可否だけを制限し、TOML は保存済み RT 要求をそのまま保持する。
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        util::LabeledEnumField(reflector, "mode", settings.modeRequest.mode, MODE_NAMES);
        util::LabeledEnumField(reflector, "pathProfile", settings.modeRequest.pathProfile, PATH_PROFILE_NAMES);
        reflector.Field("rayShadow", settings.modeRequest.rayShadow);
        reflector.Field("rayReflection", settings.modeRequest.rayReflection);
        reflector.Field("rayDiffuseGi", settings.modeRequest.rayDiffuseGi);
        reflector.SetFieldEnabled(true);
        util::LabeledEnumField(reflector, "geometryMode", settings.geometryDrawMode, GEOMETRY_NAMES);
        reflector.Field("gpuInstancing", settings.gpuInstancing);
        reflector.Field("asyncCompute", settings.asyncCompute);
    }
    {
        util::ObjectScope scope(reflector, "hybrid");
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        ReflectHybridQuality(reflector, settings.hybridQuality);
        reflector.SetFieldEnabled(true);
    }
}

/// @brief shadow セクション (解像度・カスケード・PCF・PCSS・点光源の影) を登録する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
void ReflectShadowSection(scene::IReflector& reflector, renderer::RenderSettings& settings)
{
    util::ObjectScope scope(reflector, "shadow");
    auto& shadow = settings.shadow;
    constexpr int MAX_DIMENSION = std::numeric_limits<int>::max();
    reflector.Field("enabled", settings.shadowEnabled);
    util::BoundedUnsignedField(reflector, "mapResolution", shadow.mapResolution, 1, MAX_DIMENSION);
    reflector.IntRange("cascadeCount", shadow.cascadeCount, 1, renderer::kMaxShadowCascades);
    reflector.FloatRange("cascadeSplitLambda", shadow.cascadeSplitLambda, 0, 1);
    reflector.FloatRange("cascadeBlend", shadow.cascadeBlend, 0, 1);
    reflector.Field("autoFitDistance", shadow.autoFitDistance);
    reflector.IntRange("pcfRadius", shadow.pcfRadius, 0, 8);
    reflector.Field("pcssEnabled", shadow.pcssEnabled);
    reflector.Field("pcssLightRadius", shadow.pcssLightRadius);
    util::BoundedUnsignedField(reflector, "punctualMapResolution", shadow.punctualMapResolution, 1, MAX_DIMENSION);
    reflector.IntRange("punctualPcfRadius", shadow.punctualPcfRadius, 0, 8);
    reflector.Field("maxShadowedPointLights", shadow.maxShadowedPointLights);
    reflector.Field("punctualShadowDistance", shadow.punctualShadowDistance);
}

/// @brief clustered / particles / froxel セクションを登録する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
void ReflectClusteredParticlesFroxel(scene::IReflector& reflector, renderer::RenderSettings& settings)
{
    {
        util::ObjectScope scope(reflector, "clustered");
        reflector.Field("enabled", settings.clustered.enabled);
        reflector.Field("maxDistance", settings.clustered.maxDistance);
        reflector.Field("manyLights", settings.clustered.manyLights);
        reflector.IntRange("manyLightSamples", settings.clustered.manyLightSamples, 1, 32);
    }
    {
        util::ObjectScope scope(reflector, "particles");
        reflector.Field("enabled", settings.particleBudgetEnabled);
        reflector.Field("budget", settings.particleBudget);
    }
    {
        util::ObjectScope scope(reflector, "froxel");
        constexpr int MAX_DIMENSION = std::numeric_limits<int>::max();
        util::BoundedUnsignedField(reflector, "gridX", settings.froxelFog.gridX, 1, MAX_DIMENSION);
        util::BoundedUnsignedField(reflector, "gridY", settings.froxelFog.gridY, 1, MAX_DIMENSION);
        util::BoundedUnsignedField(reflector, "gridZ", settings.froxelFog.gridZ, 1, MAX_DIMENSION);
    }
}

/// @brief graph セクション (スケジュール方針とパスの上書き一覧) を登録する。追加・削除・並べ替えにも対応する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
/// @param[in,out] preservedPassIndices パスの上書きごとに元の項目の添字を保つ配列 (passOverrides と同じ並び)。
void ReflectGraphSection(scene::IReflector& reflector, renderer::RenderSettings& settings,
                         std::vector<size_t>& preservedPassIndices)
{
    util::ObjectScope graphScope(reflector, "graph");
    util::LabeledEnumField(reflector, "schedulePolicy", settings.schedulePolicy, SCHEDULE_POLICY_NAMES);
    // 要素の追加・削除・並べ替えを Inspector から受けるため、ObjectListField ではなく手で展開する。
    const size_t count = reflector.BeginObjectList("passOverrides", settings.passOverrides.size());
    settings.passOverrides.resize(count);
    preservedPassIndices.resize(count, scene::IReflector::NO_REMOVE);
    for (size_t i = 0; i < count; ++i) {
        reflector.BeginObjectElement(i);
        auto& entry = settings.passOverrides[i];
        reflector.Field("name", entry.name);
        reflector.Field("enabled", entry.enabled);
        reflector.Field("allowCulling", entry.allowCulling);
        reflector.ListField("extraReads", entry.extraReads);
        reflector.EndObjectElement();
    }
    const size_t removed = reflector.EndObjectList();
    if (removed < settings.passOverrides.size()) {
        settings.passOverrides.erase(settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(removed));
        preservedPassIndices.erase(preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(removed));
        return;
    }
    size_t from = 0;
    size_t to = 0;
    if (reflector.ObjectListMove(from, to) && from < settings.passOverrides.size()
        && to < settings.passOverrides.size() && from != to) {
        auto moved = std::move(settings.passOverrides[from]);
        const size_t preserved = preservedPassIndices[from];
        settings.passOverrides.erase(settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(from));
        preservedPassIndices.erase(preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(from));
        settings.passOverrides.insert(settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        preservedPassIndices.insert(preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(to), preserved);
    }
}

} // namespace

void RenderPipelineAsset::Reflect(scene::IReflector& reflector)
{
    // 保存形式の版。Inspector には出さない。読み込みの版の検査は RenderPipelineAssetCodec::Load が先に行う。
    if (reflector.IsFileSerializer()) {
        int schemaVersion = SCHEMA_VERSION;
        reflector.Field("schemaVersion", schemaVersion);
    }
    ReflectRenderAndHybrid(reflector, m_settings);
    ReflectShadowSection(reflector, m_settings);
    ReflectClusteredParticlesFroxel(reflector, m_settings);
    ReflectGraphSection(reflector, m_settings, m_preservedPassIndices);
}

bool ResolveRenderPipelineSettings(const renderer::RenderSettings& inlineFallback,
    std::string_view assetReference, renderer::RenderSettings& out)
{
    out = inlineFallback;
    if (assetReference.empty()) {
        return false;
    }
    const std::string reference(assetReference);
    // 不正な再読込では最後に正常だった値をキャッシュから使う。割り当て先のファイルが削除された場合はインラインの代替設定を選ぶ。
    const std::string absolute = AssetManager::ResolveAssetPath(reference);
    if (absolute.empty() || !util::file_io::Exists(absolute)) {
        return false;
    }
    const auto* pipeline = TryAsExactDataAsset<RenderPipelineAsset>(DataAssetRegistry::Resolve(reference));
    if (!pipeline || !IsRenderSettingsValid(pipeline->Settings())) {
        return false;
    }
    pipeline->ApplyTo(out);
    return true;
}

bool CreateRenderPipelineAsset(std::string_view path, const renderer::RenderSettings& source)
{
    if (path.empty()) {
        return false;
    }
    RenderPipelineAsset captured;
    if (!captured.Capture(source)) {
        return false;
    }
    const std::string absolute = AssetManager::ResolveAssetPath(std::string(path));
    if (absolute.empty()) {
        return false;
    }
    std::error_code error;
    if (std::filesystem::exists(util::path_util::FromUtf8(absolute), error) || error) {
        return false;
    }
    toml::table table;
    if (!RenderPipelineAssetCodec::Save(captured, table)) {
        return false;
    }
    std::ostringstream text;
    text << table;
    if (!util::file_io::WriteTextAtomic(absolute, text.str())) {
        return false;
    }
    (void)DataAssetRegistry::ReloadFile(absolute);
    return true;
}

} // namespace fbzz::asset

FBZZ_REGISTER_BUILTIN_DATA_ASSET(::fbzz::asset::RenderPipelineAsset);
