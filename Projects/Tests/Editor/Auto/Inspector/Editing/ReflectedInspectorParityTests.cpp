/// @file    ReflectedInspectorParityTests.cpp
/// @brief   Reflect() の宣言から作る Inspector の項目 (並び・表示名・範囲・刻み・書式) が、旧手書き Inspector と同じことを ImGui なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note JsonCatalogReflector は Inspector (ImGuiReflector) と同じ宣言を読み、AI バスへ項目の表を返す。ここではその表を、旧手書きコードの引数 (git の HEAD にあった DragFloat / RangeField / SliderInt の呼び出し) から書き起こした期待値と突き合わせる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include "Panels/Inspector/InspectorCommon.hpp"
#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using ReflectedInspectorParityTest = testkit::EngineFixture;
using editor::ai::JsonValue;

/// @brief 旧手書き Inspector 1 行ぶんの見た目。
struct ExpectedRow {
    const char* key;      ///< 保存キー。
    const char* label;    ///< 旧コードが渡した表示名。
    const char* kind;     ///< plain (ドラッグ・チェックボックスなど) / gauge (塗りつぶしゲージ) / slider (素のスライダー) / color / enum。
    bool ranged;          ///< 範囲を持つか。
    double min;           ///< 旧コードの下限。
    double max;           ///< 旧コードの上限。
    double step;          ///< 旧コードのドラッグ刻み。0 は刻みの指定なし。
    const char* format;   ///< 旧コードの書式。nullptr は型ごとの既定 (float は "%.3f"、int は "%d")。
};

ExpectedRow Ranged(const char* key, const char* label, const char* kind, double min, double max, double step,
                   const char* format = nullptr)
{
    return { key, label, kind, true, min, max, step, format };
}

ExpectedRow Plain(const char* key, const char* label, const char* kind = "plain", double step = 0.0,
                  const char* format = nullptr)
{
    return { key, label, kind, false, 0.0, 0.0, step, format };
}

/// @brief 項目の表の中で、Inspector に出るもの (visible) の保存キーを宣言順に返す。
/// @param[in] skipped 呼び出し側が自分で描く保存キー。enabled は Component のヘッダーが描くので常に除く。
std::vector<std::string> VisibleKeys(const JsonValue& catalog, const std::vector<std::string>& skipped)
{
    std::vector<std::string> keys;
    for (const JsonValue& field : catalog.AsArray()) {
        const std::string key = field.Find("name")->AsString();
        const JsonValue* visible = field.Find("visible");
        if (key == "enabled" || (visible != nullptr && !visible->AsBool(true))) {
            continue;
        }
        bool isSkipped = false;
        for (const std::string& skip : skipped) {
            isSkipped = isSkipped || skip == key;
        }
        if (!isSkipped) {
            keys.push_back(key);
        }
    }
    return keys;
}

const JsonValue* FindField(const JsonValue& catalog, const std::string& key)
{
    for (const JsonValue& field : catalog.AsArray()) {
        if (field.Find("name")->AsString() == key) {
            return &field;
        }
    }
    return nullptr;
}

/// @brief 1 行ぶんの表示名・範囲・刻み・書式・ウィジェットの種類が期待値と一致することを確かめる。
void ExpectRow(const JsonValue& catalog, const ExpectedRow& row)
{
    SCOPED_TRACE(row.key);
    const JsonValue* field = FindField(catalog, row.key);
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->Find("displayName")->AsString(), row.label);

    const std::string type = field->Find("type")->AsString();
    const JsonValue* widget = field->Find("widget");
    const JsonValue* range = field->Find("range");
    std::string kind = "plain";
    if (field->Find("enumLabels") != nullptr) {
        kind = "enum";
    } else if (widget != nullptr && widget->AsString() == "slider") {
        kind = "slider";
    } else if (widget != nullptr && widget->AsString() == "color") {
        kind = "color";
    } else if (range != nullptr) {
        kind = "gauge";
    }
    EXPECT_EQ(kind, row.kind);

    if (row.ranged) {
        double min = 0.0;
        double max = 0.0;
        if (range != nullptr) {
            min = range->Find("min")->AsNumber();
            max = range->Find("max")->AsNumber();
        } else {
            ASSERT_NE(field->Find("minimum"), nullptr);
            ASSERT_NE(field->Find("maximum"), nullptr);
            min = field->Find("minimum")->AsNumber();
            max = field->Find("maximum")->AsNumber();
        }
        EXPECT_NEAR(min, row.min, 1e-4);
        EXPECT_NEAR(max, row.max, 1e-4);
    }
    const JsonValue* step = field->Find("step");
    EXPECT_NEAR(step != nullptr ? step->AsNumber() : 0.0, row.step, 1e-6);

    const bool numeric = type == "float" || type == "int" || type == "vector2" || type == "vector3" || type == "vector4";
    if (numeric && std::string(row.kind) != "color" && std::string(row.kind) != "enum") {
        const JsonValue* format = field->Find("format");
        std::string expected = type == "int" ? "%d" : "%.3f";
        if (row.format != nullptr) {
            expected = row.format;
        }
        EXPECT_EQ(format != nullptr ? format->AsString() : expected, expected);
    }
}

