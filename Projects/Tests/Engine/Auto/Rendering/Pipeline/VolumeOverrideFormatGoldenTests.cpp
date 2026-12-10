/// @file    VolumeOverrideFormatGoldenTests.cpp
/// @brief   Volume の上書き (キー・既定値・範囲・表示・適用結果) と画質プリセットの結果を固定する黄金テスト。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 期待値 (VolumeOverrideFormatGolden.inl) は手書きではなく、項目一覧へ置き換える前の VolumeOverrides・ApplyVolumeSettings・ApplyQualityPreset を実行して得た記録。
/// 保存形式 (.fzdata のキー・既定値) や適用結果を意図して変えるときだけ更新する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/FieldDetailRecorder.hpp>
#include <TestKit/Graphics/SettingFieldDump.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>
#include <Engine/Asset/RenderSettings/VolumeEffectParams.hpp>
#include <Engine/Asset/RenderSettings/VolumeOverrides.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <Graphics/Frame/View/PostProcessBlend.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief 期待値。1 行 1 要素。
const std::vector<std::string> GOLDEN = {
#include "VolumeOverrideFormatGolden.inl"
};

/// @brief 記録を行の並びとして組み立てる。
class Report {
public:
    /// @brief 見出し行と本文を足す。
    void Section(const std::string& title, const std::vector<std::string>& body)
    {
        m_lines.push_back("## " + title);
        m_lines.insert(m_lines.end(), body.begin(), body.end());
    }

    /// @brief 1 行を足す。
    void Line(const std::string& text) { m_lines.push_back(text); }

    /// @brief 組み立てた行。
    [[nodiscard]] const std::vector<std::string>& Lines() const { return m_lines; }

private:
    std::vector<std::string> m_lines; ///< 記録した行。
};

/// @brief 登録済みの全効果について、Reflect の記録と適用結果を作る。
void RecordEffects(Report& report)
{
    const auto& entries = asset::VolumeOverrideFactory::RegisteredEntries();
    std::vector<std::string> list;
    for (const auto& e : entries) {
        list.push_back(e.typeName + " | " + e.displayName + " | " + asset::ToString(e.category) + " | " + (e.allowsMultiple ? "multi" : "single"));
    }
    report.Section("entries", list);

    const renderer::VolumeSettings baseline;
    const auto baselineDump = testkit::DumpVolumeSettings(baseline);
    for (const auto& e : entries) {
        auto def = asset::VolumeOverrideFactory::Create(e.typeName);
        testkit::FieldDetailRecorder rec(false);
        def->Reflect(rec);
        report.Section("reflect-default " + e.typeName, rec.Lines());
        renderer::VolumeSettings applied;
        def->Apply(applied, 1.0f);
        report.Section("apply-default-w1 " + e.typeName, testkit::DiffSettingLines(baselineDump, testkit::DumpVolumeSettings(applied)));

        auto distinct = asset::VolumeOverrideFactory::Create(e.typeName);
        testkit::FieldDetailRecorder mutate(true);
        distinct->Reflect(mutate);
        report.Section("reflect-distinct " + e.typeName, mutate.Lines());
        testkit::FieldDetailRecorder reread(false);
        distinct->Reflect(reread);
        report.Section("reflect-distinct-reread " + e.typeName, reread.Lines());
        for (const float weight : {1.0f, 0.25f, 0.6f}) {
            renderer::VolumeSettings blended;
            distinct->Apply(blended, weight);
            char title[64];
            std::snprintf(title, sizeof(title), "apply-distinct-w%.2f ", weight);
            report.Section(title + e.typeName, testkit::DiffSettingLines(baselineDump, testkit::DumpVolumeSettings(blended)));
        }
    }
}

