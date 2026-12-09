/// @file    FluidRecipeCodec.cpp
/// @brief   .fluid の TOML 読み書きと旧形式の移行。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>

#include "FluidRecipeLabels.hpp"

#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

using namespace fbzz::fluid;
namespace labels = fluid_recipe_labels;

using NodeView = toml::node_view<const toml::node>;

/// @note 版 1 は発生源を [[gas_source]] / [[liquid_emitter]] に分けて保存する。
constexpr int64_t FORMAT_VERSION = 2;

template <typename Enum, std::size_t LABEL_COUNT>
const char* LabelForEnum(Enum value, const char* const (&labels)[LABEL_COUNT])
{
    const auto index = static_cast<std::size_t>(value);
    return labels[index < LABEL_COUNT ? index : 0];
}

/// @note 知らない名前は既定 (添字 0) に落とす。新しい版で増えた種類を古いビルドで開いても読めるようにする。
template <typename Enum, std::size_t LABEL_COUNT>
Enum EnumFromLabel(std::string_view name, const char* const (&labels)[LABEL_COUNT])
{
    for (std::size_t index = 0; index < LABEL_COUNT; ++index)
        if (name == labels[index]) {
            return static_cast<Enum>(index);
        }
    return static_cast<Enum>(0);
}

/// @brief float を «最短往復» の double にする。
/// @note 素の static_cast だと 0.1f が 0.10000000149011612 と書き出され、読んで書き戻すだけで
/// @note .fluid の行が汚れ、AI の 1 項目修正が無関係な行まで動かして見え «同じレシピなら同じ
/// @note バイト列» も崩れる。float として読み戻せる最短の 10 進へ畳んでから書く。
double NormalizedDouble(float value)
{
    char buffer[32]{};
    const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (written.ec != std::errc{}) {
        return static_cast<double>(value);
    }
    double parsedValue = 0.0;
    const auto parsed = std::from_chars(buffer, written.ptr, parsedValue);
    return parsed.ec == std::errc{} ? parsedValue : static_cast<double>(value);
}

toml::array WriteVector3(const math::Vector3& value)
{
    return toml::array{ NormalizedDouble(value.x), NormalizedDouble(value.y), NormalizedDouble(value.z) };
}

toml::array WriteVector4(const math::Vector4& value)
{
    return toml::array{ NormalizedDouble(value.x), NormalizedDouble(value.y),
                        NormalizedDouble(value.z), NormalizedDouble(value.w) };
}

math::Vector3 ReadVector3(NodeView view, const math::Vector3& fallback)
{
    const toml::array* array = view.as_array();
    if (array == nullptr || array->size() < 3) {
        return fallback;
    }
    return { static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
             static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
             static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z))) };
}

math::Vector4 ReadVector4(NodeView view, const math::Vector4& fallback)
{
    const toml::array* array = view.as_array();
    if (array == nullptr || array->size() < 4) {
        return fallback;
    }
    return { static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
             static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
             static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z))),
             static_cast<float>((*array)[3].value_or(static_cast<double>(fallback.w))) };
}

/// @note 欠けたキーは今の値のまま残す。古い .fluid に新しい設定が無くても既定値で開ける。
class TomlFieldReader {
public:
    explicit TomlFieldReader(NodeView table) : m_table(table) {}

    void Float(const char* key, float& value) const
    {
        value = static_cast<float>(m_table[key].value_or(static_cast<double>(value)));
    }
    void Int(const char* key, int& value) const
    {
        value = static_cast<int>(m_table[key].value_or(static_cast<int64_t>(value)));
    }
    void Bool(const char* key, bool& value) const { value = m_table[key].value_or(value); }
    void Text(const char* key, std::string& value) const
    {
        if (const auto text = m_table[key].value<std::string>()) {
            value = *text;
        }
    }
    void Vec3(const char* key, math::Vector3& value) const { value = ReadVector3(m_table[key], value); }
    void Vec4(const char* key, math::Vector4& value) const { value = ReadVector4(m_table[key], value); }

