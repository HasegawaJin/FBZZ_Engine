/// @file    VolumeOverrides.cpp
/// @brief   組み込み VolumeOverride の効果の表と実装、レジストリ登録。
/// @author  Hasegawa Jin
/// @date    2026-08-14
///
/// 設定の項目一覧から動く効果は、この表に名前・表示名・分類を 1 行ずつ並べるだけで登録できる。
/// 各効果の Apply は「対象の現在値と自分の値を weight で混ぜ、対応する enabled を立てる」だけで、
/// 混ぜ方の規則 (float は線形、bool / int は閾値) は PostProcessBlend の BlendXxx に集約されている。
#include <Engine/Asset/RenderSettings/VolumeOverrides.hpp>
#include <Graphics/Frame/View/PostProcessBlend.hpp>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::asset {

namespace {

using scene::IReflector;

/// @brief 設定の項目一覧から動く効果の表。typeName は項目一覧の EnablesEffect / InEffect に渡した綴りと同じにする。
/// @note 綴りの食い違い (項目だけがあって表にない、表だけがあって項目がない) は VolumeOverrideFormatGoldenTests が検出する。
constexpr VolumeEffectInfo SETTINGS_EFFECTS[] = {
    // 露出
    {"Exposure",        "Exposure",                       VolumeOverrideCategory::Exposure},
    {"AutoExposure",    "Auto Exposure",                  VolumeOverrideCategory::Exposure},
    // アンチエイリアシング (FXAA / TAA は同一スロットで排他)
    {"FXAA",            "FXAA",                           VolumeOverrideCategory::AntiAliasing},
    {"TAA",             "TAA (Temporal)",                 VolumeOverrideCategory::AntiAliasing},
    // アンビエントオクルージョン (SSAO / GTAO は同一スロットで排他)
    {"SSAO",            "SSAO (Simple)",                  VolumeOverrideCategory::AmbientOcclusion},
    {"GTAO",            "GTAO (Ground Truth)",            VolumeOverrideCategory::AmbientOcclusion},
    // 色
    {"Bloom",           "Bloom",                          VolumeOverrideCategory::Color},
    {"ColorGrading",    "Color Grading",                  VolumeOverrideCategory::Color},
    {"LUTColorGrading", "LUT Color Grading (Procedural)", VolumeOverrideCategory::Color},
    {"ColorFilter",     "Color Filter",                   VolumeOverrideCategory::Color},
    {"Clarity",         "Clarity",                        VolumeOverrideCategory::Color},
    {"ShadowHighlight", "Shadows / Highlights",           VolumeOverrideCategory::Color},
    {"Sharpen",         "Sharpen",                        VolumeOverrideCategory::Color},
    {"FilmGrain",       "Film Grain",                     VolumeOverrideCategory::Color},
    // レンズ
    {"Vignette",            "Vignette",             VolumeOverrideCategory::Lens},
    {"DepthOfField",        "Depth of Field",       VolumeOverrideCategory::Lens},
    {"ChromaticAberration", "Chromatic Aberration", VolumeOverrideCategory::Lens},
    {"LensDistortion",      "Lens Distortion",      VolumeOverrideCategory::Lens},
    {"LensFlare",           "Lens Flare",           VolumeOverrideCategory::Lens},
    {"MotionBlur",          "Motion Blur",          VolumeOverrideCategory::Lens},
    // 大気
    {"Fog",             "Fog",              VolumeOverrideCategory::Atmosphere},
    {"VolumetricLight", "Volumetric Light", VolumeOverrideCategory::Atmosphere},
    {"FroxelFog",       "Froxel Fog",       VolumeOverrideCategory::Atmosphere},
    // 影・反射 (いずれも Deferred Pipeline 専用)
    {"SSR",           "Screen Space Reflections", VolumeOverrideCategory::Shadowing},
    {"ContactShadow", "Contact Shadows",          VolumeOverrideCategory::Shadowing},
    // 演出
    {"Sepia",     "Sepia",     VolumeOverrideCategory::Stylize},
    {"Invert",    "Invert",    VolumeOverrideCategory::Stylize},
    {"Posterize", "Posterize", VolumeOverrideCategory::Stylize},
    {"Pixelate",  "Pixelate",  VolumeOverrideCategory::Stylize},
};

/// @brief 効果の表の全行を VolumeOverrideFactory へ登録する。
/// @return 常に true。静的な変数の初期化子として呼ぶための戻り値。
bool RegisterSettingsEffects()
{
    for (const VolumeEffectInfo& info : SETTINGS_EFFECTS) {
        VolumeOverrideFactory::Register(info.typeName, [&info]() { return std::make_unique<SettingsEffectOverride>(info); });
    }
    return true;
}

/// @brief 文字列のフィールドを宣言する。
void Text(IReflector& r, const char* name, std::string& value)
{
    r.BeginField(name, name);
    r.Field(name, value);
}

/// @brief 範囲を持たない float のフィールドを宣言する。
void Number(IReflector& r, const char* name, float& value)
{
    r.BeginField(name, name);
    r.Field(name, value);
}

} // namespace

