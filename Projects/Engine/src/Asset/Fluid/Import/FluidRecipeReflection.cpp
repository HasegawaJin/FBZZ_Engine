/// @file    FluidRecipeReflection.cpp
/// @brief   流体レシピの Inspector と編集 API 向けの項目定義。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>

#include "FluidRecipeLabels.hpp"

#include <Engine/Reflection/Reflection.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

using namespace fbzz::fluid;
namespace labels = fluid_recipe_labels;

/// @note 読むだけのリフレクタに通しても値を変えないよう、変わったときだけ書き戻す。
template <typename Enum, std::size_t LABEL_COUNT>
void ReflectEnum(scene::IReflector& reflector, const char* name, Enum& value, const char* const (&labels)[LABEL_COUNT])
{
    const int originalIndex = static_cast<int>(value);
    int index = originalIndex;
    reflector.Enum(name, index, std::span<const char* const>(labels));
    if (index != originalIndex) {
        value = static_cast<Enum>(std::clamp(index, 0, static_cast<int>(LABEL_COUNT) - 1));
    }
}

/// @brief 実数の範囲の下限と上限。
struct FloatBounds {
    float minValue = 0.0f; ///< 下限。
    float maxValue = 0.0f; ///< 上限。
};

/// @brief 整数の範囲の下限と上限。
struct IntBounds {
    int minValue = 0; ///< 下限。
    int maxValue = 0; ///< 上限。
};

/// @note FieldIf の範囲つき版。FieldIf は Field へ流すので、JSON 側の範囲の丸めが効かなくなる。
void FloatRangeIf(scene::IReflector& reflector, const char* name, float& value, const FloatBounds& bounds,
                  bool isVisible, const char* tooltip = nullptr)
{
    reflector.BeginField(name, name);
    reflector.SetFieldVisible(isVisible);
    reflector.FloatRange(name, value, bounds.minValue, bounds.maxValue);
    if (isVisible && tooltip != nullptr) {
        reflector.Tooltip(tooltip);
    }
    reflector.EndField();
}

/// @note FloatRangeIf の整数版。
void IntRangeIf(scene::IReflector& reflector, const char* name, int& value, const IntBounds& bounds, bool isVisible,
                const char* tooltip = nullptr)
{
    reflector.BeginField(name, name);
    reflector.SetFieldVisible(isVisible);
    reflector.IntRange(name, value, bounds.minValue, bounds.maxValue);
    if (isVisible && tooltip != nullptr) {
        reflector.Tooltip(tooltip);
    }
    reflector.EndField();
}

/// @brief 要素数は maxCount で切る (Inspector の Add・AI の長い配列のどちらも)。
/// @note 部品の数は GPU の定数バッファに載る数で決まっており、CPU だけ多く置けると焼き分けで絵が変わる。
template <typename T, typename ReflectElement>
void ReflectList(scene::IReflector& reflector, const char* name, std::vector<T>& items, std::size_t maxCount,
                 ReflectElement reflectElement)
{
    const std::size_t count = (std::min)(reflector.BeginObjectList(name, items.size()), maxCount);
    items.resize(count);
    for (std::size_t index = 0; index < items.size(); ++index) {
        reflector.BeginObjectElement(index);
        reflectElement(items[index]);
        reflector.EndObjectElement();
    }
    const std::size_t removeIndex = reflector.EndObjectList();
    if (removeIndex < items.size()) {
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(removeIndex));
        return;
    }
    std::size_t fromIndex = 0;
    std::size_t toIndex = 0;
    if (reflector.ObjectListMove(fromIndex, toIndex) &&
        fromIndex < items.size() && toIndex < items.size() && fromIndex != toIndex) {
        T movedItem = std::move(items[fromIndex]);
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(fromIndex));
        items.insert(items.begin() + static_cast<std::ptrdiff_t>(toIndex), std::move(movedItem));
    }
}

