/// @file    RenderEnvironmentWater.cpp
/// @brief   視点が入る水域とコースティクスの描画入力。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderEnvironmentExtraction.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterDepthField.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Water/WaterOpticalSettings.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace fbzz::scene::environment_extraction_detail {

namespace {

float ReadBoundedMaterialFloat(const asset::MaterialAssetAuthoring* material, const char* key,
    float fallback, float minimum, float maximum)
{
    if (!material) {
        return fallback;
    }
    const auto found = material->params.find(key);
    if (found == material->params.end() || found->second.empty() || !std::isfinite(found->second[0])) {
        return fallback;
    }
    return std::clamp(found->second[0], minimum, maximum);
}

struct WaterWaveSummary {
    float amplitude = 0.0f;
    float frequency = 0.12f;
    float speed = 1.0f;
};

WaterWaveSummary SummarizeWaterWaves(const WaterComponent& water)
{
    WaterWaveSummary result;
    if (!water.enableGerstnerWaves) {
        return result;
    }
    double totalAmplitude = 0.0;
    double weightedFrequency = 0.0;
    double weightedSpeed = 0.0;
    const size_t count = (std::min)(static_cast<size_t>(water.waveCount), water.waves.size());
    for (size_t i = 0; i < count; ++i) {
        const auto& wave = water.waves[i];
        if (!std::isfinite(wave.amplitude) || !std::isfinite(wave.wavelength)
            || wave.amplitude <= 0.0f || wave.wavelength <= math::EPSILON) {
            continue;
        }
        const double frequency = static_cast<double>(math::TWO_PI) / wave.wavelength;
        totalAmplitude += wave.amplitude;
        weightedFrequency += frequency * wave.amplitude;
        weightedSpeed += std::sqrt(9.8 * frequency) * wave.amplitude;
    }
    if (totalAmplitude <= math::EPSILON) {
        return result;
    }

    // コースティクスの変位幅を保ちながら、有効な波から周波数と位相速度を求める。
    result.amplitude = static_cast<float>(std::clamp(totalAmplitude * 0.12, 0.015, 0.18));
    result.frequency = static_cast<float>(weightedFrequency / totalAmplitude);
    result.speed = static_cast<float>(weightedSpeed / totalAmplitude) * water.WaveSpeedMultiplier();
    return result;
}

bool GetWaterYaw(const Transform& transform, float& cosYaw, float& sinYaw)
{
    const math::Vector3 forward = transform.worldRotation * math::Vector3::FORWARD;
    const float horizontalLength = std::sqrt(forward.x * forward.x + forward.z * forward.z);
    if (!std::isfinite(horizontalLength) || horizontalLength <= 1.0e-6f) {
        return false;
    }
    cosYaw = forward.z / horizontalLength;
    sinYaw = forward.x / horizontalLength;
    return std::isfinite(cosYaw) && std::isfinite(sinYaw);
}

/// @brief 水中・コースティクスの候補になった水面の実体。
struct WaterCandidate {
    WaterComponent* water = nullptr;       ///< 候補の水面。候補でなければ nullptr。
    const GameObject* object = nullptr;    ///< 水面を持つ GameObject。
};

/// @brief 親ごと有効で、描画対象のレイヤーにある水面だけを候補として返す。
WaterCandidate FindSelectableWater(const RenderViewInputs& context, EntityID waterId)
{
    // 親ごと無効化された水面は拾わない。View は GameObject を返さないので実体から引く。
    const GameObject* waterObject = context.scene.GetGameObject(waterId);
    auto* waterPtr = context.scene.GetComponent<WaterComponent>(waterId);
    if (!waterObject || !waterPtr || !waterPtr->enabled
        || WaterSurfaceZoneOwner(*waterPtr, WaterSurfaceReadView::SIMULATION).IsValid()
        || !waterObject->activeInHierarchy()) {
        return {};
    }
    const uint32_t layer = static_cast<uint32_t>(waterObject->layer);
    if (layer >= 32u || (context.cullingMask & (1u << layer)) == 0u) {
        return {};
    }
    return { waterPtr, waterObject };
}

/// @brief 水面の材質 (.mat) の読み取りスナップショット。材質が無ければ material は nullptr。
struct WaterMaterialView {
    asset::MaterialAsset::AuthoringSnapshotPtr snapshot;      ///< material の寿命を保つスナップショット。
    const asset::MaterialAssetAuthoring* material = nullptr;  ///< 材質の authoring 値。
};

/// @brief 水面が指す材質を読む。パスが空なら材質なし。
WaterMaterialView LoadWaterMaterialView(const WaterComponent& water)
{
    WaterMaterialView view;
    view.snapshot = LoadWaterMaterialSnapshot(water.materialPath);
    view.material = view.snapshot ? &view.snapshot->Data() : nullptr;
    return view;
}

/// @brief 材質の [params] からスカラーを 1 つ読む。無ければ既定値。
float ReadMaterialParam(const asset::MaterialAssetAuthoring* material, const char* name, float def)
{
    if (!material) {
        return def;
    }
    const auto it = material->params.find(name);
    if (it != material->params.end() && !it->second.empty()) {
        return it->second[0];
    }
    return def;
}

/// @brief 材質の [params] から 3 要素ベクトルを 1 つ読む。無ければ既定値。
math::Vector3 ReadMaterialParam3(const asset::MaterialAssetAuthoring* material, const char* name, math::Vector3 def)
{
    if (!material) {
        return def;
    }
    const auto it = material->params.find(name);
    if (it != material->params.end() && it->second.size() >= 3) {
        return { it->second[0], it->second[1], it->second[2] };
    }
    return def;
}

/// @brief 材質の [textures] からパスを 1 つ読む。無ければ空文字列。
std::string ReadMaterialTexturePath(const asset::MaterialAssetAuthoring* material, const char* name)
{
    if (!material) {
        return {};
    }
    const auto it = material->textures.find(name);
    if (it != material->textures.end()) {
        return it->second;
    }
    return {};
}

/// @brief カメラが潜っている水面 1 枚ぶんの、水中描画に要る情報。
struct UnderwaterSurface {
    const WaterComponent& water;                  ///< 水面。
    const Transform& transform;                   ///< 水面の変換。
    const asset::MaterialAssetAuthoring* material; ///< 水面の材質 (無ければ nullptr)。
    const WaterSurfaceHeightSample& sample;       ///< カメラ直下の水面高さのサンプル。
    float depth;                                  ///< カメラの水面下の深さ。
};

/// @brief 光学設定が有効な水面の、吸収・散乱・距離・波・水域の矩形を水中入力へ書く。
void ApplyOpticalUnderwater(renderer::RenderUnderwaterInput& best, const UnderwaterSurface& surface,
    const asset::WaterOpticalSettings& optics, bool boundedRectangle, float cosYaw, float sinYaw)
{
    const auto* material = surface.material;
    const Transform& transform = surface.transform;
    const float depth = surface.depth;
    const float transitionDepth = ReadBoundedMaterialFloat(material, "underwaterTransitionDepth", 0.15f, 0.001f, 2.0f);
    const float transition = std::clamp(depth / transitionDepth, 0.0f, 1.0f);
    best.strength = transition * transition * (3.0f - 2.0f * transition);
    best.absorption = optics.absorption;
    best.scattering = optics.scattering;
    best.phaseG = optics.phaseG;
    best.surfaceY = surface.sample.position.y;
    best.bottomY = surface.sample.position.y - surface.sample.waterDepthLimit;
    best.maxDistance = ReadBoundedMaterialFloat(material, "underwaterMaxDistance", 120.0f, 1.0f, 10000.0f);
    best.lightStrength = ReadBoundedMaterialFloat(material, "underwaterLightStrength", 1.0f, 0.0f, 8.0f);
    const float steps = ReadBoundedMaterialFloat(material, "underwaterLightSteps", 48.0f, 16.0f, 64.0f);
    best.lightSteps = static_cast<int>(std::lround(steps));
    best.distortion = ReadBoundedMaterialFloat(material, "underwaterDistortion", 0.001f, 0.0f, 0.01f);
    const WaterWaveSummary waves = SummarizeWaterWaves(surface.water);
    best.waveAmplitude = waves.amplitude;
    best.waveFrequency = waves.frequency;
    best.waveSpeed = waves.speed;
    best.center = { transform.worldPosition.x, transform.worldPosition.z };
    if (boundedRectangle) {
        best.halfExtent = {
            surface.water.extentX * 0.5f * std::abs(transform.worldScale.x),
            surface.water.extentZ * 0.5f * std::abs(transform.worldScale.z)
        };
        best.cosYaw = cosYaw;
        best.sinYaw = sinYaw;
    }
}

/// @brief 光学設定が無効な水面の、深さに応じた単純な色と霧の密度を水中入力へ書く。
void ApplySimpleUnderwater(renderer::RenderUnderwaterInput& best, const asset::MaterialAssetAuthoring* material,
    float depth)
{
    const float deepDepth = std::max(ReadMaterialParam(material, "deepDepth", 5.0f), 0.001f);
    const float t = std::clamp(depth / deepDepth, 0.0f, 1.0f);
    const auto shallowColor = ReadMaterialParam3(material, "shallowColor", { 0.20f, 0.60f, 0.70f });
    const auto deepColor    = ReadMaterialParam3(material, "deepColor",    { 0.00f, 0.10f, 0.30f });
    best.strength = std::clamp(depth / 2.0f, 0.0f, 1.0f);
    best.fogDensity = math::Lerp(0.04f, 0.35f, t);
    best.color = {
        math::Lerp(shallowColor.x, deepColor.x, t),
        math::Lerp(shallowColor.y, deepColor.y, t),
        math::Lerp(shallowColor.z, deepColor.z, t)
    };
}

/// @brief 候補の水面がカメラを水中に含み、これまでの代表より深ければ、水中入力を差し替える。
void ConsiderUnderwaterSurface(const RenderViewInputs& context, const WaterCandidate& candidate,
    renderer::RenderUnderwaterInput& best)
{
    WaterComponent& water = *candidate.water;
    const Transform& transform = WaterSurfaceTransform(water, candidate.object->transform,
        WaterSurfaceReadView::SIMULATION);

    // 水面の選別: 描画対象のレイヤーで、カメラが水面下にいる水面だけを候補にする。
    // 複数あるときは、カメラが最も深く潜っている水面を代表にする。
    WaterSurfaceHeightSample sample;
    if (!TrySampleWaterSurfaceHeightWorld(water, transform, context.camera.m_position, context.time, sample,
            WaterSurfaceReadView::SIMULATION)
        || !sample.underwater || sample.depth <= best.depth) {
        return;
    }
    const float depth = sample.depth;

    // 視覚パラメータは fzmat から読む。未設定時は WaterComponent のデフォルト値と揃えた定数を使う。
    const WaterMaterialView materialView = LoadWaterMaterialView(water);
    const asset::MaterialAssetAuthoring* material = materialView.material;

    // 光学設定が有効な矩形水面は、水域の中心・大きさ・向きも必要になる。
    const asset::WaterOpticalSettings optics = (material ? asset::ResolveWaterOpticalSettings(*material) : asset::WaterOpticalSettings{});
    const bool boundedRectangle = !IsSplineSurface(WaterSurfaceEffectiveShape(water, WaterSurfaceReadView::SIMULATION))
        && !UsesWaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION)
        && !WaterSurfaceUsesHorizon(water, WaterSurfaceReadView::SIMULATION);
    float cosYaw = 1.0f;
    float sinYaw = 0.0f;
    if (optics.enabled && boundedRectangle && !GetWaterYaw(transform, cosYaw, sinYaw)) {
        return;
    }
    // 光学設定が有効なら、吸収・散乱・距離・波などを材質から読む。
    // 無効なら深さに応じた単純な色と霧の密度を使う。
    best.enabled = true;
    best.depth = depth;
    best.opticalEnabled = optics.enabled;
    if (optics.enabled) {
        const UnderwaterSurface surface{ water, transform, material, sample, depth };
        ApplyOpticalUnderwater(best, surface, optics, boundedRectangle, cosYaw, sinYaw);
    } else {
        ApplySimpleUnderwater(best, material, depth);
    }
}