    template <typename Enum, std::size_t LABEL_COUNT>
    void EnumValue(const char* key, Enum& value, const char* const (&labels)[LABEL_COUNT]) const
    {
        const auto label = m_table[key].value_or(std::string(LabelForEnum(value, labels)));
        value = EnumFromLabel<Enum>(label, labels);
    }

private:
    NodeView m_table; ///< 読み取り対象のテーブル。
};

struct TomlFieldWriter {
    toml::table table; ///< 書き出し先のテーブル。
    void Float(const char* key, float value) { table.insert(key, NormalizedDouble(value)); }
    void Int(const char* key, int value) { table.insert(key, static_cast<int64_t>(value)); }
    void Bool(const char* key, bool value) { table.insert(key, value); }
    void Text(const char* key, const std::string& value) { table.insert(key, value); }
    void Vec3(const char* key, const math::Vector3& value) { table.insert(key, WriteVector3(value)); }
    void Vec4(const char* key, const math::Vector4& value) { table.insert(key, WriteVector4(value)); }

    template <typename Enum, std::size_t LABEL_COUNT>
    void EnumValue(const char* key, Enum value, const char* const (&labels)[LABEL_COUNT])
    {
        table.insert(key, std::string(LabelForEnum(value, labels)));
    }
};

/// @note 表の配列を maxCount 個まで読む。表でない要素は飛ばす。
template <typename T, typename ReadElement>
void ReadTableArray(NodeView view, std::size_t maxCount, std::vector<T>& items, ReadElement readElement)
{
    const toml::array* array = view.as_array();
    if (array == nullptr) {
        return;
    }
    for (const toml::node& node : *array) {
        if (items.size() >= maxCount) {
            break;
        }
        if (const toml::table* table = node.as_table()) {
            items.push_back(readElement(NodeView{ table }));
        }
    }
}

/// @brief 表の配列を書く。空なら何も書かない。
/// @note «key = []» は表の配列ではなく値の葉として読まれ、要素が無ければ項目も出さない
/// @note Reflect の一覧 (FluidRecipeBakeTests) と食い違うため。
template <typename T, typename WriteElement>
void WriteTableArray(toml::table& parent, const char* key, const std::vector<T>& items, WriteElement writeElement)
{
    if (items.empty()) {
        return;
    }
    toml::array array;
    for (const T& item : items) {
        array.push_back(writeElement(item));
    }
    parent.insert(key, std::move(array));
}

/// @brief 項目表 (Visit*) を読み取りに使う。欠けたキーは今の値のまま残る。
/// @param[in] view 読み取り対象のテーブル。
/// @param[in,out] value 読み込み先。
/// @param[in] visit 読み書き共通の項目表 (io.Float(key, 値) などを並べた関数)。
template <typename T, typename Visit>
void ReadFields(NodeView view, T& value, Visit visit)
{
    const TomlFieldReader reader{ view };
    visit(reader, value);
}

/// @brief 同じ項目表 (Visit*) を書き出しに使う。キーと順序は読み取りと常に一致する。
/// @param[in] value 書き出す値。
/// @param[in] visit 読み書き共通の項目表。
/// @return 書き出したテーブル。
template <typename T, typename Visit>
toml::table WriteFields(const T& value, Visit visit)
{
    TomlFieldWriter writer;
    visit(writer, value);
    return std::move(writer.table);
}

/// @name 項目表 (キー名と並びは .fluid の保存形式そのもの。読み書きで共有する)

