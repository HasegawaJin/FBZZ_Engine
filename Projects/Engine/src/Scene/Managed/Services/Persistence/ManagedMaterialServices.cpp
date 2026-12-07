/// @file    ManagedMaterialServices.cpp
/// @brief   型付き Material override の selector 実行。明示スロット・実 GUID 解決・型検証を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedMaterialServices.hpp"
#include "ManagedServiceText.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include <Engine/Util/Text/NumberParsing.hpp>
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Core/Util/FileSystem.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::scene::managed_detail {
namespace {
bool ResolveTypedAsset(std::string_view reference, bool material, std::string& path)
{
    if (!reference.starts_with("guid:") || !Text(reference.substr(5))) {
        return false;
    }
    path = asset::AssetDatabase::PathFromGuid(std::string(reference.substr(5)));
    if (path.empty()) {
        return false;
    }
    std::string extension = util::FileSystem::PathToUtf8(util::FileSystem::PathFromUtf8(path).extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (material) {
        return asset::ClassifyAssetExtension(extension) == asset::AssetKind::Material && asset::AssetManager::Load<asset::MaterialAsset>(path).IsValid();
    }
    return asset::ClassifyAssetExtension(extension) != asset::AssetKind::Material && asset::AssetManager::Load<asset::TextureAsset>(path).IsValid();
}
bool RegisteredGuid(const std::string& path, std::string& reference)
{
    if (path.empty()) {
        return false;
    }
    const std::string resolved = asset::AssetManager::ResolveAssetPath(path);
    if (resolved.empty()) {
        return false;
    }
    const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(resolved);
    if (guid.empty()) {
        return false;
    }
    reference = "guid:" + guid;
    return true;
}
/// @brief MaterialComponent の selector (0〜29・36〜41) を実行する。転送 (30〜35) と Runtime texture (42) は別の経路が扱う。
/// @param[in,out] proxy 対象オブジェクトに bind 済みの Script。
/// @param[in,out] target 対象のオブジェクト。
/// @param[in] request op と index (selector)・flags を格納した要求。
/// @param[in] integer 多くの selector では slot の番号。SET_ENABLED では 0 か 1 の有効状態。
/// @param[in] p 数値引数。
/// @param[in] t 文字列引数。先頭は property 名。
/// @param[out] out 成功時の応答。
/// @return 処理の結果。
/// @note 読み取りか・実行条件は契約 (ManagedServiceSelectors.inl) の MaterialSelector が決める。実行条件は全て ANY。
ManagedBridgeStatus MaterialOperation(Script& proxy, GameObject& target, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> p, std::span<const std::string> t, ManagedServiceResult& out)
{
    if (request.flags > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<MaterialSelector>(request.index);
    if (!info || selector == MaterialSelector::TRY_SET_RUNTIME_TEXTURE || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* component = target.GetComponent<MaterialComponent>();
    if (!component || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::MATERIAL))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (selector == MaterialSelector::GET_SLOT_COUNT || selector == MaterialSelector::GET_ENABLED
        || selector == MaterialSelector::SET_ENABLED) {
        const bool settingEnabled = selector == MaterialSelector::SET_ENABLED;
        if (!p.empty() || !t.empty() || (settingEnabled ? integer < 0 || integer > 1 : integer != 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == MaterialSelector::GET_SLOT_COUNT) {
            out.integer = static_cast<int64_t>(component->SlotCount());
        } else if (selector == MaterialSelector::GET_ENABLED) {
            out.integer = component->enabled;
        } else {
            component->enabled = integer != 0;
        }
        return ManagedBridgeStatus::OK;
    }
    // RawSlotAt と proxy の fallback/auto-resize を許す前に、既存 slot のみと確定する。
    if (integer < 0 || static_cast<uint64_t>(integer) >= component->SlotCount()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint32_t slot = static_cast<uint32_t>(integer);
    auto& row = component->RawSlotAt(slot);
    const MaterialInstance instance = ScriptProxyFor<ScriptMaterialProxy>(proxy).Instance(slot);
    if (selector == MaterialSelector::SET_BLEND_MODE || selector == MaterialSelector::GET_BLEND_MODE
        || selector == MaterialSelector::SET_DOUBLE_SIDED || selector == MaterialSelector::IS_DOUBLE_SIDED
        || selector == MaterialSelector::SET_RENDER_QUEUE || selector == MaterialSelector::GET_RENDER_QUEUE) {
        const bool needsShared = read && ((selector == MaterialSelector::GET_BLEND_MODE && !row.Authoring().hasBlendModeOverride)
            || (selector == MaterialSelector::IS_DOUBLE_SIDED && !row.Authoring().hasDoubleSidedOverride && !row.Authoring().hasPresentationDefaults)
            || (selector == MaterialSelector::GET_RENDER_QUEUE && !row.Authoring().hasRenderQueueOverride && !row.Authoring().hasPresentationDefaults));
        if (needsShared && !row.GetMaterialPath().empty() && !component->SyncRawMaterialAsset(slot)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        auto& currentRow = component->RawSlotAt(slot);
        if (selector == MaterialSelector::SET_RENDER_QUEUE) {
            int queue = 0;
            if (!p.empty() || t.size() != 1 || !util::ParseInteger(t[0], queue)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            out.integer = instance.SetRenderQueue(queue);
            return ManagedBridgeStatus::OK;
        }
        if (!t.empty() || p.size() != (read ? 0U : 1U)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == MaterialSelector::SET_BLEND_MODE) {
            if (p[0] < 0 || p[0] > 3 || std::trunc(p[0]) != p[0]) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            auto edit = currentRow.BeginAuthoringEdit();
            edit.Draft().blendModeOverride = static_cast<renderer::BlendMode>(static_cast<int>(p[0]));
            edit.Draft().hasBlendModeOverride = true;
            out.integer = edit.Commit(currentRow) != asset::detail::MaterialAuthoringCommitResult::CONFLICT;
        } else if (selector == MaterialSelector::SET_DOUBLE_SIDED) {
            if (p[0] != 0 && p[0] != 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            out.integer = instance.SetDoubleSided(p[0] != 0);
        } else if (selector == MaterialSelector::GET_BLEND_MODE) {
            auto mode = renderer::BlendMode::OPAQUE_BLEND;
            if (currentRow.Authoring().hasBlendModeOverride) {
                mode = currentRow.Authoring().blendModeOverride;
            } else if (currentRow.GetMaterialAsset().IsValid()) {
                mode = currentRow.GetBlendMode();
            }
            if (mode == renderer::BlendMode::OPAQUE_BLEND) {
                out.integer = 0;
            } else if (mode == renderer::BlendMode::ALPHA_BLEND) {
                out.integer = 1;
            } else if (mode == renderer::BlendMode::ADDITIVE) {
                out.integer = 2;
            } else if (mode == renderer::BlendMode::PREMULTIPLIED) {
                out.integer = 3;
            } else {
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        } else if (selector == MaterialSelector::IS_DOUBLE_SIDED) {
            out.integer = currentRow.IsDoubleSided();
        } else {
            out.integer = currentRow.GetRenderQueue();
        }
        return ManagedBridgeStatus::OK;
    }
    if (selector == MaterialSelector::IS_SLOT_VISIBLE || selector == MaterialSelector::SET_SLOT_VISIBLE) {
        if (!t.empty() || p.size() != (read ? 0U : 1U) || (!read && p[0] != 0 && p[0] != 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (read) {
            out.integer = row.visible;
        } else {
            row.visible = p[0] != 0;
        }
        return ManagedBridgeStatus::OK;
    }
    if (selector == MaterialSelector::CLEAR_ALL_OVERRIDES || selector == MaterialSelector::TRY_GET_SHARED_MATERIAL) {
        if (!p.empty() || !t.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == MaterialSelector::CLEAR_ALL_OVERRIDES) {
            out.integer = instance.ClearAllOverrides();
        } else {
            std::string reference;
            out.integer = RegisteredGuid(row.GetMaterialPath(), reference);
            if (out.integer) {
                out.text.push_back(std::move(reference));
            }
        }
        return ManagedBridgeStatus::OK;
    }
    if (selector == MaterialSelector::TRY_SET_SHARED_MATERIAL) {
        if (!p.empty() || t.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        std::string path;
        if (!t[0].empty() && !ResolveTypedAsset(t[0], true, path)) {
            out.integer = 0;
            return ManagedBridgeStatus::OK;
        }
        MaterialRef reference;
        if (!path.empty()) {
            reference.reference.guid = t[0].substr(5);
            reference.reference.path = path;
        }
        out.integer = ScriptProxyFor<ScriptMaterialProxy>(proxy).SetSharedMaterial(reference, slot);
        return ManagedBridgeStatus::OK;
    }
    // 残りは property 名で操作する selector。t[0] が property 名で、書き込みの値は p か t[1] に載る。
    size_t strings = 1;
    size_t floats = 0;
    switch (selector) {
    case MaterialSelector::TRY_SET_INT:
    case MaterialSelector::TRY_SET_UINT:
    case MaterialSelector::TRY_SET_TEXTURE:
        strings = 2;
        break;
    case MaterialSelector::TRY_SET_MATRIX:
        floats = 16;
        break;
    case MaterialSelector::TRY_SET_FLOAT:
    case MaterialSelector::TRY_SET_BOOL:
        floats = 1;
        break;
    case MaterialSelector::TRY_SET_VECTOR2:
        floats = 2;
        break;
    case MaterialSelector::TRY_SET_VECTOR3:
        floats = 3;
        break;
    case MaterialSelector::TRY_SET_VECTOR4:
    case MaterialSelector::TRY_SET_COLOR:
        floats = 4;
        break;
    default:
        break;
    }
    if (t.size() != strings || !Text(t[0]) || p.size() != floats) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const MaterialPropertyId property(t[0]);
    switch (selector) {
    case MaterialSelector::HAS_PROPERTY:
        out.integer = instance.HasProperty(property);
        break;
    case MaterialSelector::TRY_GET_FLOAT: {
        float value = 0;
        out.integer = instance.TryGetFloat(property, value);
        if (out.integer) {
            out.values = {value};
        }
        break;
    }
    case MaterialSelector::TRY_SET_FLOAT:
        out.integer = instance.SetFloat(property, p[0]);
        break;
    case MaterialSelector::TRY_GET_INT: {
        int value = 0;
        const bool ok = instance.TryGetInt(property, value);
        out.values = {ok ? 1.f : 0.f};
        out.integer = value;
        break;
    }
    case MaterialSelector::TRY_SET_INT: {
        int value = 0;
        if (!util::ParseInteger(t[1], value)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.integer = instance.SetInt(property, value);
        break;
    }
    case MaterialSelector::TRY_GET_UINT: {
        uint32_t value = 0;
        const bool ok = instance.TryGetUInt(property, value);
        out.values = {ok ? 1.f : 0.f};
        out.integer = value;
        break;
    }
    case MaterialSelector::TRY_SET_UINT: {
        uint32_t value = 0;
        if (!util::ParseInteger(t[1], value)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.integer = instance.SetUInt(property, value);
        break;
    }
    case MaterialSelector::TRY_GET_BOOL: {
        bool value = false;
        out.integer = instance.TryGetBool(property, value);
        if (out.integer) {
            out.values = {value ? 1.f : 0.f};
        }
        break;
    }
    case MaterialSelector::TRY_SET_BOOL:
        if (p[0] != 0 && p[0] != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.integer = instance.SetBool(property, p[0] != 0);
        break;
    case MaterialSelector::TRY_GET_VECTOR2: {
        math::Vector2 value;
        out.integer = instance.TryGetVector2(property, value);
        if (out.integer) {
            out.values = {value.x, value.y};
        }
        break;
    }
    case MaterialSelector::TRY_SET_VECTOR2:
        out.integer = instance.SetVector2(property, {p[0], p[1]});
        break;
    case MaterialSelector::TRY_GET_VECTOR3: {
        math::Vector3 value;
        out.integer = instance.TryGetVector3(property, value);
        if (out.integer) {
            out.values = {value.x, value.y, value.z};
        }
        break;
    }
    case MaterialSelector::TRY_SET_VECTOR3:
        out.integer = instance.SetVector3(property, {p[0], p[1], p[2]});
        break;
    case MaterialSelector::TRY_GET_VECTOR4:
    case MaterialSelector::TRY_GET_COLOR: {
        math::Vector4 value;
        out.integer = selector == MaterialSelector::TRY_GET_VECTOR4 ? instance.TryGetVector4(property, value) : instance.TryGetColor(property, value);
        if (out.integer) {
            out.values = {value.x, value.y, value.z, value.w};
        }
        break;
    }
    case MaterialSelector::TRY_SET_VECTOR4:
        out.integer = instance.SetVector4(property, {p[0], p[1], p[2], p[3]});
        break;
    case MaterialSelector::TRY_SET_COLOR:
        out.integer = instance.SetColor(property, {p[0], p[1], p[2], p[3]});
        break;
    case MaterialSelector::CLEAR_OVERRIDE:
        out.integer = instance.ClearOverride(property);
        break;
    case MaterialSelector::TRY_SET_TEXTURE: {
        std::string path;
        if (!ResolveTypedAsset(t[1], false, path)) {
            out.integer = 0;
            break;
        }
        TextureRef reference;
        reference.reference.guid = t[1].substr(5);
        reference.reference.path = path;
        out.integer = instance.SetTexture(property, reference);
        break;
    }
    case MaterialSelector::TRY_GET_TEXTURE: {
        TextureRef reference;
        std::string guid;
        out.integer = instance.TryGetTexture(property, reference) && RegisteredGuid(reference.ResolvePath(), guid);
        if (out.integer) {
            out.text.push_back(std::move(guid));
        }
        break;
    }
    case MaterialSelector::TRY_SET_MATRIX: {
        math::Matrix4 matrix;
        for (size_t rowIndex = 0; rowIndex < 4; ++rowIndex) {
            for (size_t column = 0; column < 4; ++column) {
                matrix.m[rowIndex][column] = p[rowIndex * 4 + column];
            }
        }
        out.integer = instance.SetMatrix(property, matrix);
        break;
    }
    case MaterialSelector::TRY_GET_MATRIX: {
        math::Matrix4 matrix;
        out.integer = instance.TryGetMatrix(property, matrix);
        if (out.integer) {
            for (const auto& rowValues : matrix.m) {
                for (float value : rowValues) {
                    out.values.push_back(value);
                }
            }
        }
        break;
    }
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
ManagedBridgeStatus RunManagedMaterialService(Script& proxy, GameObject& target,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result)
{
    ManagedServiceResult output;
    const auto status = MaterialOperation(proxy, target, request, integer, values, text, output);
    if (status == ManagedBridgeStatus::OK) {
        result = std::move(output);
    }
    return status;
}
} // namespace fbzz::scene::managed_detail
