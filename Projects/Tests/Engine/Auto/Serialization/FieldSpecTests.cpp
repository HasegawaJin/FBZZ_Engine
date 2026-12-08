/// @file    FieldSpecTests.cpp
/// @brief   FieldSpec が Reflect() のフィールド順・保存キー・表示名・範囲・表示条件を、保存を変えずに宣言できることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using FieldSpecTest = testkit::EngineFixture;

/// @brief Inspector を模さず、各 Field 呼び出し時点のメタデータだけを記録するリフレクタ。
class RecordingReflector final : public scene::IReflector {
public:
    /// @brief 1 回の Field 呼び出しで見えたメタデータ。
    struct Entry {
        std::string key;      ///< 保存キー。
        std::string display;  ///< 表示名。宣言が無ければ保存キーと同じ。
        bool visible = true;  ///< Inspector に出すか。
        bool hasMin = false;  ///< 下限が宣言されているか。
        float min = 0.0f;     ///< 宣言された下限。
        bool hasMax = false;  ///< 上限が宣言されているか。
        float max = 0.0f;     ///< 宣言された上限。
        float step = 0.0f;    ///< 宣言されたドラッグ刻み。
        std::string unit;     ///< 宣言された単位の接尾辞。
        int decimals = -1;    ///< 宣言された小数桁数。
        bool color = false;   ///< 色として宣言されたか。
        bool gauge = false;   ///< FloatRange / IntRange 経由で呼ばれたか。
        bool slider = false;  ///< 素のスライダーとして宣言されたか。
        std::string format;   ///< Inspector が数値ウィジェットへ渡す printf 書式 (宣言が無ければ型ごとの既定)。
        std::string files;    ///< アセットパスとして宣言されたときの拡張子フィルター。
        std::string tooltip;  ///< 宣言された説明。
    };

    std::vector<Entry> entries;       ///< Field の呼び出し順。
    std::vector<std::string> notes;   ///< Note の文言の呼び出し順。
    std::vector<std::string> sections; ///< Section の見出しの呼び出し順。

    void Field(const char* name, float&) override { Record(name, false); }
    void Field(const char* name, int&) override { Record(name, false, true); }
    void Field(const char* name, bool&) override { Record(name, false); }
    void Field(const char* name, math::Vector2&) override { Record(name, false); }
    void Field(const char* name, math::Vector3&) override { Record(name, false); }
    void Field(const char* name, math::Vector4&) override { Record(name, false); }
    void Field(const char* name, std::string&) override { Record(name, false); }
    void Field(const char* name, math::Quaternion&) override { Record(name, false); }
    void FloatRange(const char* name, float&, float, float) override { Record(name, true); }
    void IntRange(const char* name, int&, int, int) override { Record(name, true, true); }
    void Enum(const char* name, int&, std::span<const char* const>) override { Record(name, false, true); }
    void Tooltip(const char* text) override
    {
        if (!entries.empty()) {
            entries.back().tooltip = text;
        }
    }
    void Section(const char* label) override { sections.emplace_back(label); }
    void Remark(const char* text) override { notes.emplace_back(text); }

    /// @brief 保存キーの並びだけを取り出す。
    std::vector<std::string> Keys() const
    {
        std::vector<std::string> keys;
        for (const Entry& entry : entries) {
            keys.push_back(entry.key);
        }
        return keys;
    }

    /// @brief 保存キーで記録を引く。無ければ nullptr。
    const Entry* Find(const std::string& key) const
    {
        for (const Entry& entry : entries) {
            if (entry.key == key) {
                return &entry;
            }
        }
        return nullptr;
    }

private:
    void Record(const char* name, bool gauge, bool isInt = false)
    {
        Entry entry;
        entry.key = PersistentKey(name);
        entry.display = DisplayName(entry.key.c_str());
        entry.visible = FieldVisible();
        entry.hasMin = HasFieldMin();
        entry.min = FieldMin();
        entry.hasMax = HasFieldMax();
        entry.max = FieldMax();
        entry.step = FieldStep();
        entry.unit = FieldUnit();
        entry.decimals = FieldDecimals();
        entry.tooltip = FieldTooltip();
        entry.color = CurrentFieldHint() == FieldHint::Color;
        entry.gauge = gauge;
        entry.slider = CurrentFieldHint() == FieldHint::Slider;
        entry.format = NumberFormat(isInt ? -1 : 3);
        entry.files = FileExtensions();
        entries.push_back(std::move(entry));
    }
};