/// @brief 並びと各行を、旧手書き Inspector の期待値と照合する。
void ExpectParity(const JsonValue& catalog, const std::vector<ExpectedRow>& rows, const std::vector<std::string>& skipped = {})
{
    std::vector<std::string> expectedKeys;
    for (const ExpectedRow& row : rows) {
        expectedKeys.emplace_back(row.key);
    }
    EXPECT_EQ(VisibleKeys(catalog, skipped), expectedKeys);
    for (const ExpectedRow& row : rows) {
        ExpectRow(catalog, row);
    }
}

template<typename Component>
JsonValue CatalogOf(Component& component)
{
    editor::ai::JsonCatalogReflector catalog;
    component.Reflect(catalog);
    return catalog.Result();
}

} // namespace

/// @brief Sky Renderer: 昼夜が有効なとき、旧 Inspector の全行が同じ並び・範囲・書式で出る。Night Altitude は先頭に "-" を持つ。
TEST_F(ReflectedInspectorParityTest, SkyRendererMatchesOldHandWrittenRows)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = true;
    const JsonValue catalog = CatalogOf(sky);
    ExpectParity(catalog, {
        Ranged("rayleighScattering", "Rayleigh", "plain", 0.0, 1.0, 0.0001),
        Ranged("mieScattering", "Mie Scattering", "plain", 0.0, 1.0, 0.0001),
        Ranged("skyScatterIntensity", "Sky Scatter Intensity", "plain", 0.0, 1000.0, 0.1),
        Ranged("planetRadius", "Planet Radius", "plain", 1.0, 100000.0, 1.0),
        Ranged("atmosphereRadius", "Atmosphere Radius", "plain", 1.0, 100000.0, 1.0),
        Ranged("mieG", "Mie G", "gauge", -0.99, 0.99, 0.0),
        Plain("dayNightEnabled", "Day Night Enabled"),
        Ranged("dayAltitude", "Day Altitude", "plain", 0.1, 90.0, 0.5, "%.1f\xc2\xb0"),
        Ranged("nightAltitude", "Night Altitude", "plain", 0.1, 90.0, 0.5, "-%.1f\xc2\xb0"),
        Plain("dayColor", "Day Color", "color"),
        Plain("sunsetColor", "Sunset Color", "color"),
        Plain("nightColor", "Night Color", "color"),
        Ranged("dayIntensity", "Day Intensity", "plain", 0.0, 20.0, 0.01),
        Ranged("sunsetIntensity", "Sunset Intensity", "plain", 0.0, 20.0, 0.01),
        Ranged("nightIntensity", "Night Intensity", "plain", 0.0, 5.0, 0.01),
        Ranged("skyDayBrightness", "Sky Day Brightness", "plain", 0.0, 20.0, 0.01),
        Ranged("skySunsetBrightness", "Sky Sunset Brightness", "plain", 0.0, 20.0, 0.01),
        Ranged("skyNightBrightness", "Sky Night Brightness", "plain", 0.0, 5.0, 0.01),
        Ranged("cloudShadowStrength", "Cloud Shadow Strength", "gauge", 0.0, 1.0, 0.0),
        Ranged("cloudShadowCoverage", "Cloud Shadow Coverage", "gauge", 0.0, 1.0, 0.0),
        Ranged("cloudShadowSize", "Cloud Shadow Size", "plain", 1.0, 10000.0, 1.0, "%.0f m"),
        Ranged("cloudShadowSpeed", "Cloud Shadow Speed", "plain", 0.0, 10.0, 0.01),
    });
}

/// @brief Sky Renderer: 昼夜が無効なら、昼夜の項目は旧 Inspector と同じく出ない。
TEST_F(ReflectedInspectorParityTest, SkyRendererHidesDayNightRowsWhenDisabled)
{
    scene::SkyRenderer sky;
    sky.dayNightEnabled = false;
    const std::vector<std::string> keys = VisibleKeys(CatalogOf(sky), {});
    const std::vector<std::string> expected = {
        "rayleighScattering", "mieScattering", "skyScatterIntensity", "planetRadius", "atmosphereRadius", "mieG",
        "dayNightEnabled", "cloudShadowStrength", "cloudShadowCoverage", "cloudShadowSize", "cloudShadowSpeed" };
    EXPECT_EQ(keys, expected);
}

/// @brief Sun Moon Renderer: 太陽と月が有効なとき、星の輝度を除く全行が旧 Inspector と同じ。
TEST_F(ReflectedInspectorParityTest, SunMoonRendererMatchesOldHandWrittenRows)
{
    scene::SunMoonRenderer sunMoon;
    sunMoon.sunEnabled = true;
    sunMoon.moonEnabled = true;
    ExpectParity(CatalogOf(sunMoon), {
        Plain("sunEnabled", "Sun Enabled"),
        Ranged("sunDiskIntensity", "Sun Disk Intensity", "plain", 0.0, 1000.0, 0.1),
        Plain("moonEnabled", "Moon Enabled"),
        Ranged("moonSize", "Moon Size", "plain", 0.0, 10.0, 0.01),
        Ranged("moonBrightness", "Moon Brightness", "plain", 0.0, 10.0, 0.01),
        Plain("moonColor", "Moon Color", "color"),
    });
}

