/// @file    RenderPipelineAsset.cpp
/// @brief   描画設定の所有範囲、型付きの保存形式、代替設定への解決。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Core/Util/FileSystem.hpp>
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

bool Valid(const renderer::RenderSettings& value)
{
    // アセットに保存できる描画モードとレンダーグラフの設定を確認する。
    if (static_cast<unsigned>(value.geometryDrawMode) > static_cast<unsigned>(renderer::GeometryDrawMode::GPU_INSTANCE_INDIRECT)) {
        return false;
    }
    if (!renderer::IsHybridQualityValid(value.hybridQuality)) {
        return false;
    }
    if (static_cast<unsigned>(value.pipeline) > static_cast<unsigned>(renderer::RenderingPipeline::DeferredPlus)
        || static_cast<unsigned>(value.modeRequest.mode) > static_cast<unsigned>(renderer::RenderMode::PATH_TRACING)
        || static_cast<unsigned>(value.modeRequest.pathProfile) > static_cast<unsigned>(renderer::PathTracingProfile::GAME)
        || static_cast<unsigned>(value.schedulePolicy) > static_cast<unsigned>(renderer::RenderGraphSchedulePolicy::MinimizeLifetimes)) {
        return false;
    }

    // シャドウマップとフロクセルの寸法は、符号付き整数で表現できる正の範囲に収める。
    constexpr auto MAX_SIGNED_DIMENSION = static_cast<uint32_t>(std::numeric_limits<int>::max());
    const auto& shadow = value.shadow;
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
    if (!std::isfinite(shadow.autoFitDistance) || shadow.autoFitDistance < 0
        || !std::isfinite(shadow.pcssLightRadius) || shadow.pcssLightRadius < 0
        || !std::isfinite(shadow.punctualShadowDistance) || shadow.punctualShadowDistance < 0) {
        return false;
    }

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

/// @brief 保存名の並び。添字が列挙値の整数表現で、既存の .fzdata の綴りと同じ。
constexpr const char* PIPELINE_NAMES[] = {"Forward", "Deferred", "Forward+", "Deferred+"};
constexpr const char* MODE_NAMES[] = {"Raster", "Hybrid", "PathTracing"};
constexpr const char* PATH_PROFILE_NAMES[] = {"Reference", "Game"};
constexpr const char* GEOMETRY_NAMES[] = {"cpu", "indirect", "mesh", "instances"};
constexpr const char* SCHEDULE_POLICY_NAMES[] = {"RegistrationOrder", "MinimizeLifetimes"};

/// @brief src のキーを dst へ重ねる。両方がテーブルなら再帰し、dst にしかないキー (未知の項目) は残す。
/// @param[in,out] dst 重ねられる側。
/// @param[in]     src 重ねる側。src のキーが優先される。
void MergeInto(toml::table& dst, const toml::table& src)
{
    for (auto&& [key, node] : src) {
        if (const auto* srcTable = node.as_table()) {
            if (auto* dstTable = dst[key.str()].as_table()) {
                MergeInto(*dstTable, *srcTable);
                continue;
            }
        }
        dst.insert_or_assign(key.str(), node);
    }
}

/// @brief 書き出した graph.passOverrides の各要素へ、元の項目の未知のキーを引き継がせる。
/// @param[in,out] written 書き出し済みのテーブル。graph.passOverrides を置き換える。
/// @param[in]     base    保持していた元の文書。
/// @param[in]     originalIndices 要素ごとの元の添字。新規項目は NO_REMOVE。
/// @note 元の項目の name が書き出す name と一致する場合だけ引き継ぐ。名前を変えた項目や別パスの項目へは混ぜない。
void InheritPassOverrideFields(toml::table& written, toml::table& base, const std::vector<size_t>& originalIndices)
{
    auto* graph = written["graph"].as_table();
    auto* fresh = graph ? (*graph)["passOverrides"].as_array() : nullptr;
    if (!fresh) {
        return;
    }
    const auto* oldEntries = base["graph"]["passOverrides"].as_array();
    toml::array merged;
    for (size_t i = 0; i < fresh->size(); ++i) {
        const auto* writtenEntry = (*fresh)[i].as_table();
        if (!writtenEntry) {
            continue;
        }
        toml::table entry = *writtenEntry;
        const size_t original = i < originalIndices.size() ? originalIndices[i] : scene::IReflector::NO_REMOVE;
        if (oldEntries && original < oldEntries->size()) {
            const auto* old = (*oldEntries)[original].as_table();
            if (old && (*old)["name"].value_or(std::string{}) == entry["name"].value_or(std::string{})) {
                toml::table inherited = *old;
                MergeInto(inherited, entry);
                entry = std::move(inherited);
            }
        }
        merged.push_back(std::move(entry));
    }
    graph->insert_or_assign("passOverrides", std::move(merged));
}

} // namespace

