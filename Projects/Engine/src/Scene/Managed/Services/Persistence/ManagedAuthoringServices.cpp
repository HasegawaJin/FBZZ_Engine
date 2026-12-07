/// @file    ManagedAuthoringServices.cpp
/// @brief   明示スロット・実 GUID 解決・型検証と別ストアへの原子的な値転送。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include "ManagedAuthoringServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include <Engine/Util/Text/NumberParsing.hpp>
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Util/Files/SaveStore.hpp>
#include <Core/Util/FileSystem.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

namespace fbzz::scene::managed_detail {
namespace {
/// @brief Save と Config は同じ selector 表を持つので、Store の処理は Save の列挙で共通に扱う (両表の一致は ManagedServiceSelectorsTests が確かめる)。
using StoreSelector = SaveSelector;
bool Text(std::string_view text) { return !text.empty() && text.find('\0') == std::string_view::npos; }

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
        return extension == ".mat" && asset::AssetManager::Load<asset::MaterialAsset>(path).IsValid();
    }
    return extension != ".mat" && asset::AssetManager::Load<asset::TextureAsset>(path).IsValid();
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
        if (needsShared && !row.GetMaterialPath().empty() && !component->EnsureRawMaterialAsset(slot)) {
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
/// @brief Save / Config の selector が受け取る文字列引数の数 (キー 1 個、SET_STRING だけ キー + 値 の 2 個)。
size_t StoreStringCount(StoreSelector selector)
{
    switch (selector) {
    case StoreSelector::GET_PATH:
    case StoreSelector::GET_IS_DIRTY:
    case StoreSelector::CLEAR:
    case StoreSelector::SAVE_TO_DISK:
    case StoreSelector::LOAD_FROM_DISK:
        return 0U;
    case StoreSelector::SET_STRING:
        return 2U;
    default:
        return 1U;
    }
}

/// @brief Save / Config の selector が受け取る float 引数の数 (Get 系は既定値を同じ個数で受け取る)。
size_t StoreFloatCount(StoreSelector selector)
{
    switch (selector) {
    case StoreSelector::GET_FLOAT:
    case StoreSelector::SET_FLOAT:
        return 1U;
    case StoreSelector::GET_VECTOR2:
    case StoreSelector::SET_VECTOR2:
        return 2U;
    case StoreSelector::GET_VECTOR3:
    case StoreSelector::SET_VECTOR3:
        return 3U;
    case StoreSelector::GET_VECTOR4:
    case StoreSelector::SET_VECTOR4:
        return 4U;
    default:
        return 0U;
    }
}

ManagedBridgeStatus StoreOperation(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& out)
{
    // 契約の READ は ANY としか書けないが、Save と Config は読み取りも含めて Play 中だけ受け付ける。書き込みの実行条件 (PLAY) もこの判定が満たす。
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<StoreSelector>(request.index);
    // 転送用の selector は ManagedStoreTransfers が扱うので、この入口には届かない。
    const bool transfer = selector == StoreSelector::BEGIN_STRING_TRANSFER || selector == StoreSelector::SEND_TRANSFER_CHUNK
        || selector == StoreSelector::COMMIT_TRANSFER || selector == StoreSelector::CANCEL_TRANSFER
        || selector == StoreSelector::BEGIN_DOCUMENT_TRANSFER;
    if (request.flags > 1 || !info || transfer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    if (read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const size_t strings = StoreStringCount(selector);
    const size_t floats = StoreFloatCount(selector);
    if (text.size() != strings || values.size() != floats || (strings && !Text(text[0]))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == StoreSelector::GET_BOOL || selector == StoreSelector::SET_BOOL) {
        if (integer < 0 || integer > 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (selector == StoreSelector::GET_INT || selector == StoreSelector::SET_INT) {
        if (integer < INT32_MIN || integer > INT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto& app = core::Application::Get();
    auto& store = request.op == ManagedBridgeOp::SERVICE_CONFIG ? app.GetConfigStore() : app.GetSaveStore();
    switch (selector) {
    case StoreSelector::GET_PATH:
        out.text = {store.GetPath()};
        break;
    case StoreSelector::SET_PATH:
        store.SetPath(text[0]);
        break;
    case StoreSelector::GET_IS_DIRTY:
        out.integer = store.IsDirty();
        break;
    case StoreSelector::HAS_KEY:
        out.integer = store.Has(text[0]);
        break;
    case StoreSelector::REMOVE:
        store.Remove(text[0]);
        break;
    case StoreSelector::CLEAR:
        store.Clear();
        break;
    case StoreSelector::SAVE_TO_DISK:
        out.integer = store.Save();
        break;
    case StoreSelector::LOAD_FROM_DISK:
        out.integer = store.Load();
        break;
    case StoreSelector::GET_BOOL:
        out.integer = store.GetBool(text[0], integer != 0);
        break;
    case StoreSelector::SET_BOOL:
        store.SetBool(text[0], integer != 0);
        break;
    case StoreSelector::GET_INT:
        out.integer = store.GetInt(text[0], static_cast<int>(integer));
        break;
    case StoreSelector::SET_INT:
        store.SetInt(text[0], static_cast<int>(integer));
        break;
    case StoreSelector::GET_FLOAT:
        out.values = {store.GetFloat(text[0], values[0])};
        break;
    case StoreSelector::SET_FLOAT:
        store.SetFloat(text[0], values[0]);
        break;
    case StoreSelector::GET_STRING:
        out.hasBorrowedText = store.TryGetStringView(text[0], out.borrowedText);
        out.integer = out.hasBorrowedText;
        break;
    case StoreSelector::SET_STRING:
        store.SetString(text[0], text[1]);
        break;
    case StoreSelector::GET_VECTOR2: {
        const auto value = store.GetVector2(text[0], {values[0], values[1]});
        out.values = {value.x, value.y};
        break;
    }
    case StoreSelector::SET_VECTOR2:
        store.SetVector2(text[0], {values[0], values[1]});
        break;
    case StoreSelector::GET_VECTOR3: {
        const auto value = store.GetVector3(text[0], {values[0], values[1], values[2]});
        out.values = {value.x, value.y, value.z};
        break;
    }
    case StoreSelector::SET_VECTOR3:
        store.SetVector3(text[0], {values[0], values[1], values[2]});
        break;
    case StoreSelector::GET_VECTOR4: {
        const auto value = store.GetVector4(text[0], {values[0], values[1], values[2], values[3]});
        out.values = {value.x, value.y, value.z, value.w};
        break;
    }
    case StoreSelector::SET_VECTOR4:
        store.SetVector4(text[0], {values[0], values[1], values[2], values[3]});
        break;
    case StoreSelector::GET_DOCUMENT: {
        std::string_view type, schema;
        out.hasBorrowedText = store.TryGetDocumentView(text[0], type, schema, out.borrowedText);
        out.integer = out.hasBorrowedText;
        if (out.hasBorrowedText) {
            out.text = {std::string(type), std::string(schema)};
        }
        break;
    }
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
ManagedBridgeStatus RunManagedAuthoringService(Scene&, Script& proxy, GameObject& target,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result)
{
    ManagedServiceResult output;
    const auto status = request.op == ManagedBridgeOp::SERVICE_MATERIAL
        ? MaterialOperation(proxy, target, request, integer, values, text, output)
        : StoreOperation(request, integer, values, text, output);
    if (status == ManagedBridgeStatus::OK) {
        result = std::move(output);
    }
    return status;
}
} // namespace fbzz::scene::managed_detail