/// @brief Volumetric Cloud: ゲージの桁数・素のスライダー・単位つきのドラッグ・ベクトルの範囲が旧 Inspector と同じ。
TEST_F(ReflectedInspectorParityTest, VolumetricCloudMatchesOldHandWrittenRows)
{
    scene::VolumetricCloudComponent cloud;
    const double cloudSize = cloud.cloudSize;
    const double maxDistance = cloud.maxDistance;
    ExpectParity(CatalogOf(cloud), {
        Ranged("bottomHeight", "Bottom Height", "plain", -10000.0, 10000.0, 5.0),
        Ranged("thickness", "Thickness", "plain", 1.0, 5000.0, 5.0),
        Ranged("coverage", "Coverage", "gauge", 0.0, 1.0, 0.0),
        Ranged("density", "Density", "plain", 0.0, 8.0, 0.01),
        Ranged("cloudSize", "Cloud Size", "plain", 50.0, 100000.0, 5.0, "%.0f m"),
        Ranged("weatherSize", "Weather Size", "plain", 100.0, 1000000.0, 25.0, "%.0f m"),
        Ranged("weatherAmount", "Weather Amount", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("detailSize", "Detail Size", "plain", 1.0, cloudSize, 1.0, "%.0f m"),
        Ranged("detailStrength", "Detail Strength", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("bottomSoftness", "Bottom Softness", "gauge", 0.01, 0.9, 0.0, "%.2f"),
        Ranged("topSoftness", "Top Softness", "gauge", 0.01, 0.9, 0.0, "%.2f"),
        Ranged("evolutionSpeed", "Evolution Speed", "plain", 0.0, 20.0, 0.05),
        Ranged("windSpeed", "Wind Speed", "plain", 0.0, 300.0, 0.5),
        Ranged("windDirection", "Wind Direction", "plain", -1.0, 1.0, 0.01),
        Ranged("sunIntensity", "Sun Intensity", "plain", 0.0, 20.0, 0.05),
        Ranged("extinction", "Extinction", "plain", 0.001, 0.5, 0.001, "%.4f"),
        Ranged("lightAbsorption", "Light Absorption", "plain", 0.0, 8.0, 0.01),
        Ranged("ambientStrength", "Ambient Strength", "plain", 0.0, 4.0, 0.01),
        Ranged("ambientGradient", "Ambient Gradient", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("multiScatter", "Multi Scatter", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("powderStrength", "Powder Strength", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("anisotropy", "Anisotropy", "gauge", 0.0, 0.95, 0.0, "%.2f"),
        Ranged("silverLining", "Silver Lining", "plain", 0.0, 4.0, 0.01),
        Plain("albedo", "Albedo", "color"),
        Plain("sunTint", "Sun Tint", "color"),
        Plain("ambientTint", "Ambient Tint", "color"),
        Ranged("minDistance", "Min Distance", "plain", 0.0, maxDistance, 1.0, "%.0f m"),
        Ranged("fadeDistance", "Fade Distance", "plain", 1.0, 5000.0, 1.0, "%.0f m"),
        Ranged("horizonFade", "Horizon Fade", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("maxDistance", "Max Distance", "plain", 100.0, 50000.0, 50.0, "%.0f m"),
        Ranged("lightShaftStrength", "Light Shaft Strength", "gauge", 0.0, 1.0, 0.0, "%.2f"),
        Ranged("stepCount", "Step Count", "slider", 8.0, 96.0, 0.0),
        Ranged("lightStepCount", "Light Step Count", "slider", 1.0, 8.0, 0.0),
        Plain("halfResolution", "Half Resolution"),
    });
}

/// @brief NavMesh Modifier: Mode のコンボ、Walkable のときだけ出る Area Type (0〜31) が旧 Inspector と同じ。
TEST_F(ReflectedInspectorParityTest, NavMeshModifierMatchesOldHandWrittenRows)
{
    scene::NavMeshModifierComponent modifier;
    modifier.mode = scene::NavMeshModifierMode::NotWalkable;
    const std::vector<std::string> notWalkable = { "mode" };
    EXPECT_EQ(VisibleKeys(CatalogOf(modifier), {}), notWalkable);

    modifier.mode = scene::NavMeshModifierMode::Walkable;
    const JsonValue catalog = CatalogOf(modifier);
    ExpectParity(catalog, {
        Plain("mode", "Mode", "enum"),
        Ranged("areaType", "Area Type", "plain", 0.0, 31.0, 0.0),
    });
    const JsonValue* labels = FindField(catalog, "mode")->Find("enumLabels");
    ASSERT_NE(labels, nullptr);
    ASSERT_EQ(labels->AsArray().size(), 2u);
    EXPECT_EQ(labels->AsArray()[0].AsString(), "Not Walkable");
    EXPECT_EQ(labels->AsArray()[1].AsString(), "Walkable");
}

/// @brief Volume: Type 以外の行 (Gravity から Duration) が旧 Inspector と同じ刻み・範囲で出る。経過時間は出ない。
TEST_F(ReflectedInspectorParityTest, VolumeMatchesOldHandWrittenRows)
{
    scene::VolumeComponent volume;
    ExpectParity(CatalogOf(volume), {
        Plain("gravity", "Gravity", "plain", 0.05),
        Plain("magneticField", "Magnetic Field", "plain", 0.05),
        Ranged("swirlStrength", "Swirl", "plain", 0.0, 1000.0, 0.05),
        Ranged("inwardStrength", "Inward", "plain", 0.0, 1000.0, 0.05),
        Ranged("liftStrength", "Lift", "plain", 0.0, 1000.0, 0.05),
        Ranged("explosionImpulse", "Explosion Impulse", "plain", 0.0, 1000.0, 0.05),
        Ranged("timeScale", "Time Scale", "plain", 0.0, 10.0, 0.01),
        Ranged("duration", "Duration", "plain", -1.0, 1000.0, 0.05),
    }, { "type" });
}

/// @brief Character Controller: 数値の 9 行が旧 Inspector と同じ刻み・範囲で出る。Grounding Mode は setter を通すため Inspector が自分で描く。
TEST_F(ReflectedInspectorParityTest, CharacterControllerMatchesOldHandWrittenRows)
{
    scene::CharacterControllerComponent controller;
    ExpectParity(CatalogOf(controller), {
        Ranged("jumpMinAirTime", "Jump Min Air Time", "plain", 0.0, 2.0, 0.01),
        Ranged("fallVelThreshold", "Fall Vel Threshold", "plain", -50.0, 0.0, 0.1),
        Ranged("groundVelThreshold", "Ground Vel Threshold", "plain", 0.0, 5.0, 0.01),
        Ranged("ledgeFallThreshold", "Ledge Fall Threshold", "plain", -50.0, 0.0, 0.1),
        Ranged("minGroundNormalY", "Min Ground Normal Y", "plain", 0.0, 1.0, 0.01),
        Ranged("groundContactGrace", "Ground Contact Grace", "plain", 0.0, 1.0, 0.01),
        Ranged("jumpGroundIgnoreTime", "Jump Ground Ignore Time", "plain", 0.0, 1.0, 0.01),
        Ranged("groundedVelSnap", "Grounded Vel Snap", "plain", 0.0, 5.0, 0.01),
        Ranged("intentionalJumpMaxTime", "Intentional Jump MaxTime", "plain", 0.0, 5.0, 0.05),
    }, { "groundingMode" });
}

/// @brief Box Collider: 共有アセットが無いとき、共通項目 + インラインの物性 + Size が旧 Inspector の並びと範囲で出る。
TEST_F(ReflectedInspectorParityTest, BoxColliderMatchesOldHandWrittenRows)
{
    scene::BoxColliderComponent box;
    ExpectParity(CatalogOf(box), {
        Ranged("center", "Center", "plain", -1000.0, 1000.0, 0.01),
        Plain("isTrigger", "Is Trigger"),
        Plain("physicsMaterial", "Physics Material"),
        Ranged("restitution", "Restitution", "plain", 0.0, 1.0, 0.01),
        Ranged("staticFriction", "Static Friction", "plain", 0.0, 10.0, 0.01),
        Ranged("dynamicFriction", "Dynamic Friction", "plain", 0.0, 10.0, 0.01),
        Ranged("density", "Density", "plain", 0.0, 100000.0, 0.01),
        Ranged("size", "Size", "plain", 0.001, 1000.0, 0.01),
    });
}

/// @brief Mesh Trail: 材質パス以外の行が旧 Inspector と同じ。除外メッシュの一覧は旧 Inspector に無いので出ない。
TEST_F(ReflectedInspectorParityTest, MeshTrailMatchesOldHandWrittenRows)
{
    scene::MeshTrailComponent trail;
    ExpectParity(CatalogOf(trail), {
        Ranged("duration", "Duration", "plain", 0.01, 30.0, 0.01),
        Ranged("sampleInterval", "Sample Interval", "plain", 0.0, 1.0, 0.001),
        Ranged("minVertexDist", "Min Vertex Dist", "plain", 0.0, 10.0, 0.001),
        Ranged("maxSamples", "Max Samples", "plain", 1.0, 128.0, 0.0),
        Plain("colorStart", "Color Start", "color"),
        Plain("colorEnd", "Color End", "color"),
        Plain("doubleSided", "Double Sided"),
        Plain("clearOnDisable", "Clear On Disable"),
    }, { "materialPath" });
}

/// @brief Environment Light: 強度の節 (Max Mip Level は素のスライダーと独自書式) が旧 Inspector と同じ。
TEST_F(ReflectedInspectorParityTest, EnvironmentLightMatchesOldHandWrittenRows)
{
    scene::EnvironmentLightComponent light;
    ExpectParity(CatalogOf(light), {
        Ranged("intensity", "Overall Intensity", "plain", 0.0, 10.0, 0.01),
        Ranged("diffuseScale", "Diffuse Scale", "plain", 0.0, 4.0, 0.01),
        Ranged("specularScale", "Specular Scale", "plain", 0.0, 4.0, 0.01),
        Ranged("maxMipLevel", "Max Mip Level", "slider", 1.0, 8.0, 0.0, "%d (bake mips - 1)"),
    }, { "source", "irradiancePath", "prefilterPath", "rawEnvironmentPath", "rotationY" });
}

/// @brief Reflection Probe: ボックス影響のときだけ Box Extents (各成分 0〜1000) が出る。球の影響半径は Inspector が自分で描く。
TEST_F(ReflectedInspectorParityTest, ReflectionProbeMatchesOldHandWrittenRows)
{
    scene::ReflectionProbeComponent probe;
    probe.boxInfluence = false;
    const std::vector<std::string> sphereSkipped = { "influenceRadius" };
    ExpectParity(CatalogOf(probe), {
        Plain("cubemapPath", "Cubemap Path"),
        Ranged("intensity", "Intensity", "plain", 0.0, 8.0, 0.01),
        Plain("boxInfluence", "Box Influence"),
    }, sphereSkipped);

    probe.boxInfluence = true;
    ExpectParity(CatalogOf(probe), {
        Plain("cubemapPath", "Cubemap Path"),
        Ranged("intensity", "Intensity", "plain", 0.0, 8.0, 0.01),
        Plain("boxInfluence", "Box Influence"),
        Ranged("boxExtents", "Box Extents (m)", "plain", 0.0, 1000.0, 0.05),
    }, sphereSkipped);
}

namespace {

using LightType = scene::LightComponent::Type;
using FlickerMode = scene::LightComponent::FlickerMode;

/// @brief Light の 1 行ぶんの旧 Inspector の見た目。値は旧 DrawLightFields / DrawLightFlickerFields の引数から書き起こした。
/// @param[in] key 保存キー。
/// @param[in] area Area のとき true。Intensity の上限と刻みが変わる (旧コードの `isArea ? 2000 : 200`・`isArea ? 1.0 : 0.05`)。
ExpectedRow LightRow(const std::string& key, bool area)
{
    if (key == "type") {
        return Plain("type", "Type", "enum");
    }
    if (key == "color") {
        return Plain("color", "Color", "color");
    }
    if (key == "useColorTemperature") {
        return Plain("useColorTemperature", "Use Color Temperature");
    }
    if (key == "colorTemperature") {
        return Ranged("colorTemperature", "Temperature", "plain", 1000.0, 15000.0, 25.0, "%.0f K");
    }
    if (key == "intensity") {
        return Ranged("intensity", "Intensity", "plain", 0.0, area ? 2000.0 : 200.0, area ? 1.0 : 0.05);
    }
    if (key == "sourceRadius") {
        return Ranged("sourceRadius", "Source Radius", "plain", 0.0, 10.0, 0.005, "%.3f m");
    }
    if (key == "sourceLength") {
        return Ranged("sourceLength", "Source Length", "plain", 0.0, 50.0, 0.05, "%.2f m");
    }
    if (key == "range") {
        return Ranged("range", "Range", "plain", 0.0, 500.0, 0.1);
    }
    if (key == "innerCone") {
        return Ranged("innerCone", "Inner Cone", "plain", 0.0, 89.0, 0.5);
    }
    if (key == "outerCone") {
        return Ranged("outerCone", "Outer Cone", "plain", 0.0, 89.0, 0.5);
    }
    if (key == "areaWidth") {
        return Ranged("areaWidth", "Width", "plain", 0.01, 100.0, 0.05, "%.2f m");
    }
    if (key == "areaHeight") {
        return Ranged("areaHeight", "Height", "plain", 0.01, 100.0, 0.05, "%.2f m");
    }
    if (key == "areaTwoSided") {
        return Plain("areaTwoSided", "Two Sided");
    }
    if (key == "castShadows") {
        return Plain("castShadows", "Cast Shadows");
    }
    if (key == "shadowBias") {
        return Ranged("shadowBias", "Shadow Bias", "plain", 0.1, 10.0, 0.05);
    }
    if (key == "shadowStrength") {
        return Ranged("shadowStrength", "Shadow Strength", "plain", 0.0, 1.0, 0.01);
    }
    if (key == "shadowDistance") {
        // 既定 (0) は描画設定の距離を使うので、数字ではなく文字で見せる。
        return Ranged("shadowDistance", "Shadow Distance Override", "plain", 0.0, 2000.0, 5.0, "Render Settings");
    }
    if (key == "shadowNearPlane") {
        return Ranged("shadowNearPlane", "Shadow Near Plane", "plain", 0.01, 10.0, 0.01, "%.2f m");
    }
    if (key == "cookiePath") {
        return Plain("cookiePath", "Cookie");
    }
    if (key == "cookieRotation") {
        return Ranged("cookieRotation", "Cookie Rotation", "plain", -180.0, 180.0, 1.0, "%.0f deg");
    }
    if (key == "flickerMode") {
        return Plain("flickerMode", "Flicker Mode", "enum");
    }
    if (key == "flickerAmplitude") {
        return Ranged("flickerAmplitude", "Flicker Amplitude", "gauge", 0.0, 1.0, 0.0);
    }
    if (key == "flickerFrequency") {
        return Ranged("flickerFrequency", "Flicker Frequency", "plain", 0.0, 60.0, 0.05, "%.2f Hz");
    }
    if (key == "flickerNoise") {
        return Ranged("flickerNoise", "Flicker Noise", "gauge", 0.0, 1.0, 0.0);
    }
    if (key == "flickerPhase") {
        return Ranged("flickerPhase", "Flicker Phase", "gauge", 0.0, 1.0, 0.0);
    }
    if (key == "flickerSeed") {
        return Ranged("flickerSeed", "Flicker Seed", "plain", 0.0, 65535.0, 1.0);
    }
    return Ranged("flickerCurve", "Flicker Curve", "plain", 0.0, 2.0, 0.0);
}

/// @brief 保存キーの並びを、旧 Inspector の行の表に直して照合する。
/// @param[in] catalog 項目の表。
/// @param[in] keys 宣言順の保存キー。旧 Inspector で出る行だけ。
/// @param[in] area Area のとき true。
/// @note Shadow Mode と焼き込み方向は旧 Inspector が 3 択のコンボ・チェックボックス・ボタン付きの手書きで描く行なので、宣言の表からは外す。
void ExpectLightRows(const JsonValue& catalog, const std::vector<std::string>& keys, bool area)
{
    std::vector<ExpectedRow> rows;
    for (const std::string& key : keys) {
        rows.push_back(LightRow(key, area));
    }
    ExpectParity(catalog, rows, { "shadowMode", "shadowBakeDayDirection", "shadowBakeEveningDirection" });
}

scene::LightComponent MakeLight(LightType type)
{
    scene::LightComponent light;
    light.type = type;
    return light;
}

} // namespace

/// @brief Light (Directional): 昼夜に駆動されるときも、駆動されないときも、宣言から出る行は同じ。向きだけを持つので Range・Source・Cookie は無い。
TEST_F(ReflectedInspectorParityTest, DirectionalLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Directional);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "castShadows", "shadowBias",
                                        "shadowStrength", "shadowDistance", "flickerMode" }, false);
}

/// @brief Light (Point): Source Radius・Range・Shadow Near Plane が出て、向きの要る Cone・Cookie は無い。
TEST_F(ReflectedInspectorParityTest, PointLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Point);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "sourceRadius", "range", "castShadows",
                                        "shadowBias", "shadowStrength", "shadowNearPlane", "flickerMode" }, false);
}