constexpr auto VisitGas = [](auto& io, auto& gas) {
    io.Int("resolution", gas.resolution);
    io.Float("buoyancy", gas.buoyancy);
    io.Float("weight", gas.weight);
    io.Float("vorticity", gas.vorticity);
    io.Float("turbulence", gas.turbulence);
    io.Float("turbulence_scale", gas.turbulenceScale);
    io.Float("density_dissipation", gas.densityDissipation);
    io.Float("temperature_dissipation", gas.temperatureDissipation);
    io.Float("velocity_damping", gas.velocityDamping);
    io.Float("ignition_temperature", gas.ignitionTemperature);
    io.Float("burn_rate", gas.burnRate);
    io.Float("burn_heat", gas.burnHeat);
    io.Float("burn_smoke", gas.burnSmoke);
    io.Float("burn_expansion", gas.burnExpansion);
    io.Vec3("wind", gas.wind);
    io.Bool("floor", gas.floor);
    io.Int("pressure_iterations", gas.pressureIterations);
    io.Bool("sharp_advection", gas.sharpAdvection);
    io.Float("detail_period", gas.detailPeriod);
};

constexpr auto VisitLiquid = [](auto& io, auto& liquid) {
    io.Int("max_particles", liquid.maxParticles);
    io.Float("particle_radius", liquid.particleRadius);
    io.Float("gravity", liquid.gravity);
    io.Float("viscosity", liquid.viscosity);
    io.Float("cohesion", liquid.cohesion);
    io.Int("solver_iterations", liquid.solverIterations);
    io.Bool("floor", liquid.floor);
    io.Float("floor_height", liquid.floorHeight);
    io.Float("floor_friction", liquid.floorFriction);
    io.Float("particle_lifetime", liquid.particleLifetime);
};

constexpr auto VisitMotionKey = [](auto& io, auto& key) {
    io.Float("time", key.time);
    io.Vec3("offset", key.offset);
};

constexpr auto VisitAmountKey = [](auto& io, auto& key) {
    io.Float("time", key.time);
    io.Float("scale", key.scale);
};

constexpr auto VisitColorStop = [](auto& io, auto& stop) {
    io.Vec3("color", stop.color);
    io.Float("position", stop.position);
};

/// @note 動き・量のキー列 (motion / amount の配下) は含まない。
constexpr auto VisitSource = [](auto& io, auto& source) {
    io.Bool("enabled", source.enabled);
    io.Text("name", source.name);
    io.EnumValue("shape", source.shape, labels::SOURCE_SHAPE);
    io.Vec3("center", source.center);
    io.Vec3("size", source.size);
    io.Vec3("direction", source.direction);
    io.Text("texture", source.texture);
    io.Float("density", source.density);
    io.Float("temperature", source.temperature);
    io.Float("fuel", source.fuel);
    io.Float("noise", source.noise);
    io.Vec3("velocity", source.velocity);
    io.Float("start_time", source.startTime);
    io.Float("duration", source.duration);
    io.Float("color_key", source.colorKey);
    io.Float("spread", source.spread);
    io.Int("count", source.count);
};

constexpr auto VisitForce = [](auto& io, auto& force) {
    io.Bool("enabled", force.enabled);
    io.Text("name", force.name);
    io.EnumValue("type", force.type, labels::FORCE_TYPE);
    io.Vec3("center", force.center);
    io.Vec3("direction", force.direction);
    io.Float("strength", force.strength);
    io.Float("radius", force.radius);
    io.Float("falloff_power", force.falloffPower);
    io.Float("noise_frequency", force.noiseFrequency);
    io.Float("noise_speed", force.noiseSpeed);
    io.Float("start_time", force.startTime);
    io.Float("duration", force.duration);
};

constexpr auto VisitCollider = [](auto& io, auto& collider) {
    io.Bool("enabled", collider.enabled);
    io.Text("name", collider.name);
    io.EnumValue("shape", collider.shape, labels::COLLIDER_SHAPE);
    io.Vec3("center", collider.center);
    io.Vec3("size", collider.size);
    io.Vec3("direction", collider.direction);
    io.Float("friction", collider.friction);
    io.Float("start_time", collider.startTime);
    io.Float("duration", collider.duration);
};