/// @brief toml テーブルのキー集合を返す。
std::set<std::string> TableKeys(const toml::table& table)
{
    std::set<std::string> keys;
    for (const auto& [key, value] : table) {
        (void)value;
        keys.emplace(std::string(key.str()));
    }
    return keys;
}

} // namespace

/// @brief SkyRenderer の保存キーは、Inspector 用の宣言を足す前と同じ並びで宣言される。
TEST_F(FieldSpecTest, SkyRendererKeepsPersistentKeysAndOrder)
{
    scene::SkyRenderer sky;
    RecordingReflector recorder;
    sky.Reflect(recorder);
    const std::vector<std::string> expected = {
        "enabled", "rayleighScattering", "mieScattering", "skyScatterIntensity", "planetRadius",
        "atmosphereRadius", "mieG", "dayNightEnabled", "dayAltitude", "nightAltitude", "dayColor",
        "sunsetColor", "nightColor", "dayIntensity", "sunsetIntensity", "nightIntensity",
        "skyDayBrightness", "skySunsetBrightness", "skyNightBrightness", "cloudShadowStrength",
        "cloudShadowCoverage", "cloudShadowSize", "cloudShadowSpeed" };
    EXPECT_EQ(recorder.Keys(), expected);
}

/// @brief 表示名・範囲・単位・説明・色指定が、手書き Inspector と同じ値で宣言されている。
TEST_F(FieldSpecTest, SkyRendererDeclaresLabelsRangesUnitsAndTooltips)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = true;
    RecordingReflector recorder;
    sky.Reflect(recorder);

    const auto* altitude = recorder.Find("dayAltitude");
    ASSERT_NE(altitude, nullptr);
    EXPECT_EQ(altitude->display, "Day Altitude");
    EXPECT_TRUE(altitude->hasMin);
    EXPECT_TRUE(altitude->hasMax);
    EXPECT_FLOAT_EQ(altitude->min, 0.1f);
    EXPECT_FLOAT_EQ(altitude->max, 90.0f);
    EXPECT_FLOAT_EQ(altitude->step, 0.5f);
    EXPECT_EQ(altitude->decimals, 1);
    EXPECT_EQ(altitude->unit, "\xc2\xb0");
    EXPECT_FALSE(altitude->tooltip.empty());

    const auto* mieG = recorder.Find("mieG");
    ASSERT_NE(mieG, nullptr);
    EXPECT_TRUE(mieG->gauge);
    EXPECT_FLOAT_EQ(mieG->min, -0.99f);
    EXPECT_FLOAT_EQ(mieG->max, 0.99f);

    const auto* color = recorder.Find("sunsetColor");
    ASSERT_NE(color, nullptr);
    EXPECT_TRUE(color->color);
    EXPECT_EQ(color->display, "Sunset Color");

    const auto* shadowSize = recorder.Find("cloudShadowSize");
    ASSERT_NE(shadowSize, nullptr);
    EXPECT_EQ(shadowSize->unit, " m");
    EXPECT_EQ(shadowSize->decimals, 0);

    const std::vector<std::string> expectedSections = { "Atmosphere", "Day Night", "Cloud Shadow" };
    EXPECT_EQ(recorder.sections, expectedSections);
}

/// @brief 昼夜が無効の間、昼夜の項目は Inspector から隠れるが、Field は呼ばれ続けて保存される。
TEST_F(FieldSpecTest, VisibilityConditionHidesFieldsButStillReflectsThem)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = false;
    RecordingReflector recorder;
    sky.Reflect(recorder);

    const auto* altitude = recorder.Find("dayAltitude");
    ASSERT_NE(altitude, nullptr);
    EXPECT_FALSE(altitude->visible);
    const auto* toggle = recorder.Find("dayNightEnabled");
    ASSERT_NE(toggle, nullptr);
    EXPECT_TRUE(toggle->visible);
    EXPECT_TRUE(recorder.notes.empty());

    sky.dayNightEnabled = true;
    RecordingReflector enabled;
    sky.Reflect(enabled);
    ASSERT_NE(enabled.Find("dayAltitude"), nullptr);
    EXPECT_TRUE(enabled.Find("dayAltitude")->visible);
    EXPECT_EQ(enabled.notes.size(), 1u);
}