/// @brief Light (Spot): Inner / Outer Cone に加え、Cookie の経路が出る。回転は経路が空のあいだ出ない。
TEST_F(ReflectedInspectorParityTest, SpotLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Spot);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "sourceRadius", "range", "innerCone",
                                        "outerCone", "castShadows", "shadowBias", "shadowStrength", "shadowNearPlane", "cookiePath",
                                        "flickerMode" }, false);

    light.cookiePath = "Assets/Textures/Window.png";
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "sourceRadius", "range", "innerCone",
                                        "outerCone", "castShadows", "shadowBias", "shadowStrength", "shadowNearPlane", "cookiePath",
                                        "cookieRotation", "flickerMode" }, false);
}

/// @brief Light (Area): 強度の上限が 2000・刻みが 1 になり、Source Radius の代わりに Width / Height / Two Sided が出る。
TEST_F(ReflectedInspectorParityTest, AreaLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Area);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "range", "areaWidth", "areaHeight",
                                        "areaTwoSided", "castShadows", "shadowBias", "shadowStrength", "shadowNearPlane",
                                        "flickerMode" }, true);
}

/// @brief Light (Sphere): Point と同じ行が出る。
TEST_F(ReflectedInspectorParityTest, SphereLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Sphere);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "sourceRadius", "range", "castShadows",
                                        "shadowBias", "shadowStrength", "shadowNearPlane", "flickerMode" }, false);
}