/// @note 編集範囲は FluidInspector / Volume Flipbook Bake パネルと各ベイカーに揃える。
void ReflectGas(FluidGasSettings& gas, scene::IReflector& reflector)
{
    reflector.IntRange("resolution", gas.resolution, 0, 512);
    reflector.Tooltip("Side length of the 2D bake grid. 0 means Auto (matches the frame resolution, capped at 256).");
    reflector.FloatRange("buoyancy", gas.buoyancy, -10.0f, 20.0f);
    reflector.FloatRange("weight", gas.weight, 0.0f, 10.0f);
    reflector.FloatRange("vorticity", gas.vorticity, 0.0f, 4.0f);
    reflector.FloatRange("turbulence", gas.turbulence, 0.0f, 10.0f);
    reflector.FloatRange("turbulence_scale", gas.turbulenceScale, 0.1f, 32.0f);
    reflector.FloatRange("density_dissipation", gas.densityDissipation, 0.0f, 10.0f);
    reflector.FloatRange("temperature_dissipation", gas.temperatureDissipation, 0.0f, 20.0f);
    reflector.FloatRange("velocity_damping", gas.velocityDamping, 0.0f, 10.0f);
    reflector.FloatRange("ignition_temperature", gas.ignitionTemperature, 0.0f, 10.0f);
    reflector.FloatRange("burn_rate", gas.burnRate, 0.0f, 50.0f);
    reflector.FloatRange("burn_heat", gas.burnHeat, 0.0f, 20.0f);
    reflector.FloatRange("burn_smoke", gas.burnSmoke, 0.0f, 10.0f);
    reflector.FloatRange("burn_expansion", gas.burnExpansion, 0.0f, 20.0f);
    reflector.Field("wind", gas.wind);
    reflector.Field("floor", gas.floor);
    reflector.IntRange("pressure_iterations", gas.pressureIterations, 8, 200);
    reflector.Field("sharp_advection", gas.sharpAdvection);
    reflector.FloatRange("detail_period", gas.detailPeriod, 0.05f, 10.0f);
}

void ReflectLiquid(FluidLiquidSettings& liquid, scene::IReflector& reflector)
{
    reflector.IntRange("max_particles", liquid.maxParticles, 100, 20000);
    reflector.FloatRange("particle_radius", liquid.particleRadius, 0.004f, 0.05f);
    reflector.FloatRange("gravity", liquid.gravity, -20.0f, 40.0f);
    reflector.FloatRange("viscosity", liquid.viscosity, 0.0f, 1.0f);
    reflector.FloatRange("cohesion", liquid.cohesion, 0.0f, 1.0f);
    reflector.IntRange("solver_iterations", liquid.solverIterations, 1, 10);
    reflector.Field("floor", liquid.floor);
    reflector.FloatRange("floor_height", liquid.floorHeight, -1.5f, 1.0f);
    reflector.FloatRange("floor_friction", liquid.floorFriction, 0.0f, 2.0f);
    reflector.FloatRange("particle_lifetime", liquid.particleLifetime, 0.0f, 30.0f);
    reflector.Tooltip("0 means infinite.");
}

void ReflectMotion(FluidMotion& motion, scene::IReflector& reflector)
{
    reflector.BeginObject("motion");
    reflector.Field("inherit_velocity", motion.inheritVelocity);
    reflector.Tooltip("Adds the movement speed to the flow velocity (gas) or the launch velocity (liquid).");
    ReflectList(reflector, "key", motion.keys, static_cast<std::size_t>(kMaxFluidMotionKeys), [&reflector](FluidMotionKey& key) {
        reflector.FloatRange("time", key.time, 0.0f, 60.0f);
        reflector.Tooltip("Keys are connected by straight lines. Before the first key and after the last key, the end key's value holds.");
        reflector.Field("offset", key.offset);
        reflector.Tooltip("Offset from center (normalized units).");
    });
    reflector.EndObject();
}