/// @brief SunMoonRenderer は表示名だけを足し、保存キーの並びと Inspector に出さない項目を保つ。
TEST_F(FieldSpecTest, SunMoonRendererLabelsFollowOldHandWrittenInspector)
{
    scene::SunMoonRenderer sunMoon;
    RecordingReflector recorder;
    sunMoon.Reflect(recorder);
    const std::vector<std::string> expected = {
        "enabled", "sunEnabled", "sunDiskIntensity", "moonEnabled", "moonSize", "moonBrightness",
        "moonColor", "starBrightness" };
    EXPECT_EQ(recorder.Keys(), expected);
    EXPECT_EQ(recorder.Find("sunDiskIntensity")->display, "Sun Disk Intensity");
    EXPECT_FALSE(recorder.Find("moonSize")->visible);
    EXPECT_FALSE(recorder.Find("starBrightness")->visible);
    EXPECT_TRUE(recorder.Find("moonColor")->color);
}

/// @brief VolumetricCloud の保存キーの集合は変わらず、Detail Size の上限は現在の Cloud Size に追従する。
TEST_F(FieldSpecTest, VolumetricCloudKeepsKeySetAndTracksDependentRange)
{
    scene::VolumetricCloudComponent cloud;
    cloud.cloudSize = 1234.0f;
    RecordingReflector recorder;
    cloud.Reflect(recorder);
    const std::set<std::string> expected = {
        "enabled", "bottomHeight", "thickness", "coverage", "density", "cloudSize", "detailSize",
        "detailStrength", "weatherSize", "weatherAmount", "bottomSoftness", "topSoftness",
        "evolutionSpeed", "windSpeed", "windDirection", "windResponse", "lightAbsorption", "extinction",
        "sunIntensity", "ambientStrength", "ambientGradient", "silverLining", "multiScatter",
        "powderStrength", "anisotropy", "lightShaftStrength", "albedo", "sunTint", "ambientTint",
        "minDistance", "fadeDistance", "horizonFade", "maxDistance", "stepCount", "lightStepCount",
        "halfResolution" };
    const auto keys = recorder.Keys();
    EXPECT_EQ(std::set<std::string>(keys.begin(), keys.end()), expected);
    EXPECT_EQ(keys.size(), expected.size());

    const auto* detail = recorder.Find("detailSize");
    ASSERT_NE(detail, nullptr);
    EXPECT_FLOAT_EQ(detail->max, 1234.0f);
    EXPECT_FALSE(recorder.Find("windResponse")->visible);
}

/// @brief NavMeshModifier の Area Type は Walkable のときだけ見え、mode は整数のまま保存される。
TEST_F(FieldSpecTest, NavMeshModifierShowsAreaTypeOnlyWhenWalkable)
{
    scene::NavMeshModifierComponent modifier;
    modifier.mode = scene::NavMeshModifierMode::NotWalkable;
    RecordingReflector notWalkable;
    modifier.Reflect(notWalkable);
    const std::vector<std::string> expected = { "enabled", "mode", "areaType" };
    EXPECT_EQ(notWalkable.Keys(), expected);
    EXPECT_FALSE(notWalkable.Find("areaType")->visible);
    EXPECT_EQ(notWalkable.notes.size(), 1u);

    modifier.mode = scene::NavMeshModifierMode::Walkable;
    RecordingReflector walkable;
    modifier.Reflect(walkable);
    EXPECT_TRUE(walkable.Find("areaType")->visible);
    EXPECT_FLOAT_EQ(walkable.Find("areaType")->max, 31.0f);
    EXPECT_EQ(walkable.notes.size(), 2u);
}

/// @brief 宣言を足しても TOML の保存キーは変わらず、読み戻した値が一致する。
TEST_F(FieldSpecTest, TomlRoundTripKeepsValuesAndKeys)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = true;
    sky.dayAltitude = 33.0f;
    sky.cloudShadowSize = 77.0f;

    toml::table table;
    util::TomlWriteReflector writer(table);
    sky.Reflect(writer);

    RecordingReflector recorder;
    scene::SkyRenderer probe;
    probe.Reflect(recorder);
    const auto keys = recorder.Keys();
    EXPECT_EQ(TableKeys(table), std::set<std::string>(keys.begin(), keys.end()));

    scene::SkyRenderer loaded;
    util::TomlReadReflector reader(table);
    loaded.Reflect(reader);
    EXPECT_TRUE(loaded.dayNightEnabled);
    EXPECT_FLOAT_EQ(loaded.dayAltitude, 33.0f);
    EXPECT_FLOAT_EQ(loaded.cloudShadowSize, 77.0f);
}