/// @brief 全効果を適用した Volume を RenderSettings へ流した結果と、既定の Volume の記録を作る。
void RecordApplyVolume(Report& report)
{
    renderer::VolumeSettings volume;
    for (const auto& e : asset::VolumeOverrideFactory::RegisteredEntries()) {
        auto distinct = asset::VolumeOverrideFactory::Create(e.typeName);
        testkit::FieldDetailRecorder mutate(true);
        distinct->Reflect(mutate);
        distinct->Apply(volume, 1.0f);
    }
    // 効果に出ない Volume 供給項目と、Volume が供給しないグリッド寸法も既定値と違う値にする。
    volume.post.lens.radialBlur = 0.3f;
    volume.post.lens.shockRingAmplitude = 0.2f;
    volume.post.lens.shockRingRadius = 0.4f;
    volume.post.lens.shockRingWidth = 0.05f;
    volume.post.lens.shockRingCenter[0] = 0.1f;
    volume.post.lens.shockRingCenter[1] = 0.9f;
    volume.post.screenFadeAlpha = 0.5f;
    volume.post.screenFadeColor[0] = 0.2f;
    volume.post.screenFadeColor[1] = 0.4f;
    volume.post.screenFadeColor[2] = 0.6f;
    volume.froxelFog.gridX = 7;
    volume.froxelFog.gridY = 8;
    volume.froxelFog.gridZ = 9;
    report.Section("volume-all-distinct", testkit::DumpVolumeSettings(volume));

    renderer::RenderSettings out;
    out.froxelFog.gridX = 32;
    out.froxelFog.gridY = 24;
    out.froxelFog.gridZ = 16;
    out.postProcess.screenFadeAlpha = 0.9f;
    out.ibl.intensity = 3.0f;
    const auto before = testkit::DumpRenderSettings(out);
    renderer::ApplyVolumeSettings(volume, out);
    report.Section("apply-volume-settings", testkit::DiffSettingLines(before, testkit::DumpRenderSettings(out)));

    renderer::VolumeSettings both;
    both.post.fxaaEnabled = true;
    both.taa.enabled = true;
    both.gtao.enabled = true;
    both.post.ambientOcclusion.enabled = true;
    renderer::RenderSettings exclusive;
    renderer::ApplyVolumeSettings(both, exclusive);
    report.Section("apply-volume-exclusive",
        testkit::DiffSettingLines(testkit::DumpRenderSettings(renderer::RenderSettings{}), testkit::DumpRenderSettings(exclusive)));

    // 全効果 OFF の既定値。置き換え前のコンストラクターの代入 (7 項目) と同じ結果になること。
    renderer::VolumeSettings oldStyle;
    oldStyle = renderer::VolumeSettings{};
    oldStyle.post.fxaaEnabled = false;
    oldStyle.post.bloom.enabled = false;
    oldStyle.post.ambientOcclusion.enabled = false;
    oldStyle.post.colorGrading.enabled = false;
    oldStyle.post.imageQuality.clarityEnabled = false;
    oldStyle.post.imageQuality.shadowHighlightEnabled = false;
    oldStyle.post.imageQuality.colorFilterEnabled = false;
    const renderer::VolumeSettings fresh;
    report.Section("volume-default-ctor-vs-old", testkit::DiffSettingLines(testkit::DumpVolumeSettings(oldStyle), testkit::DumpVolumeSettings(fresh)));
    report.Section("volume-default", testkit::DumpVolumeSettings(fresh));
}

