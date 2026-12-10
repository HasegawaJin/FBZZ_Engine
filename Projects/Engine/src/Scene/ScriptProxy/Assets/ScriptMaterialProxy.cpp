/// @file    ScriptMaterialProxy.cpp
/// @brief   Material 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Core/Logger/Logger.hpp>
namespace fbzz::scene {
namespace {
uint32_t ParseTextureSlot(std::string_view slot)
{
    if (slot.size() < 2 || slot[0] != 't') {
        return UINT32_MAX;
    }

    uint32_t value = 0;
    for (size_t i = 1; i < slot.size(); ++i) {
        if (slot[i] < '0' || slot[i] > '9') {
            return UINT32_MAX;
        }
        value = value * 10u + static_cast<uint32_t>(slot[i] - '0');
    }
    return value < 16u ? value : UINT32_MAX;
}


std::string_view CanonicalTextureProperty(std::string_view property)
{
    static constexpr std::string_view slots[] = {
        "albedo", "normal", "metallic", "emissive", "ao", "tex5", "tex6", "tex7"
    };
    const uint32_t slot = ParseTextureSlot(property);
    return slot < std::size(slots) ? slots[slot] : property;
}


std::string_view CanonicalMaterialProperty(std::string_view property)
{
    return property == "grassShading" ? std::string_view{"planarShading"} : property;
}

/// @note 新旧 Fiber キーを同じ型検査へ接続し、旧シェーダーの反射名も受け付ける。

const renderer::ShaderVarDesc* FindCompatibleMaterialVariable(
    const renderer::ShaderDescriptor& descriptor, std::string_view property)
{
    const auto canonical = CanonicalMaterialProperty(property);
    if (const auto* variable = descriptor.FindVar(canonical)) {
        return variable;
    }
    return canonical == "planarShading" ? descriptor.FindVar("grassShading") : nullptr;
}


template<typename T>
void NormalizeMaterialShadingOverride(std::unordered_map<std::string, std::vector<T>>& overrides)
{
    auto legacy = overrides.extract("grassShading");
    if (!legacy.empty() && !overrides.contains("planarShading")) {
        legacy.key() = "planarShading";
        overrides.insert(std::move(legacy));
    }
}


/// @note 最初に見つかった値を検証する。上書き値が無効でも、下位の既定値へ切り替えない。
template<class Read>
bool ReadStoredMaterialValues(const MaterialSlot& material, const renderer::ShaderVarDesc& variable,
    const std::string& key, Read read)
{
    const auto readValidated = [&](const auto& stored) {
        using Value = typename std::decay_t<decltype(stored)>::value_type;
        if (!asset::ValidateMaterialValues(variable, std::span<const Value>(stored))) {
            return false;
        }
        read(stored);
        return true;
    };

    // 個体の上書き、表示用の既定値、共有アセットの順に参照する。
    const auto& local = material.Authoring();
    if (const auto it = local.integerParamOverrides.find(key); it != local.integerParamOverrides.end()) {
        return readValidated(it->second);
    }
    if (const auto it = local.paramOverrides.find(key); it != local.paramOverrides.end()) {
        return readValidated(it->second);
    }
    if (const auto it = local.presentationParamDefaults.find(key); it != local.presentationParamDefaults.end()) {
        return readValidated(it->second);
    }
    const auto* shared = asset::AssetManager::Get<asset::MaterialAsset>(material.GetMaterialAsset());
    if (!shared) {
        return false;
    }
    const auto& defaults = shared->Authoring();
    if (const auto it = defaults.integerParams.find(key); it != defaults.integerParams.end()) {
        return readValidated(it->second);
    }
    if (const auto it = defaults.params.find(key); it != defaults.params.end()) {
        return readValidated(it->second);
    }
    return false;
}

} // namespace
MaterialComponent* MaterialInstance::ResolveOwner(bool ensure) const
{
    if (!m_script || !m_script->m_scene) {
        return nullptr;
    }
    GameObject* object = m_target.IsValid()
        ? m_target.Resolve(*m_script->m_scene)
        : m_script->m_gameObject;
    if (!object || !object->IsValid()) {
        return nullptr;
    }
    if (auto* material = object->GetComponent<MaterialComponent>()) {
        return material;
    }
    return ensure ? &object->AddComponent<MaterialComponent>() : nullptr;
}

/// @brief m_slot が指す MaterialSlot を解決する。ensure=true なら必要な数までスロットを伸ばす。
/// @note SkinnedMeshRenderer は 1 GameObject でモデル全体を描くため、submesh ごとのマテリアルは
/// @note 同じ GameObject 上のスロットとして並ぶ (例: «バイザーだけ光らせる» をスロット番号で行える)。

void* MaterialInstance::ResolveComponent(bool ensure) const
{
    MaterialComponent* owner = ResolveOwner(ensure);
    if (!owner) {
        return nullptr;
    }
    if (m_slot >= owner->SlotCount()) {
        if (!ensure) {
            return nullptr;
        }
        owner->ResizeSlots(static_cast<size_t>(m_slot) + 1u);
    }
    return &owner->RawSlotAt(static_cast<size_t>(m_slot));
}


bool MaterialInstance::IsValid() const
{
    return ResolveComponent(false) != nullptr;
}


struct MaterialInstance::ReflectedSlot {
    MaterialSlot* material = nullptr; ///< 反射取得後に再確認した材質スロットの非所有参照。
    const renderer::ShaderDescriptor* descriptor = nullptr; ///< シェーダーが提供する反射情報の非所有参照。
    std::string shaderPath; ///< 照合したシェーダーのパス。反射情報を取得できない場合の診断に使う。
};

MaterialSlot* MaterialInstance::ResolveAssetSlot(MaterialPropertyId property) const
{
    if (!property.IsValid() || !ResolveComponent(false)) {
        return nullptr;
    }
    auto* owner = ResolveOwner(false);
    if (!owner || !owner->SyncRawMaterialAsset(m_slot)) {
        return nullptr;
    }
    // アセットの読み込み中に所有者の状態が変わり得るため、スロットを取得し直す。
    return static_cast<MaterialSlot*>(ResolveComponent(false));
}

MaterialInstance::ReflectedSlot MaterialInstance::ResolveReflectedSlot(MaterialPropertyId property) const
{
    auto* material = ResolveAssetSlot(property);
    if (!material) {
        return {};
    }
    const auto ownerSnapshot = material->ReadAuthoring();
    std::string shaderPath = material->GetShaderPath();
    const auto* descriptor = m_script ? m_script->GetShaderDescriptor(shaderPath) : nullptr;

    // シェーダーを解決する間に別の材質へ切り替わった場合は、古い反射情報を使わない。
    material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material || material->ReadAuthoring() != ownerSnapshot) {
        return {};
    }
    return {material, descriptor, std::move(shaderPath)};
}