/// @brief Light (Tube): Point の行に Source Length が加わる。
TEST_F(ReflectedInspectorParityTest, TubeLightMatchesOldHandWrittenRows)
{
    scene::LightComponent light = MakeLight(LightType::Tube);
    ExpectLightRows(CatalogOf(light), { "type", "color", "useColorTemperature", "intensity", "sourceRadius", "sourceLength", "range",
                                        "castShadows", "shadowBias", "shadowStrength", "shadowNearPlane", "flickerMode" }, false);
}

/// @brief Light: 色温度を使うと Color の代わりに Temperature が出る。影を切ると影の行が出ない。Shadow Distance は値で書式が変わる。
TEST_F(ReflectedInspectorParityTest, LightTemperatureShadowsAndDistanceFormatMatchOldRows)
{
    scene::LightComponent light = MakeLight(LightType::Directional);
    light.useColorTemperature = true;
    light.castShadows = false;
    ExpectLightRows(CatalogOf(light), { "type", "useColorTemperature", "colorTemperature", "intensity", "castShadows",
                                        "flickerMode" }, false);

    light.castShadows = true;
    light.shadowDistance = 50.0f;
    const JsonValue catalog = CatalogOf(light);
    const JsonValue* distance = FindField(catalog, "shadowDistance");
    ASSERT_NE(distance, nullptr);
    EXPECT_EQ(distance->Find("format")->AsString(), "%.1f m");
}