/// @note 色ランプ (emission_ramp / albedo_ramp) は含まない。
constexpr auto VisitRender = [](auto& io, auto& renderSettings) {
    io.EnumValue("shading", renderSettings.shading, labels::SHADING);
    io.Vec4("smoke_color", renderSettings.smokeColor);
    io.Vec4("shadow_color", renderSettings.shadowColor);
    io.Float("opacity", renderSettings.opacity);
    io.Float("self_shadow", renderSettings.selfShadow);
    io.Vec3("light_direction", renderSettings.lightDirection);
    io.Float("detail_strength", renderSettings.detailStrength);
    io.Float("detail_scale", renderSettings.detailScale);
    io.Float("fire_kelvin", renderSettings.fireKelvin);
    io.Float("fire_intensity", renderSettings.fireIntensity);
    io.Bool("use_emission_ramp", renderSettings.useEmissionRamp);
    io.Bool("use_albedo_ramp", renderSettings.useAlbedoRamp);
    io.Vec4("liquid_color", renderSettings.liquidColor);
    io.Float("liquid_radius_scale", renderSettings.liquidRadiusScale);
    io.Float("liquid_threshold", renderSettings.liquidThreshold);
    io.Float("specular", renderSettings.specular);
    io.Float("liquid_softness", renderSettings.liquidSoftness);
    io.Float("liquid_extinction", renderSettings.liquidExtinction);
    io.Float("liquid_gloss", renderSettings.liquidGloss);
    io.Float("liquid_fresnel", renderSettings.liquidFresnel);
};

constexpr auto VisitOutput = [](auto& io, auto& output) {
    io.Int("frame_size", output.frameSize);
    io.Int("columns", output.columns);
    io.Int("rows", output.rows);
    io.Int("supersampling", output.supersampling);
    io.Float("duration", output.duration);
    io.Float("warmup", output.warmup);
    io.Int("substeps", output.substeps);
    io.Bool("loop", output.loop);
    io.Float("loop_blend_fraction", output.loopBlendFraction);
    io.Bool("motion_vectors", output.motionVectors);
    io.Bool("vector_field", output.vectorField);
    io.Int("vector_field_resolution", output.vectorFieldResolution);
    io.Vec3("vector_field_extents", output.vectorFieldExtents);
};

constexpr auto VisitBake = [](auto& io, auto& bake) {
    io.EnumValue("mode", bake.mode, labels::BAKE_MODE);
    io.Int("volume_resolution", bake.volumeResolution);
    io.Int("ray_steps", bake.raySteps);
    io.Int("shadow_steps", bake.shadowSteps);
    io.EnumValue("solver", bake.solver, labels::BAKE_SOLVER);
    io.Float("density_scale", bake.densityScale);
    io.Int("scattering_octaves", bake.scatteringOctaves);
    io.Float("sky_occlusion", bake.skyOcclusion);
    io.Bool("blackbody_emission", bake.blackbodyEmission);
    io.Float("blackbody_min_kelvin", bake.blackbodyMinKelvin);
    io.Float("blackbody_max_kelvin", bake.blackbodyMaxKelvin);
    io.Bool("six_way_lightmaps", bake.sixWayLightmaps);
    io.Float("light_yaw_degrees", bake.lightYawDegrees);
    io.Float("light_pitch_degrees", bake.lightPitchDegrees);
    io.Vec3("light_color", bake.lightColor);
    io.Vec3("ambient", bake.ambient);
    io.Float("extinction", bake.extinction);
    io.Float("anisotropy", bake.anisotropy);
    io.Float("emission_intensity", bake.emissionIntensity);
    io.Float("exposure", bake.exposure);
    io.Float("camera_yaw_degrees", bake.cameraYawDegrees);
    io.Float("half_extent", bake.halfExtent);
};

/// @name 部品 (発生源・力・動き)