/// @brief SpecField は gauge 指定のときだけ FloatRange / IntRange を呼び、保存キーを表示名で置き換えない。
TEST_F(FieldSpecTest, SpecFieldChoosesRangeWidgetOnlyForGauge)
{
    float value = 0.5f;
    int count = 3;
    RecordingReflector recorder;
    scene::SpecField(recorder, "ratio", value, scene::FieldSpec{}.Label("Ratio").Gauge(0.0f, 1.0f));
    scene::SpecField(recorder, "plain", value, scene::FieldSpec{}.Label("Plain").Range(0.0f, 1.0f));
    scene::SpecField(recorder, "count", count, scene::FieldSpec{}.Gauge(1.0f, 8.0f));
    ASSERT_EQ(recorder.entries.size(), 3u);
    EXPECT_TRUE(recorder.entries[0].gauge);
    EXPECT_FALSE(recorder.entries[1].gauge);
    EXPECT_TRUE(recorder.entries[2].gauge);
    EXPECT_EQ(recorder.entries[0].key, "ratio");
    EXPECT_EQ(recorder.entries[0].display, "Ratio");
    EXPECT_EQ(recorder.entries[2].display, "count");
}

/// @brief 書式は「完全指定 > 桁数 + 単位」の順で選ばれ、単位に含まれる '%' は無害化される。
TEST_F(FieldSpecTest, NumberFormatPrefersFullFormatThenDecimalsAndUnit)
{
    float value = 1.0f;
    RecordingReflector recorder;
    scene::SpecField(recorder, "plain", value, scene::FieldSpec{});
    scene::SpecField(recorder, "decimals", value, scene::FieldSpec{}.Decimals(1).Unit("\xc2\xb0"));
    scene::SpecField(recorder, "full", value, scene::FieldSpec{}.Decimals(1).Unit(" m").Format("-%.2f deg"));
    scene::SpecField(recorder, "percent", value, scene::FieldSpec{}.Decimals(0).Unit("%"));
    ASSERT_EQ(recorder.entries.size(), 4u);
    EXPECT_EQ(recorder.entries[0].format, "%.3f");
    EXPECT_EQ(recorder.entries[1].format, "%.1f\xc2\xb0");
    EXPECT_EQ(recorder.entries[2].format, "-%.2f deg");
    EXPECT_EQ(recorder.entries[3].format, "%.0f%%");
}

/// @brief ImGui へ渡す書式は、数値 1 つ以下を表示する形だけを安全とみなす。
TEST_F(FieldSpecTest, SafeNumberFormatAcceptsAtMostOneNumericConversion)
{
    EXPECT_TRUE(scene::IsSafeNumberFormat("%.3f"));
    EXPECT_TRUE(scene::IsSafeNumberFormat("%d (bake mips - 1)"));
    EXPECT_TRUE(scene::IsSafeNumberFormat("-%.1f\xc2\xb0"));
    EXPECT_TRUE(scene::IsSafeNumberFormat("%.0f%%"));
    EXPECT_TRUE(scene::IsSafeNumberFormat("Permanent"));
    EXPECT_FALSE(scene::IsSafeNumberFormat("%s"));
    EXPECT_FALSE(scene::IsSafeNumberFormat("%n"));
    EXPECT_FALSE(scene::IsSafeNumberFormat("%f %f"));
    EXPECT_FALSE(scene::IsSafeNumberFormat("%"));
}

/// @brief 旧手書き Inspector の "-%.1f°" を、Night Altitude が同じ書式のまま宣言している。
TEST_F(FieldSpecTest, NightAltitudeKeepsLeadingMinusInItsFormat)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = true;
    RecordingReflector recorder;
    sky.Reflect(recorder);
    EXPECT_EQ(recorder.Find("nightAltitude")->format, "-%.1f\xc2\xb0");
    EXPECT_EQ(recorder.Find("dayAltitude")->format, "%.1f\xc2\xb0");
    EXPECT_TRUE(scene::IsSafeNumberFormat(recorder.Find("nightAltitude")->format));
}