/// @brief 水面の波を振幅で重み付けして、コースティクスの既定の振幅と周波数の元になる合計を求める。
struct CausticsWaveSum {
    float totalAmp = 0.0f;          ///< 有効な波の振幅の合計。
    float weightedWaveFreq = 0.0f;  ///< 振幅で重み付けした周波数の合計。
};

CausticsWaveSum SumCausticsWaves(const WaterComponent& water)
{
    CausticsWaveSum sum;
    for (size_t i = 0; i < (std::min)(static_cast<size_t>(water.waveCount), water.waves.size()); ++i) {
        const auto& wave = water.waves[i];
        if (wave.amplitude <= 0.0f || wave.wavelength <= math::EPSILON) {
            continue;
        }
        sum.totalAmp += wave.amplitude;
        sum.weightedWaveFreq += (math::TWO_PI / wave.wavelength) * wave.amplitude;
    }
    return sum;
}

/// @brief コースティクスの投影元に決まった水面 1 枚ぶんの情報。
struct CausticsSurface {
    const WaterComponent& water;                   ///< 水面。
    const Transform& transform;                    ///< 水面の変換。
    const asset::MaterialAssetAuthoring* material; ///< 水面の材質 (無ければ nullptr)。
    float intensity;                               ///< 材質が指定したコースティクス強度。
    float cosYaw;                                  ///< 水面の向きの cos。
    float sinYaw;                                  ///< 水面の向きの sin。
};