void ReadMotion(NodeView view, FluidMotion& motion)
{
    ReadFields(view, motion, [](const auto& io, auto& value) { io.Bool("inherit_velocity", value.inheritVelocity); });
    motion.keys.clear();
    ReadTableArray(view["key"], static_cast<std::size_t>(kMaxFluidMotionKeys), motion.keys, [](NodeView element) {
        FluidMotionKey key;
        ReadFields(element, key, VisitMotionKey);
        return key;
    });
    // 評価 (SampleFluidMotion) は昇順を前提に隣のキーと補間する。手で書いたファイルの並びを信用しない。
    std::stable_sort(motion.keys.begin(), motion.keys.end(),
                     [](const FluidMotionKey& left, const FluidMotionKey& right) { return left.time < right.time; });
}

toml::table WriteMotion(const FluidMotion& motion)
{
    toml::table table = WriteFields(motion, [](auto& io, auto& value) { io.Bool("inherit_velocity", value.inheritVelocity); });
    WriteTableArray(table, "key", motion.keys, [](const FluidMotionKey& key) { return WriteFields(key, VisitMotionKey); });
    return table;
}

void ReadAmount(NodeView view, FluidAmount& amount)
{
    amount.keys.clear();
    ReadTableArray(view["key"], static_cast<std::size_t>(kMaxFluidAmountKeys), amount.keys, [](NodeView element) {
        FluidAmountKey key;
        ReadFields(element, key, VisitAmountKey);
        return key;
    });
    // 評価 (SampleFluidAmount) は昇順を前提に隣のキーと補間する。手で書いたファイルの並びを信用しない。
    std::stable_sort(amount.keys.begin(), amount.keys.end(),
                     [](const FluidAmountKey& left, const FluidAmountKey& right) { return left.time < right.time; });
}

/// @note キーが 1 つも無ければ節ごと書かない (WriteTableArray が空の配列を書かないのと同じ理由に加えて、
/// @note «倍率 1» を意味する空の [source.amount] を既存の全ファイルへ増やさないため)。
void WriteAmountInto(toml::table& parent, const FluidAmount& amount)
{
    toml::table table;
    WriteTableArray(table, "key", amount.keys, [](const FluidAmountKey& key) { return WriteFields(key, VisitAmountKey); });
    if (table.empty()) {
        return;
    }
    parent.insert("amount", std::move(table));
}

/// @brief 動き (motion) と、あれば量 (amount) を持つ部品を読む。項目表 visit は部品ごとに違う。
template <typename Part, typename Visit>
Part ReadPart(NodeView view, Visit visit)
{
    Part part;
    ReadFields(view, part, visit);
    ReadMotion(view["motion"], part.motion);
    if constexpr (requires { part.amount; }) {
        ReadAmount(view["amount"], part.amount);
    }
    return part;
}

/// @brief ReadPart と同じキー・順序で部品を書く。
template <typename Part, typename Visit>
toml::table WritePart(const Part& part, Visit visit)
{
    toml::table table = WriteFields(part, visit);
    table.insert("motion", WriteMotion(part.motion));
    if constexpr (requires { part.amount; }) {
        WriteAmountInto(table, part.amount);
    }
    return table;
}

FluidSource ReadSource(NodeView view) { return ReadPart<FluidSource>(view, VisitSource); }
toml::table WriteSource(const FluidSource& source) { return WritePart(source, VisitSource); }
FluidForce ReadForce(NodeView view) { return ReadPart<FluidForce>(view, VisitForce); }
toml::table WriteForce(const FluidForce& force) { return WritePart(force, VisitForce); }
FluidCollider ReadCollider(NodeView view) { return ReadPart<FluidCollider>(view, VisitCollider); }
toml::table WriteCollider(const FluidCollider& collider) { return WritePart(collider, VisitCollider); }

/// @name version 1 からの移行