/// @brief ベクトルの範囲は成分ごとに同じ値で宣言される (Wind Direction は ±1、Rayleigh は 0〜1)。
TEST_F(FieldSpecTest, VectorFieldsDeclareRangeForEveryComponent)
{
    scene::VolumetricCloudComponent cloud;
    scene::SkyRenderer sky;
    scene::ReflectionProbeComponent probe;
    RecordingReflector cloudRecorder;
    RecordingReflector skyRecorder;
    RecordingReflector probeRecorder;
    cloud.Reflect(cloudRecorder);
    sky.Reflect(skyRecorder);
    probe.Reflect(probeRecorder);

    const auto* wind = cloudRecorder.Find("windDirection");
    ASSERT_NE(wind, nullptr);
    EXPECT_TRUE(wind->hasMin);
    EXPECT_TRUE(wind->hasMax);
    EXPECT_FLOAT_EQ(wind->min, -1.0f);
    EXPECT_FLOAT_EQ(wind->max, 1.0f);
    EXPECT_FLOAT_EQ(wind->step, 0.01f);

    const auto* rayleigh = skyRecorder.Find("rayleighScattering");
    ASSERT_NE(rayleigh, nullptr);
    EXPECT_FLOAT_EQ(rayleigh->min, 0.0f);
    EXPECT_FLOAT_EQ(rayleigh->max, 1.0f);
    EXPECT_FLOAT_EQ(rayleigh->step, 0.0001f);

    const auto* extents = probeRecorder.Find("boxExtents");
    ASSERT_NE(extents, nullptr);
    EXPECT_FLOAT_EQ(extents->min, 0.0f);
    EXPECT_FLOAT_EQ(extents->max, 1000.0f);
    EXPECT_FLOAT_EQ(extents->step, 0.05f);
}

/// @brief ゲージの桁数と素のスライダーの指定が、旧手書き Inspector の RangeField / SliderInt と同じ値になる。
TEST_F(FieldSpecTest, GaugeFormatsAndSlidersMatchOldInspector)
{
    scene::VolumetricCloudComponent cloud;
    RecordingReflector recorder;
    cloud.Reflect(recorder);

    // 旧コードが "%.2f" を渡していたゲージ。
    for (const char* key : { "weatherAmount", "detailStrength", "bottomSoftness", "topSoftness", "ambientGradient",
                             "multiScatter", "powderStrength", "anisotropy", "horizonFade", "lightShaftStrength" }) {
        const auto* entry = recorder.Find(key);
        ASSERT_NE(entry, nullptr) << key;
        EXPECT_TRUE(entry->gauge) << key;
        EXPECT_EQ(entry->format, "%.2f") << key;
    }
    // 旧コードが書式を渡さなかったゲージは既定の "%.3f"。
    EXPECT_TRUE(recorder.Find("coverage")->gauge);
    EXPECT_EQ(recorder.Find("coverage")->format, "%.3f");

    // 旧コードが property::SliderInt を使っていた 2 項目は、塗りつぶしゲージではなく素のスライダー。
    for (const char* key : { "stepCount", "lightStepCount" }) {
        const auto* entry = recorder.Find(key);
        ASSERT_NE(entry, nullptr) << key;
        EXPECT_TRUE(entry->slider) << key;
        EXPECT_EQ(entry->format, "%d") << key;
    }
    EXPECT_FLOAT_EQ(recorder.Find("stepCount")->min, 8.0f);
    EXPECT_FLOAT_EQ(recorder.Find("stepCount")->max, 96.0f);
    EXPECT_FLOAT_EQ(recorder.Find("lightStepCount")->max, 8.0f);

    // 単位つきのドラッグ入力。
    EXPECT_EQ(recorder.Find("cloudSize")->format, "%.0f m");
    EXPECT_EQ(recorder.Find("extinction")->format, "%.4f");
}