void ReflectAmount(FluidAmount& amount, const char* scaleTooltip, scene::IReflector& reflector)
{
    reflector.BeginObject("amount");
    ReflectList(reflector, "key", amount.keys, static_cast<std::size_t>(kMaxFluidAmountKeys), [&](FluidAmountKey& key) {
        reflector.FloatRange("time", key.time, 0.0f, 60.0f);
        reflector.Tooltip("Keys are connected by straight lines. Before the first key and after the last key, the end key's value holds.");
        reflector.FloatRange("scale", key.scale, 0.0f, 8.0f);
        reflector.Tooltip(scaleTooltip);
    });
    reflector.EndObject();
}

void ReflectSource(FluidSource& source, bool isLiquid, scene::IReflector& reflector)
{
    reflector.Field("enabled", source.enabled);
    reflector.Field("name", source.name);
    ReflectEnum(reflector, "shape", source.shape, labels::SOURCE_SHAPE);
    reflector.Tooltip("sphere: size.x = radius / box: size = half extent per axis / cone: apex at center, size.x = base radius, "
              "size.y = length / ring: size.x = ring radius, size.y = tube thickness / texture: a plate that emits in the shape of the image density (luminance x alpha) / "
              "capsule: size.x = radius, size.y = half length of the core (hemispherical ends) / cylinder: size.x = radius, size.y = half height");
    reflector.Field("center", source.center);
    reflector.Tooltip("Coordinates normalized to [-1,1] on each axis of the domain.");
    reflector.Field("size", source.size);
    const bool isTextured = source.shape == FluidSourceShape::Texture;
    const bool isSegmentShape =
        source.shape == FluidSourceShape::Capsule || source.shape == FluidSourceShape::Cylinder;
    if (isTextured) {
        reflector.Tooltip("size.x / size.y = half width / half height of the plate, size.z = half thickness of the plate");
    } else if (isSegmentShape) {
        reflector.Tooltip("size.x = radius, size.y = half length along the axis (size.z is ignored)");
    }
    const bool hasDirection = source.shape == FluidSourceShape::Cone || source.shape == FluidSourceShape::Ring
        || isTextured || isSegmentShape;
    reflector.FieldIf("direction", source.direction, hasDirection,
              "Opening direction of a cone / normal of ring and texture / axis of capsule and cylinder (length is ignored). "
              "For texture, (0,0,1) makes the image face the front.");
    reflector.BeginField("texture", "texture");
    reflector.SetFieldVisible(isTextured);
    reflector.SetFileExtensions(".sprite,.png,.tga,.jpg,.jpeg");
    reflector.Field("texture", source.texture);
    if (isTextured) reflector.Tooltip("Downscaled to 256x256 for use. The aspect ratio is carried by size.x / size.y. "
                            "For a Sprite, only that frame is cropped out.");
    reflector.EndField();
    FloatRangeIf(reflector, "density", source.density, {0.0f, 100.0f}, !isLiquid, "Amount added per second.");
    FloatRangeIf(reflector, "temperature", source.temperature, {0.0f, 100.0f}, !isLiquid);
    FloatRangeIf(reflector, "fuel", source.fuel, {0.0f, 100.0f}, !isLiquid);
    FloatRangeIf(reflector, "noise", source.noise, {0.0f, 1.0f}, !isLiquid, "Perturbs the injected amount with noise.");
    reflector.Field("velocity", source.velocity);
    reflector.Tooltip(isLiquid ? "Launch velocity [domain units/s]." : "Flow velocity inside the source. 0 leaves the flow velocity untouched.");
    reflector.FloatRange("start_time", source.startTime, 0.0f, 60.0f);
    reflector.FloatRange("duration", source.duration, 0.0f, 60.0f);
    reflector.Tooltip(isLiquid ? "0 emits everything at once at start_time." : "0 keeps emitting until the end.");
    reflector.FloatRange("color_key", source.colorKey, 0.0f, 1.0f);
    reflector.Tooltip(isLiquid ? "Which color of render.albedo_ramp to draw with (stored per particle). Has no effect if use_albedo_ramp is false."
                     : "Which color of render.albedo_ramp to draw with (carried along by the smoke; colors mix when the smoke mixes). "
                       "Has no effect if use_albedo_ramp is false.");
    FloatRangeIf(reflector, "spread", source.spread, {0.0f, 1.0f}, isLiquid, "Variation of the launch speed magnitude.");
    IntRangeIf(reflector, "count", source.count, {1, 20000}, isLiquid, "Total number of particles launched.");
    ReflectMotion(source.motion, reflector);
    ReflectAmount(source.amount,
                  isLiquid ? "Multiplier applied to density / temperature / fuel. 1 if there are no keys. "
                           "(Liquids do not use these three, so it has no effect; the amount emitted is decided by count and duration.)"
                         : "Multiplier applied to density / temperature / fuel. 1 if there are no keys. "
                           "It does not affect position or launch velocity (movement is handled by motion).",
                  reflector);
}