bool MaterialInstance::HasProperty(MaterialPropertyId property) const
{
    const auto* material = ResolveAssetSlot(property);
    if (!material) {
        return false;
    }
    const auto assetSnapshot = asset::ReadMaterialAuthoring(material->GetMaterialAsset());
    const auto* asset = assetSnapshot ? &assetSnapshot->Data() : nullptr;
    if (!asset) {
        return false;
    }
    if (asset->integerParams.contains(std::string(CanonicalMaterialProperty(property.name))) || asset::FindMaterialParam(*asset, property.name) ||
        asset->textures.contains(std::string(property.name))) {
        return true;
    }
    if (m_script) {
        const auto* descriptor = m_script->GetShaderDescriptor(material->GetShaderPath());
        if (descriptor && FindCompatibleMaterialVariable(*descriptor, property.name)) {
            return true;
        }
        if (descriptor) {
            for (const auto& texture : descriptor->textures)
                if (texture.name == property.name) {
                    return true;
                }
        }
    }
    return ParseTextureSlot(property.name) < 5u;
}


const std::string& MaterialInstance::ResolvePropertyName(
    void* component,
    MaterialPropertyId property) const
{
    auto& material = *static_cast<MaterialSlot*>(component);
    const auto name = CanonicalMaterialProperty(property.name);
    if (name == "planarShading") {
        const auto snapshot = material.ReadAuthoring();
        if (snapshot && (snapshot->Data().paramOverrides.contains("grassShading")
            || snapshot->Data().integerParamOverrides.contains("grassShading"))) {
            auto edit = material.BeginAuthoringEdit();
            auto& values = edit.Draft();
            if (values.paramOverrides.contains("planarShading") || values.integerParamOverrides.contains("planarShading")) {
                values.paramOverrides.erase("grassShading");
                values.integerParamOverrides.erase("grassShading");
            } else {
                NormalizeMaterialShadingOverride(values.paramOverrides);
                if (values.paramOverrides.contains("planarShading")) {
                    values.integerParamOverrides.erase("grassShading");
                }
                else {
                    NormalizeMaterialShadingOverride(values.integerParamOverrides);
                }
            }
            if (edit.Commit(material) == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
                static const std::string unavailable;
                FBZZ_LOG_WARN("Material legacy property normalization conflicted with a newer edit.");
                return unavailable;
            }
        }
    }
    auto [it, inserted] = material.propertyNameCache.try_emplace(property.hash, std::string(name));
    if (!inserted && it->second != name) {
        it->second.assign(name);
    }
    return it->second;
}