/// @brief Light: 明滅の行はモードで増える。Off は 1 行だけ・Sine は Noise まで・Noise は Noise を省く・Curve はカーブが加わる。
TEST_F(ReflectedInspectorParityTest, LightFlickerRowsFollowTheMode)
{
    scene::LightComponent light = MakeLight(LightType::Directional);
    light.castShadows = false;
    const std::vector<std::string> head = { "type", "color", "useColorTemperature", "intensity", "castShadows" };
    const auto withTail = [&head](const std::vector<std::string>& tail) {
        std::vector<std::string> keys = head;
        keys.insert(keys.end(), tail.begin(), tail.end());
        return keys;
    };

    light.flickerMode = FlickerMode::Off;
    ExpectLightRows(CatalogOf(light), withTail({ "flickerMode" }), false);

    light.flickerMode = FlickerMode::Sine;
    ExpectLightRows(CatalogOf(light), withTail({ "flickerMode", "flickerAmplitude", "flickerFrequency", "flickerNoise",
                                                 "flickerPhase", "flickerSeed" }), false);

    light.flickerMode = FlickerMode::Noise;
    ExpectLightRows(CatalogOf(light), withTail({ "flickerMode", "flickerAmplitude", "flickerFrequency", "flickerPhase",
                                                 "flickerSeed" }), false);

    light.flickerMode = FlickerMode::Curve;
    ExpectLightRows(CatalogOf(light), withTail({ "flickerMode", "flickerAmplitude", "flickerFrequency", "flickerNoise",
                                                 "flickerPhase", "flickerSeed", "flickerCurve" }), false);

    const JsonValue curveCatalog = CatalogOf(light);
    const JsonValue* mode = FindField(curveCatalog, "flickerMode");
    ASSERT_NE(mode, nullptr);
    const JsonValue* labels = mode->Find("enumLabels");
    ASSERT_NE(labels, nullptr);
    ASSERT_EQ(labels->AsArray().size(), 4u);
    EXPECT_EQ(labels->AsArray()[0].AsString(), "Off");
    EXPECT_EQ(labels->AsArray()[3].AsString(), "Curve");
}

