/// @file    ManagedFieldRestore.cpp
/// @brief   保存済みの設定値を managed 個体の候補へ復元する共通の手順。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedFieldRestore.hpp"
#include "ManagedScriptRuntimeState.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <algorithm>

namespace fbzz::scene::managed_detail {

bool RestoreFields(ManagedScriptRuntime& runtime, ManagedScriptAdapter& adapter, const std::vector<ManagedFieldDescriptor>& descriptors,
                   const std::vector<ManagedFieldValue>& fields)
{
    for (const auto& field : fields) {
        const auto descriptor = std::find_if(descriptors.begin(), descriptors.end(),
            [&](const ManagedFieldDescriptor& item) {
                return (item.name == field.name || std::find(item.previousKeys.begin(), item.previousKeys.end(), field.name) != item.previousKeys.end())
                    && (item.flags & kManagedFieldSetting);
            });
        if (descriptor == descriptors.end()) {
            continue;
        }
        if (descriptor->kind != field.value.valueKind) {
            return false;
        }
        auto request = InstanceRequest(ManagedBridgeOp::WRITE_FIELD, adapter.Generation(), adapter.InstanceId(), adapter.OwnerId());
        request.index = static_cast<uint32_t>(field.value.valueKind);
        request.integer = field.value.integer;
        request.x = field.value.x;
        request.y = field.value.y;
        request.z = field.value.z;
        request.w = field.value.w;
        request.flags = field.value.flags & kManagedNullValue;
        std::string input = descriptor->name;
        if (field.value.valueKind == ManagedValueKind::STRING || field.value.valueKind == ManagedValueKind::GAME_OBJECT
            || field.value.valueKind == ManagedValueKind::STRUCTURED || field.value.valueKind == ManagedValueKind::ASSET_REFERENCE
            || managed_detail::IsArray(field.value.valueKind)) {
            input.push_back('\0');
            input.append(field.text);
        }
        request.input = input.data();
        request.inputBytes = static_cast<uint32_t>(input.size());
        ManagedBridgeReply reply;
        if (!runtime.DispatchPrepared(adapter, request, reply)) {
            return false;
        }
    }
    return true;
}

void PreserveUnknownFields(const ManagedScriptAdapter& adapter, std::string_view preservedToml, toml::table& fields)
{
    if (preservedToml.empty()) {
        return;
    }
    const auto preserved = toml::parse(preservedToml);
    if (!preserved) {
        return;
    }
    for (const auto& [key, value] : preserved.table()) {
        const std::string_view savedKey = key.str();
        const bool recognized = std::any_of(adapter.Fields().begin(), adapter.Fields().end(), [&](const ManagedFieldDescriptor& field) {
            return field.name == savedKey || std::find(field.previousKeys.begin(), field.previousKeys.end(), savedKey) != field.previousKeys.end();
        });
        if (!recognized) {
            fields.insert(key, value);
        }
    }
}

bool ReadSavedFields(const SerializedScriptData& saved, const std::vector<ManagedFieldDescriptor>& descriptors,
                     std::vector<ManagedFieldValue>& fields)
{
    if (saved.fieldsToml.empty()) {
        return true;
    }
    auto parsed = toml::parse(saved.fieldsToml);
    if (!parsed) {
        return false;
    }
    for (const auto& descriptor : descriptors) {
        if (!(descriptor.flags & kManagedFieldSetting)) {
            continue;
        }
        const toml::node* node = parsed.table().get(descriptor.name);
        if (!node)
            for (const std::string& previous : descriptor.previousKeys)
                if ((node = parsed.table().get(previous))) {
                    break;
                }
        if (!node) {
            continue;
        }
        ManagedFieldValue field;
        field.name = descriptor.name;
        field.value.valueKind = descriptor.kind;
        if (descriptor.kind == ManagedValueKind::NONE) {
            continue;
        }
        if (!managed_detail::ReadSavedField(*node, field)) {
            return false;
        }
        fields.push_back(std::move(field));
    }
    return true;
}

}