namespace {

/// @brief シェーダー反射が、名前または正規名またはスロット名で解決できるテクスチャ枠を持つか。
bool DescriptorDeclaresTexture(const renderer::ShaderDescriptor& descriptor, const MaterialPropertyId& property)
{
    const auto canonicalName = CanonicalTextureProperty(property.name);
    for (const auto& texture : descriptor.textures)
        if (texture.name == property.name || texture.name == canonicalName
            || texture.slot == ParseTextureSlot(property.name)) {
            return true;
        }
    return false;
}

/// @brief 反射された変数が、指定した要素数の float ベクトルか。
bool IsFloatVector(const renderer::ShaderVarDesc& variable, int columns)
{
    return variable.varType == renderer::ShaderVarType::Float && variable.varClass == renderer::ShaderVarClass::Vector
        && variable.columns == columns;
}

/// @brief 反射された変数の型と形が、期待する種別に一致するか。
/// @tparam Kind MaterialInstance の種別列挙 (非公開のため呼び出し側から型を渡す)。
template<typename Kind>
bool VariableMatchesKind(const renderer::ShaderVarDesc& variable, Kind kind)
{
    using Type = renderer::ShaderVarType;
    switch (kind) {
    case Kind::FLOAT:
        return variable.varType == Type::Float && variable.varClass == renderer::ShaderVarClass::Scalar;
    case Kind::INT:
        return variable.varType == Type::Int && variable.varClass == renderer::ShaderVarClass::Scalar;
    case Kind::UINT:
        return variable.varType == Type::UInt && variable.varClass == renderer::ShaderVarClass::Scalar;
    case Kind::BOOL:
        return variable.varType == Type::Bool && variable.varClass == renderer::ShaderVarClass::Scalar;
    case Kind::VECTOR2:
        return IsFloatVector(variable, 2);
    case Kind::VECTOR3:
        return IsFloatVector(variable, 3);
    case Kind::VECTOR4:
        return IsFloatVector(variable, 4);
    case Kind::MATRIX:
        return variable.varType == Type::Float && variable.varClass == renderer::ShaderVarClass::Matrix
            && variable.rows == 4 && variable.columns == 4;
    default:
        return false;
    }
}

} // namespace

bool MaterialInstance::ValidateProperty(MaterialPropertyId property, PropertyKind kind) const
{
    const auto resolved = ResolveReflectedSlot(property);
    auto* material = resolved.material;
    if (!material) {
        return false;
    }
    const auto* descriptor = resolved.descriptor;
    if (!descriptor) {
        FBZZ_LOG_WARN("Material reflection unavailable: %s", resolved.shaderPath.c_str());
        return false;
    }
    if (kind == PropertyKind::TEXTURE) {
        return DescriptorDeclaresTexture(*descriptor, property);
    }
    const auto* variable = FindCompatibleMaterialVariable(*descriptor, property.name);
    bool valid = variable && variable->IsWritable() && !variable->elements;
    if (valid) {
        valid = VariableMatchesKind(*variable, kind);
    }
    if (!valid) FBZZ_LOG_WARN("Material property missing, unsupported or type mismatch: %.*s",
        static_cast<int>(property.name.size()), property.name.data());
    return valid;
}


