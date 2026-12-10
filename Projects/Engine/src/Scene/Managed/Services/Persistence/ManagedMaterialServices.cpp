/// @file    ManagedMaterialServices.cpp
/// @brief   型付き Material override の selector 実行。明示スロット・実 GUID 解決・型検証を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedMaterialServices.hpp"
#include "ManagedServiceText.hpp"
#include "../ManagedServiceCall.hpp"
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
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <array>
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
    std::string extension = util::path_util::ToUtf8(util::path_util::FromUtf8(path).extension());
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
/// @brief スロット数と有効状態の読み書き (スロットを指定しない selector)。
ManagedBridgeStatus RunMaterialSlotless(const ManagedServiceCall& call, MaterialComponent& component, ManagedServiceResult& out)
{
    const auto selector = static_cast<MaterialSelector>(call.request.index);
    const bool settingEnabled = selector == MaterialSelector::SET_ENABLED;
    if (!call.values.empty() || !call.text.empty() || (settingEnabled ? call.integer < 0 || call.integer > 1 : call.integer != 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == MaterialSelector::GET_SLOT_COUNT) {
        out.integer = static_cast<int64_t>(component.SlotCount());
    } else if (selector == MaterialSelector::GET_ENABLED) {
        out.integer = component.enabled;
    } else {
        component.enabled = call.integer != 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief ブレンドモード・両面描画・レンダーキューの値を読み取る。
ManagedBridgeStatus ReadMaterialRenderState(MaterialSelector selector, MaterialSlot& row, ManagedServiceResult& out)
{
    if (selector == MaterialSelector::GET_BLEND_MODE) {
        auto mode = renderer::BlendMode::OPAQUE_BLEND;
        if (row.Authoring().hasBlendModeOverride) {
            mode = row.Authoring().blendModeOverride;
        } else if (row.GetMaterialAsset().IsValid()) {
            mode = row.GetBlendMode();
        }
        out.integer = renderer::GetBlendModeTraits(mode).bridgeValue;
    } else if (selector == MaterialSelector::IS_DOUBLE_SIDED) {
        out.integer = row.IsDoubleSided();
    } else {
        out.integer = row.GetRenderQueue();
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 共有マテリアルの値を参照する読み取りで、先に共有マテリアルの同期が要るかを返す。
bool NeedsSharedMaterialSync(MaterialSelector selector, bool read, MaterialSlot& row)
{
    if (!read) {
        return false;
    }
    const auto& authoring = row.Authoring();
    return (selector == MaterialSelector::GET_BLEND_MODE && !authoring.hasBlendModeOverride)
        || (selector == MaterialSelector::IS_DOUBLE_SIDED && !authoring.hasDoubleSidedOverride && !authoring.hasPresentationDefaults)
        || (selector == MaterialSelector::GET_RENDER_QUEUE && !authoring.hasRenderQueueOverride && !authoring.hasPresentationDefaults);
}
/// @brief ブレンドモード・両面描画・レンダーキューの読み書き。必要なら共有マテリアルを同期してから扱う。
ManagedBridgeStatus RunMaterialRenderState(const ManagedServiceCall& call, MaterialComponent& component, uint32_t slot, ManagedServiceResult& out)
{
    const auto selector = static_cast<MaterialSelector>(call.request.index);
    const bool read = call.request.flags == 1;
    const auto& p = call.values;
    const auto& t = call.text;
    auto& row = component.RawSlotAt(slot);
    if (NeedsSharedMaterialSync(selector, read, row) && !row.GetMaterialPath().empty() && !component.SyncRawMaterialAsset(slot)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    auto& currentRow = component.RawSlotAt(slot);
    const MaterialInstance instance = ScriptProxyFor<ScriptMaterialProxy>(call.view).Instance(slot);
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
        return ManagedBridgeStatus::OK;
    }
    if (selector == MaterialSelector::SET_DOUBLE_SIDED) {
        if (p[0] != 0 && p[0] != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.integer = instance.SetDoubleSided(p[0] != 0);
        return ManagedBridgeStatus::OK;
    }
    return ReadMaterialRenderState(selector, currentRow, out);
}
/// @brief 上書きの全解除、共有マテリアルの取得、共有マテリアルの差し替え。
ManagedBridgeStatus RunMaterialShared(const ManagedServiceCall& call, MaterialComponent& component, uint32_t slot, ManagedServiceResult& out)
{
    const auto selector = static_cast<MaterialSelector>(call.request.index);
    const auto& t = call.text;
    if (selector == MaterialSelector::TRY_SET_SHARED_MATERIAL) {
        if (!call.values.empty() || t.size() != 1) {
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
        out.integer = ScriptProxyFor<ScriptMaterialProxy>(call.view).SetSharedMaterial(reference, slot);
        return ManagedBridgeStatus::OK;
    }
    if (!call.values.empty() || !t.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == MaterialSelector::CLEAR_ALL_OVERRIDES) {
        out.integer = ScriptProxyFor<ScriptMaterialProxy>(call.view).Instance(slot).ClearAllOverrides();
        return ManagedBridgeStatus::OK;
    }
    std::string reference;
    out.integer = RegisteredGuid(component.RawSlotAt(slot).GetMaterialPath(), reference);
    if (out.integer) {
        out.text.push_back(std::move(reference));
    }
    return ManagedBridgeStatus::OK;
}
/// @brief スロットの表示状態の読み書き。
ManagedBridgeStatus RunMaterialSlotVisible(const ManagedServiceCall& call, MaterialComponent& component, uint32_t slot, ManagedServiceResult& out)
{
    const bool read = call.request.flags == 1;
    const auto& p = call.values;
    if (!call.text.empty() || p.size() != (read ? 0U : 1U) || (!read && p[0] != 0 && p[0] != 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto& row = component.RawSlotAt(slot);
    if (read) {
        out.integer = row.visible;
    } else {
        row.visible = p[0] != 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief property 名で操作する selector が受け取る文字列と数値の個数を返す。t[0] が property 名。
void PropertyArgumentCounts(MaterialSelector selector, size_t& strings, size_t& floats)
{
    strings = 1;
    floats = 0;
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
}
/// @brief 浮動小数・整数・真偽値の property の読み書き。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus RunMaterialScalarProperty(const ManagedServiceCall& call, const MaterialInstance& instance, const MaterialPropertyId& property,
    ManagedServiceResult& out)
{
    const auto& p = call.values;
    const auto& t = call.text;
    switch (static_cast<MaterialSelector>(call.request.index)) {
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
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief ベクトルと色の property の読み書き。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus RunMaterialVectorProperty(const ManagedServiceCall& call, const MaterialInstance& instance, const MaterialPropertyId& property,
    ManagedServiceResult& out)
{
    const auto& p = call.values;
    const auto selector = static_cast<MaterialSelector>(call.request.index);
    switch (selector) {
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
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 上書きの解除と、テクスチャ・行列の property の読み書き。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus RunMaterialResourceProperty(const ManagedServiceCall& call, const MaterialInstance& instance, const MaterialPropertyId& property,
    ManagedServiceResult& out)
{
    const auto& p = call.values;
    const auto& t = call.text;
    switch (static_cast<MaterialSelector>(call.request.index)) {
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
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief property 名で操作する selector。t[0] が property 名で、書き込みの値は p か t[1] に載る。
ManagedBridgeStatus RunMaterialProperty(const ManagedServiceCall& call, uint32_t slot, ManagedServiceResult& out)
{
    const auto selector = static_cast<MaterialSelector>(call.request.index);
    size_t strings = 1;
    size_t floats = 0;
    PropertyArgumentCounts(selector, strings, floats);
    if (call.text.size() != strings || !Text(call.text[0]) || call.values.size() != floats) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const MaterialInstance instance = ScriptProxyFor<ScriptMaterialProxy>(call.view).Instance(slot);
    const MaterialPropertyId property(call.text[0]);
    static constexpr auto GROUPS = std::to_array({RunMaterialScalarProperty, RunMaterialVectorProperty, RunMaterialResourceProperty});
    for (const auto group : GROUPS) {
        const ManagedBridgeStatus status = group(call, instance, property, out);
        if (status != ManagedBridgeStatus::UNSUPPORTED) {
            return status;
        }
    }
    return ManagedBridgeStatus::INVALID_ARGUMENT;
}
/// @brief MaterialComponent の selector (0〜29・36〜41) を実行する。転送 (30〜35) と Runtime texture (42) は別の経路が扱う。
/// @param[in] call 呼び出しの入力。call.integer は多くの selector では slot の番号で、SET_ENABLED では 0 か 1 の有効状態。
/// @param[out] out 成功時の応答。
/// @return 処理の結果。
/// @note 読み取りか・実行条件は契約 (ManagedServiceSelectors.inl) の MaterialSelector が決める。実行条件は全て ANY。
ManagedBridgeStatus MaterialOperation(const ManagedServiceCall& call, ManagedServiceResult& out)
{
    const auto& request = call.request;
    // フラグと selector の属性表を照合し、対象に MaterialComponent が付いていることを確かめる。
    if (request.flags > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<MaterialSelector>(request.index);
    if (!info || selector == MaterialSelector::TRY_SET_RUNTIME_TEXTURE || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* component = call.target.GetComponent<MaterialComponent>();
    if (!component || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::MATERIAL))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (selector == MaterialSelector::GET_SLOT_COUNT || selector == MaterialSelector::GET_ENABLED || selector == MaterialSelector::SET_ENABLED) {
        return RunMaterialSlotless(call, *component, out);
    }
    // RawSlotAt と proxy の fallback/auto-resize を許す前に、既存 slot のみと確定する。
    if (call.integer < 0 || static_cast<uint64_t>(call.integer) >= component->SlotCount()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint32_t slot = static_cast<uint32_t>(call.integer);
    switch (selector) {
    case MaterialSelector::SET_BLEND_MODE:
    case MaterialSelector::GET_BLEND_MODE:
    case MaterialSelector::SET_DOUBLE_SIDED:
    case MaterialSelector::IS_DOUBLE_SIDED:
    case MaterialSelector::SET_RENDER_QUEUE:
    case MaterialSelector::GET_RENDER_QUEUE:
        return RunMaterialRenderState(call, *component, slot, out);
    case MaterialSelector::IS_SLOT_VISIBLE:
    case MaterialSelector::SET_SLOT_VISIBLE:
        return RunMaterialSlotVisible(call, *component, slot, out);
    case MaterialSelector::CLEAR_ALL_OVERRIDES:
    case MaterialSelector::TRY_GET_SHARED_MATERIAL:
    case MaterialSelector::TRY_SET_SHARED_MATERIAL:
        return RunMaterialShared(call, *component, slot, out);
    default:
        return RunMaterialProperty(call, slot, out);
    }
}
} // namespace
/// @brief Material のサービスを実行し、成功したときだけ result を確定する。
ManagedBridgeStatus RunManagedMaterialService(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    ManagedServiceResult output;
    const auto status = MaterialOperation(call, output);
    if (status == ManagedBridgeStatus::OK) {
        result = std::move(output);
    }
    return status;
}
} // namespace fbzz::scene::managed_detail
