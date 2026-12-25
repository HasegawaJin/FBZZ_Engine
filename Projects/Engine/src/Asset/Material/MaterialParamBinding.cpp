/// @file    MaterialParamBinding.cpp
/// @brief   MaterialParamBinding.hpp の実装
/// @author  Hasegawa Jin
/// @date    2026-08-22
#include <Engine/Asset/Material/MaterialParamBinding.hpp>

#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>
#include <Core/Logger/Logger.hpp>

namespace fbzz::asset {

namespace {

template<typename T>
const std::vector<T>* FindShadingCompatibleValues(
    const std::unordered_map<std::string, std::vector<T>>& values, std::string_view name)
{
    if (name == "grassShading" || name == "planarShading") {
        if (const auto it = values.find("planarShading"); it != values.end()) {
            return &it->second;
        }
        name = "grassShading";
    }
    const auto it = values.find(std::string(name));
    return it == values.end() ? nullptr : &it->second;
}

/// @note 同じ定数バッファ配置を持つ旧 Fiber シェーダーにも新キーを束縛する。
const renderer::ShaderVarDesc* FindShadingCompatibleVariable(
    const renderer::ShaderDescriptor& descriptor, std::string_view name)
{
    const auto canonical = name == "grassShading" ? std::string_view{"planarShading"} : name;
    if (const auto* variable = descriptor.FindVar(canonical)) {
        return variable;
    }
    return canonical == "planarShading" ? descriptor.FindVar("grassShading") : nullptr;
}

template<typename T>
bool ValidateValues(const renderer::ShaderVarDesc& variable, std::span<const T> values)
{
    if (!variable.IsWritable() || values.size() != variable.ValueCount()) {
        return false;
    }
    for (const T source : values) {
        const double value = static_cast<double>(source);
        if (!std::isfinite(value)) {
            return false;
        }
        switch (variable.varType) {
        case renderer::ShaderVarType::Float:
            if (std::abs(value) > std::numeric_limits<float>::max()) {
                return false;
            }
            break;
        case renderer::ShaderVarType::Int:
            if (std::trunc(value) != value || value < INT32_MIN || value > INT32_MAX) {
                return false;
            }
            break;
        case renderer::ShaderVarType::UInt:
            if (std::trunc(value) != value || value < 0 || value > UINT32_MAX) {
                return false;
            }
            break;
        case renderer::ShaderVarType::Bool:
            if (value != 0 && value != 1) {
                return false;
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

template<typename T>
bool WriteValues(const renderer::ShaderVarDesc& variable, std::span<const T> values,
                 std::span<uint8_t> destination)
{
    if (!ValidateValues(variable, values)) {
        return false;
    }
    if (variable.elements && variable.arrayStride == 0) {
        return false;
    }
    for (uint32_t i = 0; i < values.size(); ++i) {
        const uint64_t offset = variable.ValueOffset(i);
        if (offset < variable.offset || offset + 4 > destination.size()
            || offset + 4 > static_cast<uint64_t>(variable.offset) + variable.size) {
            return false;
        }
    }
    for (uint32_t i = 0; i < values.size(); ++i) {
        auto* target = destination.data() + variable.ValueOffset(i);
        if (variable.varType == renderer::ShaderVarType::Float) {
            const float value = static_cast<float>(values[i]);
            std::memcpy(target, &value, sizeof(value));
        } else if (variable.varType == renderer::ShaderVarType::Int) {
            const int32_t value = static_cast<int32_t>(values[i]);
            std::memcpy(target, &value, sizeof(value));
        } else {
            const uint32_t value = static_cast<uint32_t>(values[i]);
            std::memcpy(target, &value, sizeof(value));
        }
    }
    return true;
}

template<typename T>
void ApplyValues(const renderer::ShaderVarDesc& variable, const std::vector<T>& values,
                 std::vector<uint8_t>& data)
{
    // 旧 .mat の短い float ベクトルは未指定成分を保持する。配列・行列は要素数を厳密に扱う。
    bool written = false;
    if (variable.IsWritable() && variable.varType == renderer::ShaderVarType::Float
        && !variable.elements && variable.varClass != renderer::ShaderVarClass::Matrix
        && !values.empty() && values.size() < variable.ValueCount()) {
        std::array<double, 4> converted{};
        for (size_t i = 0; i < values.size(); ++i) {
            converted[i] = static_cast<double>(values[i]);
        }
        for (uint32_t i = static_cast<uint32_t>(values.size()); i < variable.ValueCount(); ++i) {
            const uint64_t offset = variable.ValueOffset(i);
            if (offset + 4 > data.size()) {
                return;
            }
            float value = 0;
            std::memcpy(&value, data.data() + offset, sizeof(value));
            converted[i] = value;
        }
        written = WriteValues(variable, std::span<const double>(converted.data(), variable.ValueCount()), data);
    } else {
        written = WriteValues(variable, std::span<const T>(values), data);
    }
    if (!written)
        FBZZ_LOG_WARN("Material parameter rejected (type/count/range/layout): %s", variable.name.c_str());
}
}

bool ValidateMaterialValues(const renderer::ShaderVarDesc& variable, std::span<const double> values)
{
    return ValidateValues(variable, values);
}

bool ValidateMaterialValues(const renderer::ShaderVarDesc& variable, std::span<const float> values)
{
    return ValidateValues(variable, values);
}

bool ValidateMaterialValues(const renderer::ShaderVarDesc& variable, std::span<const int64_t> values)
{
    return ValidateValues(variable, values);
}

bool WriteMaterialValues(const renderer::ShaderVarDesc& variable, std::span<const double> values,
                         std::span<uint8_t> destination)
{
    return WriteValues(variable, values, destination);
}

const std::vector<float>* FindMaterialParam(const MaterialAssetAuthoring& asset,
                                            std::string_view shaderVarName)
{
    if (shaderVarName == "grassShading" || shaderVarName == "planarShading") {
        return FindShadingCompatibleValues(asset.params, shaderVarName);
    }
    auto it = asset.params.find(std::string(shaderVarName));
    if (it != asset.params.end()) {
        return &it->second;
    }

    // snake_case 別名 (手書き .mat 向け)
    if (shaderVarName == "normalStrength") {
        it = asset.params.find("normal_strength");
    } else if (shaderVarName == "emissiveColor") {
        it = asset.params.find("emissive_color");
    } else if (shaderVarName == "emissiveScale") {
        it = asset.params.find("emissive_scale");
    } else if (shaderVarName == "clearcoatRoughness") {
        it = asset.params.find("clearcoat_roughness");
    } else if (shaderVarName == "sheenColor") {
        it = asset.params.find("sheen_color");
    }

    return it != asset.params.end() ? &it->second : nullptr;
}

namespace {

/// @brief シェーダーの全変数の既定値を書く。float は 1、それ以外は 0、行列は単位行列にする。
/// @param[in] desc シェーダーの変数記述。
/// @param[in,out] paramData 定数バッファの内容。
void InitAllVarDefaults(const renderer::ShaderDescriptor& desc, std::vector<uint8_t>& paramData)
{
    // シェーダーの全 float 変数をまず 1.0f で初期化する。未知のカスタムパラメータが
    // 0 のままだと乗算スケール系変数が非表示になるため。1.0f は乗算の単位元であり、
    // 加算オフセット (uvOffset 等) は次ステップで 0 に上書きされる。
    for (const auto& v : desc.vars) {
        if (!v.IsWritable()) {
            continue;
        }
        for (uint32_t i = 0; i < v.ValueCount(); ++i) {
            const uint64_t offset = v.ValueOffset(i);
            if (offset + 4 > paramData.size() || offset + 4 > static_cast<uint64_t>(v.offset) + v.size) {
                break;
            }
            float value = v.varType == renderer::ShaderVarType::Float ? 1.0f : 0.0f;
            if (v.varClass == renderer::ShaderVarClass::Matrix) {
                const uint32_t component = i % (v.rows * v.columns);
                value = component / v.columns == component % v.columns ? 1.0f : 0.0f;
            }
            if (v.varType == renderer::ShaderVarType::Float) {
                std::memcpy(paramData.data() + offset, &value, sizeof(value));
            }
            else {
                const uint32_t integer = static_cast<uint32_t>(value);
                std::memcpy(paramData.data() + offset, &integer, sizeof(integer));
            }
        }
    }
}

/// @brief 既定値を書き込む float 変数の形。
enum class DefaultVarShape {
    Scalar, ///< スカラー float。
    Vector2, ///< 2 成分の float ベクトル。
    Vector3, ///< 3 成分以上の float ベクトル (先頭 3 成分へ書く)。
};

/// @brief 名前で見つけた float 変数が期待する形なら、既定値を書く。形が違えば何もしない。
/// @param[in] desc シェーダーの変数記述。
/// @param[in,out] paramData 定数バッファの内容。
/// @param[in] name 変数名。
/// @param[in] shape 期待する変数の形。
/// @param[in] value 書き込む値 (shape の成分数ぶん)。
void SetDefaultFloats(const renderer::ShaderDescriptor& desc, std::vector<uint8_t>& paramData,
                      std::string_view name, DefaultVarShape shape, const float* value)
{
    const auto* v = desc.FindVar(name);
    if (!v || !v->IsWritable() || v->elements || v->varType != renderer::ShaderVarType::Float) {
        return;
    }
    uint32_t count = 1;
    bool shapeMatches = v->varClass == renderer::ShaderVarClass::Scalar && v->columns == 1;
    if (shape == DefaultVarShape::Vector2) {
        count = 2;
        shapeMatches = v->varClass == renderer::ShaderVarClass::Vector && v->columns == 2;
    }
    else if (shape == DefaultVarShape::Vector3) {
        count = 3;
        shapeMatches = v->varClass == renderer::ShaderVarClass::Vector && v->columns >= 3;
    }
    if (!shapeMatches || v->offset + count * sizeof(float) > static_cast<uint32_t>(paramData.size())) {
        return;
    }
    std::memcpy(paramData.data() + v->offset, value, count * sizeof(float));
}

} // namespace

void InitDefaultMaterialParams(const renderer::ShaderDescriptor& desc,
                               std::vector<uint8_t>& paramData)
{
    InitAllVarDefaults(desc, paramData);

    // Step 2: 標準 PBR パラメータを正しいデフォルト値で上書きする。
    auto setFloat = [&](std::string_view name, float value) {
        SetDefaultFloats(desc, paramData, name, DefaultVarShape::Scalar, &value);
    };
    auto setFloat2 = [&](std::string_view name, const float value[2]) {
        SetDefaultFloats(desc, paramData, name, DefaultVarShape::Vector2, value);
    };
    auto setFloat3 = [&](std::string_view name, const float value[3]) {
        SetDefaultFloats(desc, paramData, name, DefaultVarShape::Vector3, value);
    };

    const float uvTiling[2] = { 1.0f, 1.0f };
    const float uvOffset[2] = { 0.0f, 0.0f };

    const float white3[3] = { 1.0f, 1.0f, 1.0f };
    setFloat("metallic",       0.0f);
    setFloat("roughness",      0.65f);
    // 拡張 PBR ローブは既定で無効にする。1.0f のままだと既存マテリアルの見た目と
    // エネルギー配分が変わるため、明示的に有効化された場合だけ Forward へ送る。
    setFloat("clearcoat",             0.0f);
    setFloat("clearcoatRoughness",    0.10f);
    setFloat("sheen",                 0.0f);
    setFloat("anisotropy",             0.0f);
    setFloat3("sheenColor",           white3);
    setFloat("emissiveScale",  0.0f);
    setFloat2("uvTiling",      uvTiling);
    setFloat2("uvOffset",      uvOffset);
    setFloat("alphaCutoff",    0.5f);
    setFloat("parallaxDepth",  0.0f);
    // 汎用floatの既定1は「裏面の法線をそのまま使う」になる。既存の材質と同じ反転を既定にする。
    setFloat("backfaceNormal", 0.0f);
    // 葉の変形は明示的なopt-in。汎用floatの既定1を残すと幹・石までモデル空間で1m揺れる。
    setFloat("leafWindStrength", 0.0f);
    setFloat("leafWindFrequency", 1.0f);
    setFloat("leafWindRootHeight", 0.0f);
    setFloat3("emissiveColor", white3);
}

void ApplyMaterialAssetParams(const MaterialAssetAuthoring& asset,
                              const renderer::ShaderDescriptor& desc,
                              std::vector<uint8_t>& paramData)
{
    for (const auto& v : desc.vars) {
        if (const auto* values = FindShadingCompatibleValues(asset.integerParams, v.name)) {
            ApplyValues(v, *values, paramData);
            continue;
        }
        const auto* values = FindMaterialParam(asset, v.name);
        if (!values || values->empty()) {
            continue;
        }
        ApplyValues(v, *values, paramData);
    }
}

void ApplyMaterialParamOverrides(
    const std::unordered_map<std::string, std::vector<float>>& overrides,
    const renderer::ShaderDescriptor& desc,
    std::vector<uint8_t>& paramData)
{
    for (const auto& [name, values] : overrides) {
        if (values.empty()) {
            continue;
        }
        if (name == "grassShading" && overrides.contains("planarShading")) {
            continue;
        }
        const auto* v = FindShadingCompatibleVariable(desc, name);
        if (v) {
            ApplyValues(*v, values, paramData);
        }
    }
}

void ApplyMaterialIntegerOverrides(
    const std::unordered_map<std::string, std::vector<int64_t>>& overrides,
    const renderer::ShaderDescriptor& desc, std::vector<uint8_t>& paramData)
{
    for (const auto& [name, values] : overrides) {
        if (name == "grassShading" && overrides.contains("planarShading")) {
            continue;
        }
        if (const auto* variable = FindShadingCompatibleVariable(desc, name)) {
            ApplyValues(*variable, values, paramData);
        }
    }
}

std::array<std::string, kMaterialTextureSlotNames.size()>
ResolveMaterialTexturePaths(const MaterialAssetAuthoring& asset)
{
    std::array<std::string, kMaterialTextureSlotNames.size()> paths{};
    for (size_t i = 0; i < kMaterialTextureSlotNames.size(); ++i) {
        const auto it = asset.textures.find(kMaterialTextureSlotNames[i]);
        paths[i] = it != asset.textures.end() ? it->second : std::string{};
    }
    return paths;
}

/// @pre 戻り値は次の編集や再読込までの借用。コールバックをまたぐ場合は ReadAuthoring の戻り値を保持し、値を受け取るオーバーロードを使う。
const std::vector<float>* FindMaterialParam(const MaterialAsset& asset, std::string_view name)
{
    return FindMaterialParam(asset.Authoring(), name);
}

void ApplyMaterialAssetParams(const MaterialAsset& asset, const renderer::ShaderDescriptor& descriptor,
    std::vector<uint8_t>& destination)
{
    const auto snapshot = asset.ReadAuthoring();
    if (snapshot) {
        ApplyMaterialAssetParams(snapshot->Data(), descriptor, destination);
    }
}

std::array<std::string, kMaterialTextureSlotNames.size()> ResolveMaterialTexturePaths(const MaterialAsset& asset)
{
    const auto snapshot = asset.ReadAuthoring();
    return snapshot ? ResolveMaterialTexturePaths(snapshot->Data()) : std::array<std::string, kMaterialTextureSlotNames.size()>{};
}

} // namespace fbzz::asset