bool MaterialInstance::SetValues(MaterialPropertyId property, std::span<const double> values) const
{
    const auto resolved = ResolveReflectedSlot(property);
    auto* material = resolved.material;
    if (!material) {
        return false;
    }
    const auto* descriptor = resolved.descriptor;
    const auto* variable = descriptor ? FindCompatibleMaterialVariable(*descriptor, property.name) : nullptr;
    if (!variable || !asset::ValidateMaterialValues(*variable, values)) {
        FBZZ_LOG_WARN("Material property rejected (reflection/type/count/range): %.*s",
            static_cast<int>(property.name.size()), property.name.data());
        return false;
    }
    const std::string key = ResolvePropertyName(material, property);
    if (key.empty()) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    auto& draft = edit.Draft();
    if (variable->varType == renderer::ShaderVarType::Float) {
        auto& destination = draft.paramOverrides[key];
        destination.resize(values.size());
        std::transform(values.begin(), values.end(), destination.begin(), [](double value) { return static_cast<float>(value); });
        draft.integerParamOverrides.erase(key);
    } else {
        auto& destination = draft.integerParamOverrides[key];
        destination.clear();
        destination.reserve(values.size());
        for (const double value : values) {
            destination.push_back(static_cast<int64_t>(value));
        }
        draft.paramOverrides.erase(key);
    }
    return edit.Commit(*material) != asset::detail::MaterialAuthoringCommitResult::CONFLICT;
}


bool MaterialInstance::TryGetValueCount(MaterialPropertyId property, size_t& count) const
{
    const auto resolved = ResolveReflectedSlot(property);
    auto* material = resolved.material;
    if (!material) {
        return false;
    }
    const auto* descriptor = resolved.descriptor;
    const auto* variable = descriptor ? FindCompatibleMaterialVariable(*descriptor, property.name) : nullptr;
    if (!variable) {
        return false;
    }
    const auto& key = ResolvePropertyName(material, property);
    return ReadStoredMaterialValues(*material, *variable, key, [&count](const auto& stored) {
        count = stored.size();
    });
}


bool MaterialInstance::TryGetValues(MaterialPropertyId property, std::vector<double>& values) const
{
    const auto resolved = ResolveReflectedSlot(property);
    auto* material = resolved.material;
    if (!material) {
        return false;
    }
    const auto* descriptor = resolved.descriptor;
    const auto* variable = descriptor ? FindCompatibleMaterialVariable(*descriptor, property.name) : nullptr;
    if (!variable) {
        return false;
    }
    const auto& key = ResolvePropertyName(material, property);
    return ReadStoredMaterialValues(*material, *variable, key, [&values](const auto& stored) {
        values.resize(stored.size());
        std::transform(stored.begin(), stored.end(), values.begin(),
            [](auto value) { return static_cast<double>(value); });
    });
}


bool MaterialInstance::SetFloat(MaterialPropertyId property, float value) const
{
    if (!ValidateProperty(property, PropertyKind::FLOAT)) {
        return false;
    }
    const double values[] = { value };
    return SetValues(property, values);
}


bool MaterialInstance::SetInt(MaterialPropertyId property, int value) const
{
    if (!ValidateProperty(property, PropertyKind::INT)) {
        return false;
    }
    const double values[] = { static_cast<double>(value) };
    return SetValues(property, values);
}


bool MaterialInstance::SetVector3(MaterialPropertyId property, const math::Vector3& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR3)) {
        return false;
    }
    const double values[] = { value.x, value.y, value.z };
    return SetValues(property, values);
}


bool MaterialInstance::SetVector4(MaterialPropertyId property, const math::Vector4& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR4)) {
        return false;
    }
    const double values[] = { value.x, value.y, value.z, value.w };
    return SetValues(property, values);
}


bool MaterialInstance::SetUInt(MaterialPropertyId property, uint32_t value) const
{
    if (!ValidateProperty(property, PropertyKind::UINT)) {
        return false;
    }
    const double values[] = { static_cast<double>(value) };
    return SetValues(property, values);
}


