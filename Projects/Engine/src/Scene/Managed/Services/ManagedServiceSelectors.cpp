/// @file    ManagedServiceSelectors.cpp
/// @brief   selector の属性表の実体と、番号からの検索・実行条件の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedServiceSelectors.hpp"
#include "../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <iterator>

namespace fbzz::scene::managed_detail {
namespace {

/// ManagedServiceSelectors.inl を展開し、サービスごとの属性配列 (`<Name>_SELECTORS`) を作る。
#define FBZZ_MANAGED_SERVICE_BEGIN(opName, enumName) constexpr ManagedSelectorInfo enumName##_SELECTORS[] = {
#define FBZZ_MANAGED_SELECTOR(name, number, access, scope) \
    {number, ManagedSelectorAccess::access, ManagedSelectorScope::scope},
#define FBZZ_MANAGED_SERVICE_END(opName) };
#include "ManagedServiceSelectors.inl"
#undef FBZZ_MANAGED_SERVICE_BEGIN
#undef FBZZ_MANAGED_SELECTOR
#undef FBZZ_MANAGED_SERVICE_END

/// 同じ .inl を再び展開し、サービスの operation と属性配列を結ぶ表を作る。
#define FBZZ_MANAGED_SERVICE_BEGIN(opName, enumName) {ManagedBridgeOp::opName, enumName##_SELECTORS},
#define FBZZ_MANAGED_SELECTOR(name, number, access, scope)
#define FBZZ_MANAGED_SERVICE_END(opName)
constexpr ManagedServiceSelectorTable TABLES[] = {
#include "ManagedServiceSelectors.inl"
};
#undef FBZZ_MANAGED_SERVICE_BEGIN
#undef FBZZ_MANAGED_SELECTOR
#undef FBZZ_MANAGED_SERVICE_END

} // namespace

std::span<const ManagedServiceSelectorTable> GetManagedServiceSelectorTables()
{
    return TABLES;
}

const ManagedSelectorInfo* FindManagedSelector(ManagedBridgeOp op, uint32_t selector)
{
    for (const ManagedServiceSelectorTable& table : TABLES) {
        if (table.op != op) {
            continue;
        }
        for (const ManagedSelectorInfo& info : table.selectors) {
            if (info.value == selector) {
                return &info;
            }
        }
        return nullptr;
    }
    return nullptr;
}

bool IsManagedSelectorScopeAllowed(ManagedSelectorScope scope, bool fixedUpdate)
{
    switch (scope) {
    case ManagedSelectorScope::ANY:
        return true;
    case ManagedSelectorScope::PLAY:
        return Script::IsInPlayMode();
    case ManagedSelectorScope::PLAY_FIXED:
        return fixedUpdate && Script::IsInPlayMode();
    }
    return false;
}

ManagedBridgeStatus CheckManagedSelector(const ManagedBridgeRequest& request, bool read, bool fixedUpdate)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus EnterManagedComponentService(const GameObject& target, uint32_t kind, bool hasComponent,
    bool badArguments, const ManagedBridgeRequest& request, bool read, bool fixedUpdate)
{
    if (!hasComponent || ManagedObjectControls::IsPendingComponentRemoval(target, kind)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (badArguments) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return CheckManagedSelector(request, read, fixedUpdate);
}

} // namespace fbzz::scene::managed_detail