/// @brief Light: Type のコンボのラベルは旧 Inspector と同じ 6 つ。
TEST_F(ReflectedInspectorParityTest, LightTypeLabelsMatchOldCombo)
{
    scene::LightComponent light;
    const JsonValue catalog = CatalogOf(light);
    const JsonValue* type = FindField(catalog, "type");
    ASSERT_NE(type, nullptr);
    const JsonValue* labels = type->Find("enumLabels");
    ASSERT_NE(labels, nullptr);
    const std::vector<std::string> expected = { "Directional", "Point", "Spot", "Area (Rect)", "Sphere", "Tube" };
    ASSERT_EQ(labels->AsArray().size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(labels->AsArray()[i].AsString(), expected[i]);
    }
}

/// @brief Light: 昼夜に駆動されるのは Directional だけ。昼夜が無効なら、どの種類も駆動されない。
/// @note 駆動は行の灰色と出典の注記だけを変え、宣言された行・保存内容は変えない (上の各テストが同じ表を使う)。
TEST_F(ReflectedInspectorParityTest, LightIsDrivenBySkyOnlyForDirectionalWhenDayNightIsOn)
{
    const LightType types[] = { LightType::Directional, LightType::Point, LightType::Spot,
                                LightType::Area, LightType::Sphere, LightType::Tube };
    for (const LightType type : types) {
        SCOPED_TRACE(static_cast<int>(type));
        const scene::LightComponent light = MakeLight(type);
        EXPECT_FALSE(editor::IsLightDrivenBySky(light, false));
        EXPECT_EQ(editor::IsLightDrivenBySky(light, true), type == LightType::Directional);
    }
}

/// @brief Decal (フリップブック無効): 旧 Inspector と同じ並び・範囲・値で変わる書式で出る。Frame Count は "Off"。色・Opacity・レイヤーマスクは Inspector が手書きする。
TEST_F(ReflectedInspectorParityTest, DecalMatchesOldHandWrittenRowsWithoutFlipbook)
{
    scene::DecalComponent decal;
    const JsonValue catalog = CatalogOf(decal);
    ExpectParity(catalog, {
        Plain("materialPath", "Material (.mat)"),
        Plain("albedoTexPath", "Albedo (t0)"),
        Plain("normalTexPath", "Normal (t1)"),
        Plain("emissiveTexPath", "Emissive (t3)"),
        Ranged("normalStrength", "Normal Strength", "gauge", 0.0, 2.0, 0.0),
        Ranged("angleFadeStrength", "Angle Fade", "gauge", 0.0, 1.0, 0.0),
        Ranged("angleFadeDegrees", "Fade Limit (deg)", "gauge", 0.0, 89.0, 0.0, "%.0f\xc2\xb0"),
        Ranged("emissiveScale", "Emissive Scale", "plain", 0.0, 100.0, 0.01),
        Ranged("lifetime", "Lifetime (s)", "plain", -1.0, 3600.0, 0.1, "Permanent"),
        Ranged("fadeTime", "Fade Time (s)", "plain", 0.0, 60.0, 0.05),
        Ranged("fadeInTime", "Fade In (s)", "plain", 0.0, 60.0, 0.05, "Instant"),
        Plain("age", "Age (s)", "plain", 0.0, "%.2f s"),
        Ranged("frameCount", "Frame Count", "plain", 0.0, 4096.0, 1.0, "Off"),
        Ranged("sortOrder", "Sort Order", "plain", -1024.0, 1024.0, 1.0),
    }, { "albedoR", "albedoG", "albedoB", "albedoA", "emissiveR", "emissiveG", "emissiveB", "receiverLayerMask" });

    // 経過時間は DecalPass が進める値なので、Inspector では編集できない (旧 Inspector は BeginDisabled で囲んでいた)。
    EXPECT_FALSE(FindField(catalog, "age")->Find("enabled")->AsBool(true));
    EXPECT_TRUE(FindField(catalog, "lifetime")->Find("enabled")->AsBool(false));
}