bool MaterialInstance::TryGetUInt(MaterialPropertyId property, uint32_t& value) const
{
    if (!ValidateProperty(property, PropertyKind::UINT)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = static_cast<uint32_t>(values[0]);
    return true;
}


bool MaterialInstance::SetBool(MaterialPropertyId property, bool value) const
{
    if (!ValidateProperty(property, PropertyKind::BOOL)) {
        return false;
    }
    const double values[] = { value ? 1.0 : 0.0 };
    return SetValues(property, values);
}


bool MaterialInstance::TryGetBool(MaterialPropertyId property, bool& value) const
{
    if (!ValidateProperty(property, PropertyKind::BOOL)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = values[0] != 0;
    return true;
}


bool MaterialInstance::SetVector2(MaterialPropertyId property, const math::Vector2& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR2)) {
        return false;
    }
    const double values[] = { value.x, value.y };
    return SetValues(property, values);
}


bool MaterialInstance::TryGetVector2(MaterialPropertyId property, math::Vector2& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR2)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = {static_cast<float>(values[0]), static_cast<float>(values[1])};
    return true;
}


bool MaterialInstance::SetMatrix(MaterialPropertyId property, const math::Matrix4& value) const
{
    if (!ValidateProperty(property, PropertyKind::MATRIX)) {
        return false;
    }
    double values[16];
    for (size_t i = 0; i < 16; ++i) {
        values[i] = value.m[i / 4][i % 4];
    }
    return SetValues(property, values);
}


bool MaterialInstance::TryGetMatrix(MaterialPropertyId property, math::Matrix4& value) const
{
    if (!ValidateProperty(property, PropertyKind::MATRIX)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    for (size_t i = 0; i < 16; ++i) {
        value.m[i / 4][i % 4] = static_cast<float>(values[i]);
    }
    return true;
}


bool MaterialInstance::SetColor(MaterialPropertyId property, const math::Vector4& value) const
{
    return SetVector4(property, value);
}


bool MaterialInstance::SetTexture(MaterialPropertyId property, const TextureRef& texture) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material || !ValidateProperty(property, PropertyKind::TEXTURE)) {
        FBZZ_LOG_WARN("Material texture property not found or type mismatch: %.*s",
            static_cast<int>(property.name.size()), property.name.data());
        return false;
    }
    const std::string key = ResolvePropertyName(material, MaterialPropertyId(CanonicalTextureProperty(property.name)));
    if (key.empty()) {
        return false;
    }
    const auto path = texture.ResolvePath();
    material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    edit.Draft().textureOverrides[key] = path;
    if (edit.Commit(*material) == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
        return false;
    }
    std::erase_if(material->runtimeTextureOverrides,
        [&](const auto& entry) { return entry.first == key || entry.second.propertyName == property.name; });
    return true;
}


namespace {

/// @brief 反射されたテクスチャ枠から、プロパティ名に対応するスロットを探す。
/// @param[out] textureSlot 見つけたスロット番号。
/// @param[out] reflectedName 見つけた枠の反射名。
/// @return 見つかれば true。
bool FindReflectedTextureSlot(const renderer::ShaderDescriptor& descriptor, const MaterialPropertyId& property,
    std::string_view canonical, uint32_t& textureSlot, std::string& reflectedName)
{
    for (const auto& reflected : descriptor.textures) {
        if (reflected.slot >= asset::kMaterialTextureSlotNames.size()) {
            continue;
        }
        if (reflected.name == property.name || reflected.name == canonical || reflected.slot == ParseTextureSlot(property.name)
            || property.name == asset::kMaterialTextureSlotNames[reflected.slot]) {
            textureSlot = reflected.slot;
            reflectedName = reflected.name;
            break;
        }
    }
    return textureSlot < asset::kMaterialTextureSlotNames.size();
}

} // namespace

