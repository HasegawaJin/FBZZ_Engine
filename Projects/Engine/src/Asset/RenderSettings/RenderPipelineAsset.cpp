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
#include <Engine/Serialization/SettingFieldReflect.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <Core/Logger/Logger.hpp>
#include "HybridQualityToml.hpp"
#include "RenderPipelineAssetCodec.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace fbzz::asset {
namespace {

/// @brief アセットが所有する項目だけを source から target へ複製する。Volume・環境・実行時設定・診断設定は target のまま残す。
/// @param[in] source 複製元。
/// @param[out] target 複製先。アセットが所有しない項目は変更しない。
/// @note 複製する項目は、各節の項目一覧で「アセットが持つ」と印を付けた項目だけ。項目を足したときの複製の書き足しは要らない。
void CopyOwned(const renderer::RenderSettings& source, renderer::RenderSettings& target)
{
    renderer::CopySettingsOwnedBy(source, target, renderer::SettingOwner::Asset);
}

/// @brief シャドウマップとフロクセルの寸法に使える符号付き整数の上限。
constexpr auto MAX_SIGNED_DIMENSION = static_cast<uint32_t>(renderer::MAX_SETTING_DIMENSION);

/// @brief アセットに保存できる描画モード・パイプライン・スケジュール方針の範囲か調べる。
/// @param[in] value 調べる設定。
/// @return 範囲内なら true。
bool RenderModesValid(const renderer::RenderSettings& value)
{
    // 保存名のある列挙値 (パイプライン・描画方式・RT のモード・スケジュール方針) は、項目一覧の保存名の数を範囲とする。
    if (!renderer::AreSettingEnumsInRange(value, renderer::SettingOwner::Asset)) {
        return false;
    }
    return renderer::IsHybridQualityValid(value.hybridQuality);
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
        || value.clustered.manyLightSamples < renderer::MIN_MANY_LIGHT_SAMPLES
        || value.clustered.manyLightSamples > renderer::MAX_MANY_LIGHT_SAMPLES) {
        return false;
    }
    for (uint32_t dimension : {value.froxelFog.gridX, value.froxelFog.gridY, value.froxelFog.gridZ}) {
        if (!dimension || dimension > MAX_SIGNED_DIMENSION) {
            return false;
        }
    }

    // レンダーグラフの上書きで参照するパスとリソースに名前が必要。
    for (const auto& entry : value.graph.passOverrides) {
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
        util::ReflectSettingFields(reflector, settings.plan, renderer::RENDER_PLAN_SETTINGS_FIELDS, util::SettingFormat::Asset);
        // UI の編集可否だけを制限し、TOML は保存済み RT 要求をそのまま保持する。
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        util::ReflectSettingFields(reflector, settings.modeRequest, renderer::RENDER_MODE_REQUEST_FIELDS, util::SettingFormat::Asset);
        reflector.SetFieldEnabled(true);
        util::ReflectSettingFields(reflector, settings.geometry, renderer::GEOMETRY_SETTINGS_FIELDS, util::SettingFormat::Asset);
    }
    {
        util::ObjectScope scope(reflector, "hybrid");
        reflector.SetFieldEnabled(core::DeveloperMode::IsEnabled());
        ReflectHybridQuality(reflector, settings.hybridQuality);
        reflector.SetFieldEnabled(true);
    }
}

/// @brief shadow セクション (影の ON/OFF・解像度・カスケード・PCF・PCSS・点光源の影) を登録する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
void ReflectShadowSection(scene::IReflector& reflector, renderer::RenderSettings& settings)
{
    util::ObjectScope scope(reflector, "shadow");
    util::ReflectSettingFields(reflector, settings.shadow, renderer::SHADOW_SETTINGS_FIELDS, util::SettingFormat::Asset);
}

/// @brief clustered / particles / froxel セクションを登録する。
/// @param[in,out] reflector 項目を登録する Reflector。
/// @param[in,out] settings 登録する設定。
void ReflectClusteredParticlesFroxel(scene::IReflector& reflector, renderer::RenderSettings& settings)
{
    {
        util::ObjectScope scope(reflector, "clustered");
        util::ReflectSettingFields(reflector, settings.clustered, renderer::CLUSTERED_SETTINGS_FIELDS, util::SettingFormat::Asset);
    }
    {
        util::ObjectScope scope(reflector, "particles");
        util::ReflectSettingFields(reflector, settings.particles, renderer::PARTICLE_SETTINGS_FIELDS, util::SettingFormat::Asset);
    }
    {
        // 保存するのはグリッド寸法だけ。残りの項目は Volume が供給する。
        util::ObjectScope scope(reflector, "froxel");
        util::ReflectSettingFields(reflector, settings.froxelFog, renderer::FROXEL_FOG_SETTINGS_FIELDS, util::SettingFormat::Asset);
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
    // スケジュール方針は項目一覧が宣言する。passOverrides は一覧が読み飛ばすので、直後に手で宣言する。
    util::ReflectSettingFields(reflector, settings.graph, renderer::RENDER_GRAPH_SETTINGS_FIELDS, util::SettingFormat::Asset);
    // 要素の追加・削除・並べ替えを Inspector から受けるため、ObjectListField ではなく手で展開する。
    auto& passOverrides = settings.graph.passOverrides;
    const size_t count = reflector.BeginObjectList("passOverrides", passOverrides.size());
    passOverrides.resize(count);
    preservedPassIndices.resize(count, scene::IReflector::NO_REMOVE);
    for (size_t i = 0; i < count; ++i) {
        reflector.BeginObjectElement(i);
        auto& entry = passOverrides[i];
        reflector.Field("name", entry.name);
        reflector.Field("enabled", entry.enabled);
        reflector.Field("allowCulling", entry.allowCulling);
        reflector.ListField("extraReads", entry.extraReads);
        reflector.EndObjectElement();
    }
    const size_t removed = reflector.EndObjectList();
    if (removed < passOverrides.size()) {
        passOverrides.erase(passOverrides.begin() + static_cast<std::ptrdiff_t>(removed));
        preservedPassIndices.erase(preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(removed));
        return;
    }
    size_t from = 0;
    size_t to = 0;
    if (reflector.ObjectListMove(from, to) && from < passOverrides.size()
        && to < passOverrides.size() && from != to) {
        auto moved = std::move(passOverrides[from]);
        const size_t preserved = preservedPassIndices[from];
        passOverrides.erase(passOverrides.begin() + static_cast<std::ptrdiff_t>(from));
        preservedPassIndices.erase(preservedPassIndices.begin() + static_cast<std::ptrdiff_t>(from));
        passOverrides.insert(passOverrides.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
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