/// @brief 投影元の水面からコースティクス入力を埋める。
void FillCausticsInput(renderer::RenderCausticsInput& result, const RenderViewInputs& context,
    const CausticsSurface& surface)
{
    const WaterComponent& water = surface.water;
    const Transform& transform = surface.transform;
    const auto* material = surface.material;
    const asset::WaterOpticalSettings optics = (material ? asset::ResolveWaterOpticalSettings(*material) : asset::WaterOpticalSettings{});
    // 波の集計: 既定のコースティクス波の振幅と周波数を、水面の波から振幅で重み付けして求める。
    const CausticsWaveSum waves = SumCausticsWaves(water);

    result.enabled     = true;
    result.intensity   = surface.intensity;
    result.maxDistance = ReadBoundedMaterialFloat(material, "underwaterMaxDistance", 120.0f, 1.0f, 10000.0f);
    result.tiling      = ReadMaterialParam(material, "causticsTiling", 4.0f);
    result.surfaceY    = transform.worldPosition.y;
    result.timeOffset  = context.time * ReadMaterialParam(material, "causticsSpeed", 0.5f);
    result.centerX     = transform.worldPosition.x;
    result.centerZ     = transform.worldPosition.z;
    const bool horizon = WaterSurfaceUsesHorizon(water, WaterSurfaceReadView::SIMULATION);
    result.halfExtentX = horizon ? 0.0f : water.extentX * 0.5f * std::abs(transform.worldScale.x);
    result.halfExtentZ = horizon ? 0.0f : water.extentZ * 0.5f * std::abs(transform.worldScale.z);
    result.cosYaw = surface.cosYaw;
    result.sinYaw = surface.sinYaw;
    result.opticalEnabled = optics.enabled;
    result.absorption = optics.absorption;
    result.scattering = optics.scattering;
    result.phaseG = optics.phaseG;
    result.waveAmp     = ReadMaterialParam(material, "causticsWaveAmp", math::Clamp(waves.totalAmp * 0.12f, 0.015f, 0.18f));
    result.waveFreq    = ReadMaterialParam(material, "causticsWaveFreq",
        waves.totalAmp > math::EPSILON ? waves.weightedWaveFreq / waves.totalAmp : 0.12f);
    result.waveSpeed   = ReadMaterialParam(material, "causticsWaveSpeed", 1.0f);
    const auto texturePath = ReadMaterialTexturePath(material, "causticsTex");
    result.texture = texturePath.empty() ? renderer::ResourceHandle<renderer::TextureTag>{} : asset::StreamedTextureResolver::Engine().ResolveGpu(context.resources, texturePath);
}