/// @brief 画質プリセットの適用結果と逆引きを記録する。
void RecordPresets(Report& report)
{
    const renderer::RenderSettings def;
    const auto defDump = testkit::DumpRenderSettings(def);
    const char* names[] = {"Low", "Medium", "High", "Ultra"};
    for (int p = 0; p < 4; ++p) {
        renderer::RenderSettings s;
        renderer::ApplyQualityPreset(s, static_cast<renderer::QualityPreset>(p));
        report.Section(std::string("preset-diff-from-default ") + names[p], testkit::DiffSettingLines(defDump, testkit::DumpRenderSettings(s)));
        report.Line(std::string("detect-after-apply ") + names[p] + " -> " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(s))));
    }
    report.Line("detect-default -> " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(def))));
    renderer::RenderSettings conflicting;
    conflicting.taa.enabled = true;
    conflicting.postProcess.fxaaEnabled = true;
    conflicting.gtao.enabled = true;
    conflicting.postProcess.ambientOcclusion.enabled = true;
    renderer::ApplyQualityPreset(conflicting, renderer::QualityPreset::Medium);
    report.Section("preset-on-conflicting", testkit::DiffSettingLines(defDump, testkit::DumpRenderSettings(conflicting)));
    renderer::RenderSettings outOfRange;
    renderer::ApplyQualityPreset(outOfRange, static_cast<renderer::QualityPreset>(9));
    report.Line("apply-out-of-range-preset: " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(outOfRange))));
    for (const uint32_t resolution : {100u, 512u, 700u, 1024u, 1500u, 2048u, 3000u, 4096u, 9000u}) {
        renderer::RenderSettings s;
        s.shadow.mapResolution = resolution;
        s.shadow.cascadeCount = 3;
        report.Line("detect-custom res=" + std::to_string(resolution) + " -> " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(s))));
    }
    renderer::RenderSettings highMinusBloom;
    renderer::ApplyQualityPreset(highMinusBloom, renderer::QualityPreset::High);
    highMinusBloom.postProcess.bloom.enabled = false;
    report.Line("detect-high-minus-bloom -> " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(highMinusBloom))));
    renderer::RenderSettings ultraMinusBlur;
    renderer::ApplyQualityPreset(ultraMinusBlur, renderer::QualityPreset::Ultra);
    ultraMinusBlur.motionBlur.enabled = false;
    report.Line("detect-ultra-minus-motionblur -> " + std::to_string(static_cast<int>(renderer::DetectQualityPreset(ultraMinusBlur))));
}

class VolumeOverrideFormatGoldenTest : public testkit::EngineFixture {};

} // namespace

/// @brief 効果のキー・表示・既定値・範囲・適用結果・画質プリセットが、置き換え前の記録と一致する。
TEST_F(VolumeOverrideFormatGoldenTest, MatchesRecordingFromBeforeFieldListMigration)
{
    Report report;
    RecordEffects(report);
    RecordApplyVolume(report);
    RecordPresets(report);
    EXPECT_EQ(report.Lines(), GOLDEN);
}

/// @brief 項目一覧に出てくる効果名と、登録済みの効果が過不足なく一致する (綴りの食い違いの検出)。
TEST_F(VolumeOverrideFormatGoldenTest, SettingEffectNamesMatchRegisteredEffects)
{
    std::vector<std::string> registered;
    for (const auto& entry : asset::VolumeOverrideFactory::RegisteredEntries()) {
        if (entry.typeName != asset::CustomEffectOverride::TYPE_NAME) {
            registered.push_back(entry.typeName);
        }
    }
    std::sort(registered.begin(), registered.end());
    EXPECT_EQ(asset::VolumeEffectNamesInSettings(), registered);
}

/// @brief 全項目を変えた効果を TOML へ書いて読み戻すと、記録が元と一致する。
TEST_F(VolumeOverrideFormatGoldenTest, DistinctOverridesSurviveTomlRoundTrip)
{
    asset::PostProcessProfile original;
    for (const auto& entry : asset::VolumeOverrideFactory::RegisteredEntries()) {
        auto created = asset::VolumeOverrideFactory::Create(entry.typeName);
        testkit::FieldDetailRecorder mutate(true);
        created->Reflect(mutate);
        original.overrides.push_back(std::move(created));
    }
    toml::table table;
    util::TomlWriteReflector writer(table);
    original.Reflect(writer);
    asset::PostProcessProfile loaded;
    util::TomlReadReflector reader(table);
    loaded.Reflect(reader);
    ASSERT_EQ(loaded.overrides.size(), original.overrides.size());
    for (std::size_t i = 0; i < original.overrides.size(); ++i) {
        testkit::FieldDetailRecorder expected(false);
        original.overrides[i]->Reflect(expected);
        testkit::FieldDetailRecorder actual(false);
        loaded.overrides[i]->Reflect(actual);
        EXPECT_EQ(actual.Lines(), expected.Lines()) << original.overrides[i]->GetTypeName();
    }
}

} // namespace fbzz::tests