FluidSource ReadV1GasSource(NodeView view)
{
    FluidSource source;
    const TomlFieldReader reader{ view };
    reader.EnumValue("shape", source.shape, labels::SOURCE_SHAPE);
    reader.Vec3("center", source.center);
    reader.Vec3("size", source.size);
    reader.Float("density", source.density);
    reader.Float("temperature", source.temperature);
    reader.Float("fuel", source.fuel);
    reader.Vec3("velocity", source.velocity);
    reader.Float("start_time", source.startTime);
    reader.Float("duration", source.duration);
    reader.Float("noise", source.noise);
    return source;
}

FluidSource ReadV1LiquidEmitter(NodeView view)
{
    // version 1 の液体の発生源は既定値が今の FluidSource と違う。欠けたキーを今の既定で埋めると、
    // キーを省いて書いた古いファイルが «開いただけで別の絵» になる。当時の既定から読み始める。
    FluidSource source;
    source.shape = FluidSourceShape::Sphere;
    source.center = { 0.0f, -0.6f, 0.0f };
    source.velocity = { 0.0f, 2.5f, 0.0f };
    source.spread = 0.5f;
    source.count = 600;
    source.startTime = 0.0f;
    source.duration = 0.15f;
    float radius = 0.08f;
    const TomlFieldReader reader{ view };
    reader.Vec3("position", source.center);
    reader.Float("radius", radius);
    reader.Vec3("velocity", source.velocity);
    reader.Float("spread", source.spread);
    reader.Int("count", source.count);
    reader.Float("start_time", source.startTime);
    reader.Float("duration", source.duration);
    source.size = { radius, radius, radius };
    return source;
}

void ReadRamp(NodeView view, FluidColorRamp& ramp)
{
    const toml::array* array = view.as_array();
    if (array == nullptr) {
        return;
    }
    const std::size_t count = (std::min)(array->size(), ramp.stops.size());
    for (std::size_t index = 0; index < count; ++index) {
        const toml::table* table = (*array)[index].as_table();
        if (table == nullptr) {
            continue;
        }
        ReadFields(NodeView{ table }, ramp.stops[index], VisitColorStop);
    }
    // 評価は昇順を前提に隣の点と補間する (VolumeColorRamp と同じ規則)。
    std::stable_sort(ramp.stops.begin(), ramp.stops.end(),
                     [](const FluidColorStop& left, const FluidColorStop& right) { return left.position < right.position; });
}

toml::array WriteRamp(const FluidColorRamp& ramp)
{
    toml::array array;
    for (const FluidColorStop& stop : ramp.stops) {
        array.push_back(WriteFields(stop, VisitColorStop));
    }
    return array;
}

void ReadRender(NodeView view, FluidRenderSettings& renderSettings)
{
    ReadFields(view, renderSettings, VisitRender);
    ReadRamp(view["emission_ramp"], renderSettings.emissionRamp);
    ReadRamp(view["albedo_ramp"], renderSettings.albedoRamp);
}

toml::table WriteRender(const FluidRenderSettings& renderSettings)
{
    toml::table table = WriteFields(renderSettings, VisitRender);
    table.insert("emission_ramp", WriteRamp(renderSettings.emissionRamp));
    table.insert("albedo_ramp", WriteRamp(renderSettings.albedoRamp));
    return table;
}

void ReadRecipeParts(NodeView root, int64_t version, FluidRecipe& recipe)
{
    const auto maxSources = static_cast<std::size_t>(kMaxFluidSources);
    if (version < 2) {
        // 版 1 は保存時の kind の発生源だけを移し、非表示だった発生源の混入を防ぐ。
        if (IsLiquidKind(recipe.kind)) {
            ReadTableArray(root["liquid_emitter"], maxSources, recipe.sources, ReadV1LiquidEmitter);
        } else {
            ReadTableArray(root["gas_source"], maxSources, recipe.sources, ReadV1GasSource);
        }
        return;
    }

    ReadTableArray(root["source"], maxSources, recipe.sources, ReadSource);
    ReadTableArray(root["force"], static_cast<std::size_t>(kMaxFluidForces), recipe.forces, ReadForce);
    ReadTableArray(root["collider"], static_cast<std::size_t>(kMaxFluidColliders), recipe.colliders, ReadCollider);
}