/// @brief コースティクスの投影元にできる水面か (矩形マスクで表せて、対応している水面)。
bool CanProjectCaustics(const WaterComponent& water, const Transform& transform)
{
    // コースティクスの対象選別: 描画対象のレイヤーの水面のうち、矩形マスクで表せるものだけを候補にする。
    // 旧Causticsは矩形マスクだけを持ち、Splineの輪郭外へ光を漏らすため対象にしない。
    if (IsSplineSurface(WaterSurfaceEffectiveShape(water, WaterSurfaceReadView::SIMULATION))
        || UsesWaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION)) {
        return false;
    }
    return IsWaterSurfaceSupported(water, transform, WaterSurfaceReadView::SIMULATION);
}

/// @brief 候補の水面がコースティクスの代表 (最も強い設定) になれるなら、投影元を差し替える。
void ConsiderCausticsSurface(const RenderViewInputs& context, const WaterCandidate& candidate,
    renderer::RenderCausticsInput& result)
{
    const WaterComponent& water = *candidate.water;
    const Transform& transform = WaterSurfaceTransform(water, candidate.object->transform,
        WaterSurfaceReadView::SIMULATION);
    if (!CanProjectCaustics(water, transform)) {
        return;
    }

    const WaterMaterialView materialView = LoadWaterMaterialView(water);
    const asset::MaterialAssetAuthoring* material = materialView.material;

    // コースティクスの有効判定: 材質で有効かつ強度が正の水面だけを残す。
    const float enableCaustics  = ReadMaterialParam(material, "enableCaustics", 0.0f);
    if (enableCaustics < 0.5f) {
        return;
    }
    const float intensity = ReadMaterialParam(material, "causticsIntensity", 1.0f);
    if (intensity <= 0.0f) {
        return;
    }

    // 複数水面は最も強い設定を代表値として扱う。1 回のフルスクリーン加算で済ませるため、代表水面のみを投影元にする。
    if (result.enabled && intensity <= result.intensity) {
        return;
    }
    float cosYaw = 1.0f;
    float sinYaw = 0.0f;
    if (!GetWaterYaw(transform, cosYaw, sinYaw)) {
        return;
    }
    FillCausticsInput(result, context, { water, transform, material, intensity, cosYaw, sinYaw });
}

/// @brief 選べる水 (有効で姿勢が使えるもの) を 1 つずつ fn へ渡す。
template <typename Fn>
void ForEachSelectableWater(const RenderViewInputs& context, Fn&& fn)
{
    for (const EntityID waterId : context.scene.GetEntities<WaterComponent>()) {
        const WaterCandidate candidate = FindSelectableWater(context, waterId);
        if (candidate.water) {
            fn(candidate);
        }
    }
}

}

renderer::RenderUnderwaterInput EvaluateUnderwaterInfo(const RenderViewInputs& context)
{
    renderer::RenderUnderwaterInput best{};
    ForEachSelectableWater(context, [&](const WaterCandidate& candidate) {
        ConsiderUnderwaterSurface(context, candidate, best);
    });
    return best;
}

renderer::RenderCausticsInput FindCausticsSource(const RenderViewInputs& context)
{
    renderer::RenderCausticsInput result{};
    ForEachSelectableWater(context, [&](const WaterCandidate& candidate) {
        ConsiderCausticsSurface(context, candidate, result);
    });
    return result;
}

}