bool MaterialInstance::SetRuntimeTexture(MaterialPropertyId property, renderer::ResourceHandle<renderer::TextureTag> texture,
    renderer::ResourceEpoch resourceEpoch) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    auto* context = m_script ? m_script->m_scene : nullptr;
    auto* resources = context ? context->GetResourceManager() : nullptr;
    const auto available = [&] { return resources && resources == context->GetResourceManager() && resourceEpoch.IsCurrent(*resources) && resources->Get(texture); };
    if (!material || !property.IsValid() || !texture.IsValid() || !available()) {
        return false;
    }
    auto* owner = ResolveOwner(false);
    if (!owner || !owner->SyncRawMaterialAsset(m_slot)) {
        return false;
    }
    material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material || !available()) {
        return false;
    }
    const auto ownerSnapshot = material->ReadAuthoring();
    const std::string_view canonical = CanonicalTextureProperty(property.name);
    const auto* descriptor = m_script ? m_script->GetShaderDescriptor(material->GetShaderPath()) : nullptr;
    if (!descriptor) {
        return false;
    }
    uint32_t textureSlot = UINT32_MAX;
    std::string reflectedName;
    if (!FindReflectedTextureSlot(*descriptor, property, canonical, textureSlot, reflectedName)) {
        return false;
    }
    const std::string key = asset::kMaterialTextureSlotNames[textureSlot];
    material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material || material->ReadAuthoring() != ownerSnapshot || !available()) {
        return false;
    }
    material->runtimeTextureOverrides[key] = {texture, resourceEpoch, std::move(reflectedName)};
    return true;
}


bool MaterialInstance::TryGetFloat(MaterialPropertyId property, float& value) const
{
    if (!ValidateProperty(property, PropertyKind::FLOAT)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = static_cast<float>(values[0]);
    return true;
}


bool MaterialInstance::TryGetInt(MaterialPropertyId property, int& value) const
{
    if (!ValidateProperty(property, PropertyKind::INT)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = static_cast<int>(values[0]);
    return true;
}


bool MaterialInstance::TryGetVector3(MaterialPropertyId property, math::Vector3& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR3)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = {static_cast<float>(values[0]), static_cast<float>(values[1]), static_cast<float>(values[2])};
    return true;
}


bool MaterialInstance::TryGetVector4(MaterialPropertyId property, math::Vector4& value) const
{
    if (!ValidateProperty(property, PropertyKind::VECTOR4)) {
        return false;
    }
    std::vector<double> values;
    if (!TryGetValues(property, values)) {
        return false;
    }
    value = {static_cast<float>(values[0]), static_cast<float>(values[1]), static_cast<float>(values[2]), static_cast<float>(values[3])};
    return true;
}


bool MaterialInstance::TryGetColor(
    MaterialPropertyId property,
    math::Vector4& value) const
{
    return TryGetVector4(property, value);
}


bool MaterialInstance::TryGetTexture(MaterialPropertyId property, TextureRef& texture) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material || !property.IsValid()) {
        return false;
    }
    const MaterialPropertyId canonical(CanonicalTextureProperty(property.name));
    const std::string& key = ResolvePropertyName(material, canonical);
    const auto overrideIt = material->Authoring().textureOverrides.find(key);
    if (overrideIt != material->Authoring().textureOverrides.end()) {
        texture.SetPath(overrideIt->second);
        return true;
    }
    if (const auto it = material->Authoring().presentationTextureDefaults.find(key); it != material->Authoring().presentationTextureDefaults.end()) {
        texture.SetPath(it->second);
        return true;
    }
    const auto* shared = asset::AssetManager::Get<asset::MaterialAsset>(material->GetMaterialAsset());
    if (!shared) {
        return false;
    }
    const auto it = shared->Authoring().textures.find(key);
    if (it == shared->Authoring().textures.end()) {
        return false;
    }
    texture.SetPath(it->second);
    return true;
}