void ReflectForce(FluidForce& force, scene::IReflector& reflector)
{
    reflector.Field("enabled", force.enabled);
    reflector.Field("name", force.name);
    ReflectEnum(reflector, "type", force.type, labels::FORCE_TYPE);
    reflector.Field("center", force.center);
    reflector.Tooltip("Coordinates normalized to [-1,1] on each axis of the domain.");
    const bool hasDirection = force.type == FluidForceType::Wind || force.type == FluidForceType::Vortex;
    reflector.FieldIf("direction", force.direction, hasDirection, "wind: direction / vortex: rotation axis (always the screen depth axis in 2D)");
    // 負を許すのは 2D の vortex の回り方を逆にする手段がこれしか無いため (軸は奥行きに固定)。
    reflector.FloatRange("strength", force.strength, -50.0f, 50.0f);
    reflector.Tooltip("Acceleration [domain units/s^2]. Negative reverses the direction. For drag, the damping coefficient [1/s] (0 or more).");
    reflector.FloatRange("radius", force.radius, 0.0f, 4.0f);
    reflector.Tooltip("Influence radius. 0 applies uniformly to the whole domain.");
    FloatRangeIf(reflector, "falloff_power", force.falloffPower, {0.1f, 8.0f}, force.radius > 0.0f,
                 "influence = (1 - distance/radius)^falloff_power");
    const bool isNoise = force.type == FluidForceType::Noise;
    FloatRangeIf(reflector, "noise_frequency", force.noiseFrequency, {0.1f, 32.0f}, isNoise, "Number of peaks per domain width.");
    FloatRangeIf(reflector, "noise_speed", force.noiseSpeed, {0.0f, 10.0f}, isNoise, "Speed at which the noise scrolls.");
    reflector.FloatRange("start_time", force.startTime, 0.0f, 60.0f);
    reflector.FloatRange("duration", force.duration, 0.0f, 60.0f);
    reflector.Tooltip("0 stays in effect forever.");
    ReflectMotion(force.motion, reflector);
    ReflectAmount(force.amount, "Multiplier applied to strength. 1 if there are no keys.", reflector);
}

