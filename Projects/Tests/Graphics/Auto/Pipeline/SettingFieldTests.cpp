/// @file    SettingFieldTests.cpp
/// @brief   設定の項目リスト (SettingField) の完全性検査、コピー、範囲が検証規則と一致すること、RenderSettings の節の一覧と型での取り出しを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/View/HybridQualitySettings.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <vector>

namespace {

namespace r = fbzz::renderer;

struct Sample {
    int a = 1;
    float b = 2.0f;
    float color[3] = {0.1f, 0.2f, 0.3f};
    bool runtimeOnly = false;
};

inline constexpr auto SAMPLE_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a).Within(0, 10),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
    r::RuntimeField("runtimeOnly", &Sample::runtimeOnly),
};
inline constexpr auto MISSING_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
};
inline constexpr auto DUPLICATE_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a),
    r::AssetField("a2", &Sample::a),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
};

static_assert(r::IsCompleteSettingFieldList<Sample>(SAMPLE_FIELDS));
static_assert(!r::IsCompleteSettingFieldList<Sample>(MISSING_FIELDS), "メンバーの書き漏れを検出できること");
static_assert(!r::IsCompleteSettingFieldList<Sample>(DUPLICATE_FIELDS), "同じメンバーの重複を検出できること");

} // namespace

namespace fbzz::tests {

/// @brief Asset の項目だけがコピーされ、Runtime の項目はコピー先の値のまま残る。配列は要素ごとにコピーされる。
TEST(SettingFieldTest, CopyOnlyCopiesFieldsOfRequestedOwner)
{
    Sample source;
    source.a = 7;
    source.b = 9.5f;
    source.color[1] = 0.9f;
    source.runtimeOnly = true;
    Sample target;
    r::CopySettingFields(source, target, SAMPLE_FIELDS, r::SettingOwner::Asset);
    EXPECT_EQ(target.a, 7);
    EXPECT_FLOAT_EQ(target.b, 9.5f);
    EXPECT_FLOAT_EQ(target.color[1], 0.9f);
    EXPECT_FALSE(target.runtimeOnly);
}

/// @brief 範囲を付けた項目だけが範囲を持ち、付けた値が保たれる。
TEST(SettingFieldTest, WithinRecordsBounds)
{
    const auto& first = std::get<0>(SAMPLE_FIELDS);
    EXPECT_TRUE(first.bounds.enabled);
    EXPECT_EQ(first.bounds.min, 0.0);
    EXPECT_EQ(first.bounds.max, 10.0);
    EXPECT_FALSE(std::get<1>(SAMPLE_FIELDS).bounds.enabled);
}

/// @brief Hybrid 品質の項目リストの範囲と IsHybridQualityValid の境界が一致する (範囲内は有効、範囲の外は無効)。
TEST(SettingFieldTest, HybridQualityBoundsMatchValidity)
{
    int checkedFields = 0;
    r::ForEachSettingField(r::HYBRID_QUALITY_FIELDS, [&](const auto& field) {
        if (!field.bounds.enabled) {
            return;
        }
        ++checkedFields;
        r::HybridQualitySettings base;
        ASSERT_TRUE(r::IsHybridQualityValid(base));
        using Value = std::remove_cvref_t<decltype(base.*(field.member))>;
        r::HybridQualitySettings low = base;
        low.*(field.member) = static_cast<Value>(field.bounds.min);
        EXPECT_TRUE(r::IsHybridQualityValid(low)) << field.key;
        r::HybridQualitySettings high = base;
        high.*(field.member) = static_cast<Value>(field.bounds.max);
        EXPECT_TRUE(r::IsHybridQualityValid(high)) << field.key;
        r::HybridQualitySettings above = base;
        above.*(field.member) = static_cast<Value>(field.bounds.max + 1.0);
        EXPECT_FALSE(r::IsHybridQualityValid(above)) << field.key;
        if (field.bounds.min >= 1.0) {
            r::HybridQualitySettings below = base;
            below.*(field.member) = static_cast<Value>(field.bounds.min - 1.0);
            EXPECT_FALSE(r::IsHybridQualityValid(below)) << field.key;
        }
    });
    EXPECT_EQ(checkedFields, 7);
}

/// @brief 型で節を引くと、RenderSettings の対応するメンバーそのものが返る (const・非 const とも)。
TEST(RenderSettingsSectionsTest, FindSettingsSectionReturnsTheMemberItself)
{
    r::RenderSettings settings;
    EXPECT_EQ(&r::FindSettingsSection<r::RenderPlanSettings>(settings), &settings.plan);
    EXPECT_EQ(&r::FindSettingsSection<r::ShadowSettings>(settings), &settings.shadow);
    EXPECT_EQ(&r::FindSettingsSection<r::GeometrySettings>(settings), &settings.geometry);
    EXPECT_EQ(&r::FindSettingsSection<r::ParticleSettings>(settings), &settings.particles);
    EXPECT_EQ(&r::FindSettingsSection<r::SelectionSettings>(settings), &settings.selection);
    EXPECT_EQ(&r::FindSettingsSection<r::RenderGraphSettings>(settings), &settings.graph);
    EXPECT_EQ(&r::FindSettingsSection<r::DisplaySettings>(settings), &settings.display);
    EXPECT_EQ(&r::FindSettingsSection<r::PostProcessSettings>(settings), &settings.postProcess);
    EXPECT_EQ(&r::FindSettingsSection<r::ClusteredSettings>(settings), &settings.clustered);
    EXPECT_EQ(&r::FindSettingsSection<r::RenderModeRequest>(settings), &settings.modeRequest);

    const r::RenderSettings& readOnly = settings;
    EXPECT_EQ(&r::FindSettingsSection<r::TAASettings>(readOnly), &settings.taa);
    r::FindSettingsSection<r::ShadowSettings>(settings).enabled = false;
    EXPECT_FALSE(settings.shadow.enabled);
}

/// @brief 節を型で探す取り出し口は、節の型だけを節として扱い、取り出した参照は RenderSettings のメンバーそのもの。
TEST(RenderSettingsSectionsTest, SectionsAdapterKnowsOnlySectionTypes)
{
    static_assert(r::RenderSettingsSections::HAS<r::ShadowSettings>);
    static_assert(r::RenderSettingsSections::HAS<r::GeometrySettings>);
    static_assert(!r::RenderSettingsSections::HAS<int>);
    static_assert(!r::RenderSettingsSections::HAS<r::RenderSettings>);
    r::RenderSettings settings;
    EXPECT_EQ(&r::RenderSettingsSections::Get<r::ParticleSettings>(settings), &settings.particles);
}

/// @brief 節を順に訪問すると、一覧の数だけ、別々の節を 1 回ずつ訪れる。
TEST(RenderSettingsSectionsTest, ForEachSettingsSectionVisitsEverySectionOnce)
{
    r::RenderSettings settings;
    std::vector<const void*> visited;
    r::ForEachSettingsSection(settings, [&](const auto& section) { visited.push_back(&section); });
    EXPECT_EQ(visited.size(), std::tuple_size_v<std::remove_cvref_t<decltype(r::RENDER_SETTINGS_SECTIONS)>>);
    std::sort(visited.begin(), visited.end());
    EXPECT_EQ(std::adjacent_find(visited.begin(), visited.end()), visited.end());
}

/// @brief アセットの項目だけが全節からコピーされ、実行時・診断の項目と一覧を持たない節は変わらない。
TEST(RenderSettingsSectionsTest, CopySettingsOwnedByCopiesOnlyAssetFields)
{
    r::RenderSettings source;
    source.shadow.enabled = false;
    source.plan.pipeline = r::RenderingPipeline::DeferredPlus;
    source.plan.viewMode = r::ViewMode::Unlit;
    source.geometry.drawMode = r::GeometryDrawMode::MESH_SHADER;
    source.geometry.rasterMode = r::RasterGeometryMode::TRIANGLE_STRIP;
    source.geometry.gpuInstancing = false;
    source.particles.budget = 77;
    source.particles.overdrawView = true;
    source.graph.schedulePolicy = r::RenderGraphSchedulePolicy::MinimizeLifetimes;
    source.graph.passOverrides = {{"Bloom", false, true, {}}};
    source.graph.passViewerEnabled = true;
    source.selection.selectedObjects.push_back({3u, 4u});
    source.selection.outlineWidth = 0.5f;
    source.display.renderScale = 0.7f;

    r::RenderSettings target;
    r::CopySettingsOwnedBy(source, target, r::SettingOwner::Asset);

    EXPECT_FALSE(target.shadow.enabled);
    EXPECT_EQ(target.plan.pipeline, r::RenderingPipeline::DeferredPlus);
    EXPECT_EQ(target.geometry.drawMode, r::GeometryDrawMode::MESH_SHADER);
    EXPECT_FALSE(target.geometry.gpuInstancing);
    EXPECT_EQ(target.particles.budget, 77);
    EXPECT_EQ(target.graph.schedulePolicy, r::RenderGraphSchedulePolicy::MinimizeLifetimes);
    ASSERT_EQ(target.graph.passOverrides.size(), 1u);
    EXPECT_EQ(target.graph.passOverrides[0].name, "Bloom");

    EXPECT_EQ(target.plan.viewMode, r::ViewMode::Lit);
    EXPECT_EQ(target.geometry.rasterMode, r::RasterGeometryMode::TRIANGLE_LIST);
    EXPECT_FALSE(target.particles.overdrawView);
    EXPECT_FALSE(target.graph.passViewerEnabled);
    EXPECT_TRUE(target.selection.selectedObjects.empty());
    EXPECT_FLOAT_EQ(target.selection.outlineWidth, 0.045f);
    EXPECT_FLOAT_EQ(target.display.renderScale, 1.0f);
}

/// @brief 保存名のある列挙値は保存名の数が範囲になり、保存名のない列挙値 (viewMode) は調べない。
TEST(RenderSettingsSectionsTest, EnumRangeFollowsSavedNames)
{
    r::RenderSettings settings;
    EXPECT_TRUE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));

    settings.plan.pipeline = static_cast<r::RenderingPipeline>(4);
    EXPECT_FALSE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));
    settings.plan.pipeline = r::RenderingPipeline::DeferredPlus;
    EXPECT_TRUE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));

    settings.geometry.drawMode = static_cast<r::GeometryDrawMode>(4);
    EXPECT_FALSE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));
    settings.geometry.drawMode = r::GeometryDrawMode::GPU_INSTANCE_INDIRECT;

    settings.modeRequest.mode = static_cast<r::RenderMode>(3);
    EXPECT_FALSE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));
    settings.modeRequest.mode = r::RenderMode::PATH_TRACING;

    settings.graph.schedulePolicy = static_cast<r::RenderGraphSchedulePolicy>(2);
    EXPECT_FALSE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));
    settings.graph.schedulePolicy = r::RenderGraphSchedulePolicy::MinimizeLifetimes;

    settings.plan.viewMode = static_cast<r::ViewMode>(99);
    EXPECT_TRUE(r::AreSettingEnumsInRange(settings, r::SettingOwner::Asset));
}

/// @brief パイプラインの読み込み規則は、名前表の別名 (旧来の綴り) を受け付け、未知の名前では現在の値を保つ。
TEST(RenderSettingsSectionsTest, PipelineParseAcceptsLegacySpellingsAndKeepsFallback)
{
    EXPECT_EQ(r::ParseRenderingPipelineIndex("Deferred+", 0u), static_cast<std::size_t>(r::RenderingPipeline::DeferredPlus));
    EXPECT_EQ(r::ParseRenderingPipelineIndex("forward_plus", 0u), static_cast<std::size_t>(r::RenderingPipeline::ForwardPlus));
    EXPECT_EQ(r::ParseRenderingPipelineIndex("deferred", 0u), static_cast<std::size_t>(r::RenderingPipeline::Deferred));
    EXPECT_EQ(r::ParseRenderingPipelineIndex("unknown", 2u), 2u);
}

} // namespace fbzz::tests