SettingsEffectOverride::SettingsEffectOverride(const VolumeEffectInfo& info)
    : m_info(&info)
    , m_params(&VolumeParamsOf(info.typeName))
{
    // 値は項目一覧の既定値 (効果を追加した直後の値) で始める。
    m_values.reserve(m_params->size());
    for (const VolumeParam& param : *m_params) {
        m_values.push_back(DefaultValueOf(param));
    }
}

void SettingsEffectOverride::Apply(renderer::VolumeSettings& target, float weight) const
{
    // 解決中の設定へ、パラメーターごとに自分の値を weight で混ぜる。ON/OFF のパラメーターは true を混ぜる。
    for (std::size_t i = 0; i < m_params->size(); ++i) {
        (*m_params)[i].apply(target, m_values[i], weight);
    }
}

void SettingsEffectOverride::Reflect(IReflector& r)
{
    // Inspector と .fzdata の読み書きの両方がこの順 (項目一覧の並び) に通る。
    for (std::size_t i = 0; i < m_params->size(); ++i) {
        ReflectParam(r, (*m_params)[i], m_values[i]);
    }
}

void CustomEffectOverride::Apply(renderer::VolumeSettings& target, float weight) const
{
    // 配列要素の「半分だけ存在する」状態を定義できないため、補間せず閾値で足す。
    //       重みが半分を超えたときにパスとして追加し、パラメーターはオーバーライドの
    //       値をそのまま使う。
    if (weight < 0.5f) {
        return;
    }

    renderer::CustomPostProcessSettings applied = effect;
    applied.enabled = true;
    target.post.customEffects.push_back(std::move(applied));
}

void CustomEffectOverride::Reflect(IReflector& r)
{
    Text(r, "name", effect.name);
    r.BeginField("shaderPath", "shaderPath");
    r.SetFileExtensions(".hlsl");
    r.Field("shaderPath", effect.shaderPath);
    // .mat を指すと、シェーダー・テクスチャ・名前付きパラメーターがそちらから来る。
    r.BeginField("materialPath", "materialPath");
    r.SetFileExtensions(".mat");
    r.Field("materialPath", effect.materialPath);
    ReflectRangedFloat(r, "intensity", effect.intensity, 0.0f, 4.0f);
    ReflectRangedFloat(r, "blend",     effect.blend, 0.0f, 1.0f);

    // 列挙は int で出す (Fog の source と同じ扱い)。
    //       stage     0 = SceneHDR (Composite 前) / 1 = PostProcess (後) / 2 = AfterOpaque (半透明の前)
    //       blendMode 0 = 置き換え / 1 = アルファ / 2 = 加算 / 3 = 事前乗算 (HDR の段のみ有効)
    int stage = static_cast<int>(effect.stage);
    ReflectRangedInt(r, "stage", stage, 0, 2);
    effect.stage = static_cast<renderer::CustomPassStage>(stage);

    int blendMode = static_cast<int>(effect.blendMode);
    ReflectRangedInt(r, "blendMode", blendMode, 0, 3);
    effect.blendMode = static_cast<renderer::BlendMode>(blendMode);

    // 追加入力のビット (CustomPassInput)。
    //       1 深度 / 2 オブジェクトマスク / 4 速度 / 8 法線 / 16 ブルーム / 32 AO
    int inputs = static_cast<int>(effect.inputs);
    ReflectRangedInt(r, "inputs", inputs, 0, 63);
    effect.inputs = static_cast<uint32_t>(inputs);

    ReflectRangedInt(r, "iterations", effect.iterations, 1, 8);
    ReflectRangedInt(r, "downscale",  effect.downscale,  1, 8);

    for (int i = 0; i < 8; ++i) {
        char name[16];
        std::snprintf(name, sizeof(name), "param%d", i);
        Number(r, name, effect.parameters[i]);
    }
}

} // namespace fbzz::asset

/// @name レジストリ登録
/// @note 登録漏れを 1 か所で目視確認できるようにするため、ファイル末尾にまとめる。
///       効果の表 (SETTINGS_EFFECTS) は 1 つの初期化子で全行を登録する。
/// @{
namespace {
[[maybe_unused]] const bool s_settingsEffectsRegistered = ::fbzz::asset::RegisterSettingsEffects();
} // namespace
FBZZ_REGISTER_VOLUME_OVERRIDE(::fbzz::asset::CustomEffectOverride)
/// @}