void ReflectCollider(FluidCollider& collider, bool isLiquid, scene::IReflector& reflector)
{
    reflector.Field("enabled", collider.enabled);
    reflector.Field("name", collider.name);
    ReflectEnum(reflector, "shape", collider.shape, labels::COLLIDER_SHAPE);
    reflector.Tooltip("sphere: size.x = radius / box: size = half extent per axis (no rotation) / "
              "plane: a plane through center with direction as its normal; everything behind it is solid / "
              "capsule: size.x = radius, size.y = half length of the core (hemispherical ends) / cylinder: size.x = radius, size.y = half height");
    reflector.Field("center", collider.center);
    reflector.Tooltip("Coordinates normalized to [-1,1] on each axis of the domain.");
    const bool isPlane = collider.shape == FluidColliderShape::Plane;
    const bool isSegmentShape =
        collider.shape == FluidColliderShape::Capsule || collider.shape == FluidColliderShape::Cylinder;
    reflector.FieldIf("size", collider.size, !isPlane,
              isSegmentShape ? "size.x = radius, size.y = half length along the axis (size.z is ignored)"
                      : "sphere: size.x = radius / box: half extent per axis");
    reflector.FieldIf("direction", collider.direction, isPlane || isSegmentShape,
              isSegmentShape ? "Axis direction. Length is ignored (0 means up)." : "Plane normal. The fluid is on this side (length is ignored).");
    FloatRangeIf(reflector, "friction", collider.friction, {0.0f, 2.0f}, isLiquid, "How strongly velocity along the surface is reduced.");
    reflector.FloatRange("start_time", collider.startTime, 0.0f, 60.0f);
    reflector.FloatRange("duration", collider.duration, 0.0f, 60.0f);
    reflector.Tooltip("0 stays forever.");
    ReflectMotion(collider.motion, reflector);
}

void ReflectRamp(const char* name, FluidColorRamp& ramp, bool isVisible, const char* positionTooltip,
                 scene::IReflector& reflector)
{
    reflector.BeginField(name, name);
    reflector.SetFieldVisible(isVisible);
    // 点の数は GPU / 3D の Ramp と同じ 4 で固定。足し引きさせない。
    reflector.SetFixedList(true);
    const std::size_t count = (std::min)(reflector.BeginObjectList(name, ramp.stops.size()), ramp.stops.size());
    // 保存キーは «次の BeginField まで» 残る。戻さないと要素の color / position が Ramp の名で記録される。
    reflector.EndField();
    for (std::size_t index = 0; index < count; ++index) {
        FluidColorStop& stop = ramp.stops[index];
        reflector.BeginObjectElement(index);
        // ColorField にしないのは、カラーピッカーが 1 を超える値 (HDR の芯) を丸めてしまうため。
        reflector.Field("color", stop.color);
        reflector.Tooltip("Linear (HDR allowed)");
        reflector.FloatRange("position", stop.position, 0.0f, 1.0f);
        reflector.Tooltip(positionTooltip);
        reflector.EndObjectElement();
    }
    (void)reflector.EndObjectList();
}

void ReflectRender(FluidRenderSettings& renderSettings, bool isLiquid, scene::IReflector& reflector)
{
    ReflectEnum(reflector, "shading", renderSettings.shading, labels::SHADING);
    reflector.ColorField("smoke_color", renderSettings.smokeColor);
    reflector.ColorField("shadow_color", renderSettings.shadowColor);
    reflector.FloatRange("opacity", renderSettings.opacity, 0.0f, 50.0f);
    reflector.FloatRange("self_shadow", renderSettings.selfShadow, 0.0f, 20.0f);
    reflector.Field("light_direction", renderSettings.lightDirection);
    reflector.FloatRange("detail_strength", renderSettings.detailStrength, 0.0f, 1.0f);
    reflector.FloatRange("detail_scale", renderSettings.detailScale, 1.0f, 64.0f);
    reflector.FloatRange("fire_kelvin", renderSettings.fireKelvin, 500.0f, 6000.0f);
    reflector.FloatRange("fire_intensity", renderSettings.fireIntensity, 0.0f, 10.0f);
    reflector.Field("use_emission_ramp", renderSettings.useEmissionRamp);
    reflector.Tooltip("Temperature (0-1) -> emission color decided by emission_ramp. If false, fire uses blackbody and glow uses smoke_color.");
    ReflectRamp("emission_ramp", renderSettings.emissionRamp, renderSettings.useEmissionRamp,
                "Where it sits in temperature (0-1). Keep in ascending order.", reflector);
    reflector.Field("use_albedo_ramp", renderSettings.useAlbedoRamp);
    reflector.Tooltip("The source's color_key (0-1) -> base color of smoke / liquid decided by albedo_ramp. "
              "If false, a single color: smoke_color (emission color for glow) / liquid_color.");
    ReflectRamp("albedo_ramp", renderSettings.albedoRamp, renderSettings.useAlbedoRamp,
                "Where it sits in color_key (0-1). Keep in ascending order.", reflector);
    reflector.ColorField("liquid_color", renderSettings.liquidColor);
    reflector.FloatRange("liquid_radius_scale", renderSettings.liquidRadiusScale, 0.5f, 6.0f);
    reflector.FloatRange("liquid_threshold", renderSettings.liquidThreshold, 0.05f, 2.0f);
    reflector.FloatRange("specular", renderSettings.specular, 0.0f, 2.0f);
    FloatRangeIf(reflector, "liquid_softness", renderSettings.liquidSoftness, {0.005f, 0.5f}, isLiquid, "3D liquid surface: edge softness (density width).");
    FloatRangeIf(reflector, "liquid_extinction", renderSettings.liquidExtinction, {0.0f, 200.0f}, isLiquid,
                 "3D liquid surface: thickness. Larger is more opaque (blood), smaller is more transparent (water).");
    FloatRangeIf(reflector, "liquid_gloss", renderSettings.liquidGloss, {1.0f, 512.0f}, isLiquid, "3D liquid surface: sharpness of specular reflection.");
    FloatRangeIf(reflector, "liquid_fresnel", renderSettings.liquidFresnel, {0.0f, 0.2f}, isLiquid, "3D liquid surface: reflectance viewed head-on (water 0.02).");
}