/// @brief Decal (フリップブック有効): Frames Per Row の上限がコマ数に追従し、Frame Rate・Frame Loop が出る。書式は値で変わる。
TEST_F(ReflectedInspectorParityTest, DecalMatchesOldHandWrittenRowsWithFlipbook)
{
    scene::DecalComponent decal;
    decal.lifetime = 5.0f;
    decal.fadeInTime = 0.5f;
    decal.frameCount = 16;
    decal.frameRate = 12.0f;
    ExpectParity(CatalogOf(decal), {
        Plain("materialPath", "Material (.mat)"),
        Plain("albedoTexPath", "Albedo (t0)"),
        Plain("normalTexPath", "Normal (t1)"),
        Plain("emissiveTexPath", "Emissive (t3)"),
        Ranged("normalStrength", "Normal Strength", "gauge", 0.0, 2.0, 0.0),
        Ranged("angleFadeStrength", "Angle Fade", "gauge", 0.0, 1.0, 0.0),
        Ranged("angleFadeDegrees", "Fade Limit (deg)", "gauge", 0.0, 89.0, 0.0, "%.0f\xc2\xb0"),
        Ranged("emissiveScale", "Emissive Scale", "plain", 0.0, 100.0, 0.01),
        Ranged("lifetime", "Lifetime (s)", "plain", -1.0, 3600.0, 0.1, "%.1f s"),
        Ranged("fadeTime", "Fade Time (s)", "plain", 0.0, 60.0, 0.05),
        Ranged("fadeInTime", "Fade In (s)", "plain", 0.0, 60.0, 0.05, "%.2f s"),
        Plain("age", "Age (s)", "plain", 0.0, "%.2f s"),
        Ranged("frameCount", "Frame Count", "plain", 0.0, 4096.0, 1.0, "%d"),
        Ranged("framesPerRow", "Frames Per Row", "plain", 1.0, 16.0, 1.0),
        Ranged("frameRate", "Frame Rate", "plain", 0.0, 240.0, 0.5, "%.1f fps"),
        Plain("frameLoop", "Frame Loop"),
        Ranged("sortOrder", "Sort Order", "plain", -1024.0, 1024.0, 1.0),
    }, { "albedoR", "albedoG", "albedoB", "albedoA", "emissiveR", "emissiveG", "emissiveB", "receiverLayerMask" });

    // フレームレートが 0 のあいだは、数字ではなく「寿命いっぱいで 1 周」と読める文字を見せる。
    decal.frameRate = 0.0f;
    EXPECT_EQ(FindField(CatalogOf(decal), "frameRate")->Find("format")->AsString(), "Fit lifetime");

    // コマ数が 1 以下ならフリップブックは無効で、数値ではなく "Off" が出る。
    decal.frameCount = 1;
    const JsonValue disabled = CatalogOf(decal);
    EXPECT_EQ(FindField(disabled, "frameCount")->Find("format")->AsString(), "Off");
    const std::vector<std::string> keys = VisibleKeys(disabled, {});
    EXPECT_TRUE(std::find(keys.begin(), keys.end(), "framesPerRow") == keys.end());
    EXPECT_TRUE(std::find(keys.begin(), keys.end(), "frameRate") == keys.end());
    EXPECT_TRUE(std::find(keys.begin(), keys.end(), "frameLoop") == keys.end());
}

/// @brief Decal: テクスチャのピッカーの拡張子は、旧 Inspector が使っていた Editor の画像フィルターと同じ。
/// @note Engine 側の宣言は Editor の定数を参照できないので、同じ並びを持つ。食い違えば、画像が選べない欄が出る。
TEST_F(ReflectedInspectorParityTest, DecalTexturePickersUseTheEditorTextureFilter)
{
    scene::DecalComponent decal;
    const JsonValue catalog = CatalogOf(decal);
    for (const char* key : { "albedoTexPath", "normalTexPath", "emissiveTexPath" }) {
        SCOPED_TRACE(key);
        const JsonValue* field = FindField(catalog, key);
        ASSERT_NE(field, nullptr);
        ASSERT_NE(field->Find("fileExtensions"), nullptr);
        EXPECT_EQ(field->Find("fileExtensions")->AsString(), editor::widgets::kTextureAssetFilter);
    }
    EXPECT_EQ(FindField(catalog, "materialPath")->Find("fileExtensions")->AsString(), ".mat");
}

} // namespace fbzz::tests