void AddEmptyKeys(toml::table& part, const char* sectionName)
{
    auto* section = part.insert(sectionName, toml::table{}).first->second.as_table();
    if (section != nullptr) {
        section->insert("key", toml::array{});
    }
}

/// @note 編集 API は空のリストやキーフレーム配列も編集先として必要とする。
void AddEditablePartDefaults(toml::table& root, const char* partName, bool hasAmount)
{
    auto* parts = root.insert(partName, toml::array{}).first->second.as_array();
    if (parts == nullptr) {
        return;
    }

    for (auto& node : *parts) {
        auto* part = node.as_table();
        if (part == nullptr) {
            continue;
        }
        AddEmptyKeys(*part, "motion");
        if (hasAmount) {
            AddEmptyKeys(*part, "amount");
        }
    }
}

} // namespace

bool LoadFluidRecipe(const std::string& absPath, FluidRecipe& outRecipe, std::string* outError)
{
    std::ifstream stream(util::path_util::FromUtf8(absPath), std::ios::binary);
    if (!stream) {
        if (outError != nullptr) {
            *outError = "Cannot open: " + absPath;
        }
        return false;
    }
    std::stringstream buffer;
    buffer << stream.rdbuf();
    return LoadFluidRecipeFromToml(buffer.str(), outRecipe, outError);
}

bool LoadFluidRecipeFromToml(std::string_view text, FluidRecipe& outRecipe, std::string* outError)
{
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
        if (outError != nullptr) {
            *outError = std::string(parsed.error().description());
        }
        return false;
    }
    const toml::table& root = parsed.table();
    const NodeView view{ &root };

    FluidRecipe recipe;
    const int64_t version = view["version"].value_or(static_cast<int64_t>(1));
    const TomlFieldReader reader{ view };
    reader.EnumValue("kind", recipe.kind, labels::KIND.names);
    recipe.seed = static_cast<uint32_t>(view["seed"].value_or(static_cast<int64_t>(recipe.seed)));
    ReadFields(view["gas"], recipe.gas, VisitGas);
    ReadFields(view["liquid"], recipe.liquid, VisitLiquid);
    ReadRender(view["render"], recipe.render);
    ReadFields(view["output"], recipe.output, VisitOutput);
    ReadFields(view["bake"], recipe.bake, VisitBake);
    ReadRecipeParts(view, version, recipe);
    outRecipe = std::move(recipe);
    return true;
}

bool SaveFluidRecipe(const std::string& absPath, const FluidRecipe& recipe)
{
    return util::file_io::WriteText(absPath, SerializeFluidRecipe(recipe));
}

std::string SerializeFluidRecipe(const FluidRecipe& recipe, bool explicitDefaults)
{
    toml::table root;
    root.insert("version", FORMAT_VERSION);
    root.insert("kind", std::string(LabelForEnum(recipe.kind, labels::KIND.names)));
    root.insert("seed", static_cast<int64_t>(recipe.seed));
    root.insert("gas", WriteFields(recipe.gas, VisitGas));
    root.insert("liquid", WriteFields(recipe.liquid, VisitLiquid));
    root.insert("render", WriteRender(recipe.render));
    root.insert("output", WriteFields(recipe.output, VisitOutput));
    root.insert("bake", WriteFields(recipe.bake, VisitBake));
    WriteTableArray(root, "source", recipe.sources, WriteSource);
    WriteTableArray(root, "force", recipe.forces, WriteForce);
    WriteTableArray(root, "collider", recipe.colliders, WriteCollider);

    if (explicitDefaults) {
        AddEditablePartDefaults(root, "source", true);
        AddEditablePartDefaults(root, "force", true);
        AddEditablePartDefaults(root, "collider", false);
    }
    std::ostringstream serializedRecipe;
    serializedRecipe << root << '\n';
    return serializedRecipe.str();
}

} // namespace fbzz::asset