void ReflectOutput(FluidOutputSettings& output, scene::IReflector& reflector)
{
    reflector.IntRange("frame_size", output.frameSize, 16, 1024);
    reflector.IntRange("columns", output.columns, 1, 32);
    reflector.IntRange("rows", output.rows, 1, 32);
    reflector.IntRange("supersampling", output.supersampling, 1, 4);
    reflector.FloatRange("duration", output.duration, 0.05f, 30.0f);
    reflector.FloatRange("warmup", output.warmup, 0.0f, 30.0f);
    reflector.IntRange("substeps", output.substeps, 1, 16);
    reflector.Field("loop", output.loop);
    reflector.FloatRange("loop_blend_fraction", output.loopBlendFraction, 0.0f, 0.5f);
    reflector.Field("motion_vectors", output.motionVectors);
    reflector.Field("vector_field", output.vectorField);
    reflector.IntRange("vector_field_resolution", output.vectorFieldResolution, 8, 64);
    reflector.Field("vector_field_extents", output.vectorFieldExtents);
}

void ReflectBake(FluidBakeSettings& bake, scene::IReflector& reflector)
{
    ReflectEnum(reflector, "mode", bake.mode, labels::BAKE_MODE);
    reflector.Tooltip("2d uses the .fluid Bake (2D solver); 3d uses the Volume Flipbook Baker (solved in 3D and ray-marched).");
    reflector.IntRange("volume_resolution", bake.volumeResolution, 16, 160);
    reflector.Tooltip("Side length of the 3D grid. Up to 160 on GPU, 96 on CPU.");
    reflector.IntRange("ray_steps", bake.raySteps, 32, 512);
    reflector.Tooltip("Samples per view ray. About twice volume_resolution is a good guide (leaving it fixed means raising the grid does not change the image).");
    reflector.IntRange("shadow_steps", bake.shadowSteps, 4, 64);
    reflector.Tooltip("Samples for the shadow march. Raising it reduces shadow banding, but bake time grows with the product with ray_steps.");
    ReflectEnum(reflector, "solver", bake.solver, labels::BAKE_SOLVER);
    reflector.Tooltip("Solver used in 3D. For liquids, gpu is the GPU particle solver (newly under validation; liquid presets use cpu).");
    reflector.FloatRange("density_scale", bake.densityScale, 0.01f, 20.0f);
    reflector.IntRange("scattering_octaves", bake.scatteringOctaves, 1, 8);
    reflector.FloatRange("sky_occlusion", bake.skyOcclusion, 0.0f, 1.0f);
    reflector.Field("blackbody_emission", bake.blackbodyEmission);
    reflector.FloatRange("blackbody_min_kelvin", bake.blackbodyMinKelvin, 500.0f, 15000.0f);
    reflector.FloatRange("blackbody_max_kelvin", bake.blackbodyMaxKelvin, 500.0f, 15000.0f);
    reflector.Field("six_way_lightmaps", bake.sixWayLightmaps);
    reflector.FloatRange("light_yaw_degrees", bake.lightYawDegrees, -180.0f, 180.0f);
    reflector.FloatRange("light_pitch_degrees", bake.lightPitchDegrees, -10.0f, 90.0f);
    reflector.ColorField("light_color", bake.lightColor);
    reflector.ColorField("ambient", bake.ambient);
    reflector.FloatRange("extinction", bake.extinction, 0.0f, 100.0f);
    reflector.FloatRange("anisotropy", bake.anisotropy, -0.95f, 0.95f);
    reflector.FloatRange("emission_intensity", bake.emissionIntensity, 0.0f, 100.0f);
    reflector.FloatRange("exposure", bake.exposure, 0.01f, 8.0f);
    reflector.FloatRange("camera_yaw_degrees", bake.cameraYawDegrees, -180.0f, 180.0f);
    reflector.FloatRange("half_extent", bake.halfExtent, 0.05f, 4.0f);
}

} // namespace