bool MaterialInstance::ClearOverride(MaterialPropertyId property) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material) {
        return false;
    }
    const std::string key = ResolvePropertyName(material, property);
    const std::string textureKey = ResolvePropertyName(material, MaterialPropertyId(CanonicalTextureProperty(property.name)));
    if (key.empty() || textureKey.empty()) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    auto& values = edit.Draft();
    const size_t removed = values.paramOverrides.erase(key) + values.integerParamOverrides.erase(key) + values.textureOverrides.erase(textureKey);
    const bool runtime = std::any_of(material->runtimeTextureOverrides.begin(), material->runtimeTextureOverrides.end(),
        [&](const auto& entry) { return entry.first == textureKey || entry.second.propertyName == property.name; });
    if (!removed && !runtime) {
        return false;
    }
    if (edit.Commit(*material) == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
        return false;
    }
    std::erase_if(material->runtimeTextureOverrides,
        [&](const auto& entry) { return entry.first == textureKey || entry.second.propertyName == property.name; });
    return true;
}


bool MaterialInstance::ClearAllOverrides() const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    auto& values = edit.Draft();
    values.paramOverrides.clear();
    values.integerParamOverrides.clear();
    values.textureOverrides.clear();
    values.hasBlendModeOverride = false;
    values.hasDoubleSidedOverride = false;
    values.hasRenderQueueOverride = false;
    if (edit.Commit(*material) == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
        return false;
    }
    material->runtimeTextureOverrides.clear();
    return true;
}


bool MaterialInstance::SetDoubleSided(bool doubleSided) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    edit.Draft().doubleSidedOverride = doubleSided;
    edit.Draft().hasDoubleSidedOverride = true;
    return edit.Commit(*material) != asset::detail::MaterialAuthoringCommitResult::CONFLICT;
}


bool MaterialInstance::SetRenderQueue(int32_t renderQueue) const
{
    auto* material = static_cast<MaterialSlot*>(ResolveComponent(false));
    if (!material) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    edit.Draft().renderQueueOverride = renderQueue;
    edit.Draft().hasRenderQueueOverride = true;
    return edit.Commit(*material) != asset::detail::MaterialAuthoringCommitResult::CONFLICT;
}


MaterialInstance ScriptMaterialProxy::Instance(uint32_t slot) const
{
    return { script, {}, slot };
}


MaterialInstance ScriptMaterialProxy::Instance(EntityRef target, uint32_t slot) const
{
    return { script, target, slot };
}


bool ScriptMaterialProxy::SetSharedMaterial(const MaterialRef& material, uint32_t slot) const
{
    return SetSharedMaterial({}, material, slot);
}


bool ScriptMaterialProxy::SetSharedMaterial(EntityRef target,
                                            const MaterialRef& materialRef,
                                            uint32_t slot) const
{
    MaterialInstance instance{script, target, slot};
    auto* material = static_cast<MaterialSlot*>(instance.ResolveComponent(true));
    if (!material) {
        return false;
    }
    const std::string path = materialRef.ResolvePath();
    const auto handle = path.empty() ? asset::AssetHandle<asset::MaterialAsset>{} : asset::AssetManager::Load<asset::MaterialAsset>(path);
    if (!path.empty() && !handle.IsValid()) {
        FBZZ_LOG_WARN("Shared material could not be loaded: %s", path.c_str());
        return false;
    }
    material = static_cast<MaterialSlot*>(instance.ResolveComponent(true));
    if (!material) {
        return false;
    }
    auto edit = material->BeginAuthoringEdit();
    auto& values = edit.Draft();
    if (values.materialPath != path) {
        values.paramOverrides.clear();
        values.integerParamOverrides.clear();
        values.textureOverrides.clear();
        values.hasBlendModeOverride = false;
        values.hasDoubleSidedOverride = false;
        values.hasRenderQueueOverride = false;
    }
    values.materialPath = path;
    values.materialAsset = handle;
    values.hasPresentationMaterialOverride = true;
    const auto result = edit.Commit(*material);
    if (result == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
        return false;
    }
    material = static_cast<MaterialSlot*>(instance.ResolveComponent(false));
    if (!material) {
        return false;
    }
    material = static_cast<MaterialSlot*>(instance.ResolveComponent(false));
    if (!material) {
        return false;
    }
    material = static_cast<MaterialSlot*>(instance.ResolveComponent(false));
    if (!material) {
        return false;
    }
    material->propertyValidationCache.clear();
    material->propertyValidationDescriptor = nullptr;
    return true;
}

} // namespace fbzz::scene