bool RenderPipelineAsset::Capture(const renderer::RenderSettings& source)
{
    if (!Valid(source)) {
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

void RenderPipelineAsset::Reflect(scene::IReflector& reflector)
{
    // 保存形式の版。Inspector には出さない。読み込みの版の検査は RenderPipelineAssetCodec::Load が先に行う。
    if (reflector.IsFileSerializer()) {
        int schemaVersion = SCHEMA_VERSION;
        reflector.Field("schemaVersion", schemaVersion);
    }
    {
        util::ObjectScope scope(reflector, "render");
        util::LabeledEnumField(reflector, "pipeline", m_settings.pipeline, PIPELINE_NAMES);
        // UI の編集可否だけを制限し、TOML は保存済み RT 要求をそのまま保持する。
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        util::LabeledEnumField(reflector, "mode", m_settings.modeRequest.mode, MODE_NAMES);
        util::LabeledEnumField(reflector, "pathProfile", m_settings.modeRequest.pathProfile, PATH_PROFILE_NAMES);
        reflector.Field("rayShadow", m_settings.modeRequest.rayShadow);
        reflector.Field("rayReflection", m_settings.modeRequest.rayReflection);
        reflector.Field("rayDiffuseGi", m_settings.modeRequest.rayDiffuseGi);
        reflector.SetFieldEnabled(true);
        util::LabeledEnumField(reflector, "geometryMode", m_settings.geometryDrawMode, GEOMETRY_NAMES);
        reflector.Field("gpuInstancing", m_settings.gpuInstancing);
        reflector.Field("asyncCompute", m_settings.asyncCompute);
    }
    {
        util::ObjectScope scope(reflector, "hybrid");
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        ReflectHybridQuality(reflector, m_settings.hybridQuality);
        reflector.SetFieldEnabled(true);
    }
    {
        util::ObjectScope scope(reflector, "shadow");
        auto& shadow = m_settings.shadow;
        constexpr int MAX_DIMENSION = std::numeric_limits<int>::max();
        reflector.Field("enabled", m_settings.shadowEnabled);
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
    {
        util::ObjectScope scope(reflector, "clustered");
        reflector.Field("enabled", m_settings.clustered.enabled);
        reflector.Field("maxDistance", m_settings.clustered.maxDistance);
        reflector.Field("manyLights", m_settings.clustered.manyLights);
        reflector.IntRange("manyLightSamples", m_settings.clustered.manyLightSamples, 1, 32);
    }
    {
        util::ObjectScope scope(reflector, "particles");
        reflector.Field("enabled", m_settings.particleBudgetEnabled);
        reflector.Field("budget", m_settings.particleBudget);
    }
    {
        util::ObjectScope scope(reflector, "froxel");
        constexpr int MAX_DIMENSION = std::numeric_limits<int>::max();
        util::BoundedUnsignedField(reflector, "gridX", m_settings.froxelFog.gridX, 1, MAX_DIMENSION);
        util::BoundedUnsignedField(reflector, "gridY", m_settings.froxelFog.gridY, 1, MAX_DIMENSION);
        util::BoundedUnsignedField(reflector, "gridZ", m_settings.froxelFog.gridZ, 1, MAX_DIMENSION);
    }
    util::ObjectScope graphScope(reflector, "graph");
    util::LabeledEnumField(reflector, "schedulePolicy", m_settings.schedulePolicy, SCHEDULE_POLICY_NAMES);
    // 要素の追加・削除・並べ替えを Inspector から受けるため、ObjectListField ではなく手で展開する。
    const size_t count = reflector.BeginObjectList("passOverrides", m_settings.passOverrides.size());
    m_settings.passOverrides.resize(count);
    m_preservedPassIndices.resize(count, scene::IReflector::NO_REMOVE);
    for (size_t i = 0; i < count; ++i) {
        reflector.BeginObjectElement(i);
        auto& entry = m_settings.passOverrides[i];
        reflector.Field("name", entry.name);
        reflector.Field("enabled", entry.enabled);
        reflector.Field("allowCulling", entry.allowCulling);
        reflector.ListField("extraReads", entry.extraReads);
        reflector.EndObjectElement();
    }
    const size_t removed = reflector.EndObjectList();
    if (removed < m_settings.passOverrides.size()) {
        m_settings.passOverrides.erase(m_settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(removed));
        m_preservedPassIndices.erase(m_preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(removed));
        return;
    }
    size_t from = 0;
    size_t to = 0;
    if (reflector.ObjectListMove(from, to) && from < m_settings.passOverrides.size()
        && to < m_settings.passOverrides.size() && from != to) {
        auto moved = std::move(m_settings.passOverrides[from]);
        const size_t preserved = m_preservedPassIndices[from];
        m_settings.passOverrides.erase(m_settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(from));
        m_preservedPassIndices.erase(m_preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(from));
        m_settings.passOverrides.insert(m_settings.passOverrides.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        m_preservedPassIndices.insert(m_preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(to), preserved);
    }
}

bool RenderPipelineAssetCodec::Load(const toml::table& table, RenderPipelineAsset& out)
{
    const auto* type = table["type"].as_string();
    const auto* version = table["schemaVersion"].as_integer();
    if (!type || type->get() != RenderPipelineAsset::TYPE_NAME || !version
        || version->get() != RenderPipelineAsset::SCHEMA_VERSION) {
        return false;
    }

    // 既定値から始めた別のアセットへ読み、型違い・未知の名前・値域外のいずれかがあれば out を変えずに拒否する。
    RenderPipelineAsset parsed;
    util::TomlReadReflector reader(table);
    reader.SetRecordTypeMismatches(true);
    parsed.Reflect(reader);
    if (!reader.TypeMismatches().empty()) {
        for (const std::string& mismatch : reader.TypeMismatches()) {
            FBZZ_LOG_WARN("RenderPipelineAsset: %s", mismatch.c_str());
        }
        return false;
    }
    if (!Valid(parsed.m_settings)) {
        return false;
    }
    std::ostringstream preserved;
    preserved << table;
    std::vector<size_t> preservedPassIndices(parsed.m_settings.passOverrides.size());
    for (size_t i = 0; i < preservedPassIndices.size(); ++i) {
        preservedPassIndices[i] = i;
    }
    out.m_settings = std::move(parsed.m_settings);
    out.m_preservedToml = preserved.str();
    out.m_preservedPassIndices = std::move(preservedPassIndices);
    return true;
}

bool RenderPipelineAssetCodec::Save(const RenderPipelineAsset& asset, toml::table& out)
{
    if (!Valid(asset.m_settings)) {
        return false;
    }
    toml::table table;
    if (!asset.m_preservedToml.empty()) {
        auto original = toml::parse(asset.m_preservedToml);
        if (!original) {
            return false;
        }
        table = std::move(original.table());
    }

    // Reflect は非 const のため、保存する値の複製を書き出す。
    RenderPipelineAsset source;
    source.m_settings = asset.m_settings;
    source.m_preservedPassIndices = asset.m_preservedPassIndices;
    toml::table written;
    util::TomlWriteReflector writer(written);
    source.Reflect(writer);
    InheritPassOverrideFields(written, table, asset.m_preservedPassIndices);
    table.insert_or_assign("type", RenderPipelineAsset::TYPE_NAME);
    MergeInto(table, written);
    out = std::move(table);
    return true;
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
    if (absolute.empty() || !util::FileSystem::Exists(absolute)) {
        return false;
    }
    const auto* pipeline = TryAsExactDataAsset<RenderPipelineAsset>(DataAssetRegistry::Resolve(reference));
    if (!pipeline || !Valid(pipeline->Settings())) {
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
    if (std::filesystem::exists(util::FileSystem::PathFromUtf8(absolute), error) || error) {
        return false;
    }
    toml::table table;
    if (!RenderPipelineAssetCodec::Save(captured, table)) {
        return false;
    }
    std::ostringstream text;
    text << table;
    if (!util::FileSystem::WriteTextAtomic(absolute, text.str())) {
        return false;
    }
    (void)DataAssetRegistry::ReloadFile(absolute);
    return true;
}

} // namespace fbzz::asset

FBZZ_REGISTER_BUILTIN_DATA_ASSET(::fbzz::asset::RenderPipelineAsset);