void ReflectFluidRecipe(FluidRecipe& recipe, scene::IReflector& reflector)
{
    reflector.Group("Recipe");
    ReflectEnum(reflector, "kind", recipe.kind, labels::KIND.names);
    // IReflector に符号なしの Field は無い。読むだけのリフレクタで値を壊さないよう、変わったときだけ書き戻す。
    int seed = static_cast<int>(recipe.seed);
    reflector.Field("seed", seed);
    if (seed != static_cast<int>(recipe.seed)) {
        recipe.seed = static_cast<uint32_t>((std::max)(seed, 0));
    }
    // kind の読み替えで意味の変わる項目 (気体の注入量 / 液体の撃ち出し数) だけを出し分ける。
    const bool isLiquid = IsLiquidKind(recipe.kind);

    reflector.Group("Gas");
    reflector.BeginObject("gas");
    ReflectGas(recipe.gas, reflector);
    reflector.EndObject();

    reflector.Group("Liquid");
    reflector.BeginObject("liquid");
    ReflectLiquid(recipe.liquid, reflector);
    reflector.EndObject();

    reflector.Group("Sources");
    ReflectList(reflector, "source", recipe.sources, static_cast<std::size_t>(kMaxFluidSources),
                [&reflector, isLiquid](FluidSource& source) { ReflectSource(source, isLiquid, reflector); });

    reflector.Group("Forces");
    ReflectList(reflector, "force", recipe.forces, static_cast<std::size_t>(kMaxFluidForces),
                [&reflector](FluidForce& force) { ReflectForce(force, reflector); });

    reflector.Group("Colliders");
    ReflectList(reflector, "collider", recipe.colliders, static_cast<std::size_t>(kMaxFluidColliders),
                [&reflector, isLiquid](FluidCollider& collider) { ReflectCollider(collider, isLiquid, reflector); });

    reflector.Group("Render");
    reflector.BeginObject("render");
    ReflectRender(recipe.render, isLiquid, reflector);
    reflector.EndObject();

    reflector.Group("Output");
    reflector.BeginObject("output");
    ReflectOutput(recipe.output, reflector);
    reflector.EndObject();

    reflector.Group("Bake");
    reflector.BeginObject("bake");
    ReflectBake(recipe.bake, reflector);
    reflector.EndObject();
}

} // namespace fbzz::asset