/// @brief SpecField は書式・素のスライダー・アセット拡張子・説明を、保存キーを変えずに次のフィールドへ渡す。
TEST_F(FieldSpecTest, SpecFieldForwardsFormatSliderFilesAndTooltip)
{
    int count = 4;
    std::string path;
    RecordingReflector recorder;
    scene::SpecField(recorder, "mips", count,
                     scene::FieldSpec{}.Slider(1.0f, 8.0f).Format("%d (bake mips - 1)").Tip("hint"));
    scene::SpecField(recorder, "cube", path, scene::FieldSpec{}.Files(".dds,.hdr"));
    ASSERT_EQ(recorder.entries.size(), 2u);
    EXPECT_TRUE(recorder.entries[0].gauge);
    EXPECT_TRUE(recorder.entries[0].slider);
    EXPECT_EQ(recorder.entries[0].format, "%d (bake mips - 1)");
    EXPECT_EQ(recorder.entries[0].tooltip, "hint");
    EXPECT_EQ(recorder.entries[1].files, ".dds,.hdr");
    EXPECT_EQ(recorder.entries[1].key, "cube");
}

/// @brief 物理・エフェクト・環境の Component も、宣言を足す前と同じ保存キーの並びを保つ。
TEST_F(FieldSpecTest, ConvertedComponentsKeepPersistentKeyOrder)
{
    const auto keysOf = [](auto& component) {
        RecordingReflector recorder;
        component.Reflect(recorder);
        return recorder.Keys();
    };

    scene::VolumeComponent volume;
    const std::vector<std::string> volumeKeys = {
        "type", "enabled", "gravity", "magneticField", "swirlStrength", "inwardStrength", "liftStrength",
        "explosionImpulse", "timeScale", "duration", "elapsed" };
    EXPECT_EQ(keysOf(volume), volumeKeys);

    scene::CharacterControllerComponent controller;
    const std::vector<std::string> controllerKeys = {
        "enabled", "groundingMode", "jumpMinAirTime", "fallVelThreshold", "groundVelThreshold",
        "ledgeFallThreshold", "minGroundNormalY", "groundContactGrace", "jumpGroundIgnoreTime",
        "groundedVelSnap", "intentionalJumpMaxTime", "isGrounded" };
    EXPECT_EQ(keysOf(controller), controllerKeys);

    scene::BoxColliderComponent box;
    const std::vector<std::string> boxKeys = {
        "enabled", "center", "isTrigger", "attachToParentBody", "physicsMaterial", "restitution",
        "staticFriction", "dynamicFriction", "density", "restitutionCombine", "frictionCombine", "size" };
    EXPECT_EQ(keysOf(box), boxKeys);

    scene::MeshTrailComponent trail;
    const std::vector<std::string> trailKeys = {
        "enabled", "duration", "sampleInterval", "minVertexDist", "maxSamples", "colorStart", "colorEnd",
        "doubleSided", "clearOnDisable", "materialPath" };
    EXPECT_EQ(keysOf(trail), trailKeys);

    scene::EnvironmentLightComponent environmentLight;
    const std::vector<std::string> lightKeys = {
        "enabled", "source", "irradiancePath", "prefilterPath", "intensity", "diffuseScale", "specularScale",
        "maxMipLevel", "rawEnvironmentPath", "rotationY" };
    EXPECT_EQ(keysOf(environmentLight), lightKeys);

    scene::ReflectionProbeComponent probe;
    const std::vector<std::string> probeKeys = {
        "enabled", "cubemapPath", "captureMode", "captureResolution", "surfaceHeight", "surfaceVerticalFov",
        "surfaceAspect", "excludeParentHierarchy", "updateInterval", "influenceRadius", "intensity",
        "boxInfluence", "boxExtents" };
    EXPECT_EQ(keysOf(probe), probeKeys);
}

/// @brief 共有 .physmat を参照している間、インラインの物性値は Inspector から隠れるが保存からは消えない。
TEST_F(FieldSpecTest, ColliderHidesInlineMaterialOnlyWhileSharedAssetIsLinked)
{
    scene::BoxColliderComponent box;
    RecordingReflector inlineValues;
    box.Reflect(inlineValues);
    EXPECT_TRUE(inlineValues.Find("restitution")->visible);
    EXPECT_FALSE(inlineValues.Find("attachToParentBody")->visible);
    EXPECT_EQ(inlineValues.Find("physicsMaterial")->files, ".physmat");

    box.physicsMaterialPath = "Assets/Physics/Ice.physmat";
    RecordingReflector shared;
    box.Reflect(shared);
    ASSERT_NE(shared.Find("restitution"), nullptr);
    EXPECT_FALSE(shared.Find("restitution")->visible);
    EXPECT_FALSE(shared.Find("density")->visible);
    EXPECT_TRUE(shared.Find("center")->visible);
}

} // namespace fbzz::tests
