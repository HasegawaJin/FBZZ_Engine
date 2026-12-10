/// @file    ManagedServiceNavigation.cpp
/// @brief   NavMeshAgent の要求を既存のスクリプト操作と物理 bridge へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../Physics/ManagedPhysicsBridge.hpp"

#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Navigation/ScriptNavigationProxy.hpp>

namespace fbzz::scene::managed_detail {

namespace {
using NavProxy = ScriptNavigationProxy;
using NavValues = std::span<const float>;
using NavOutput = ManagedServiceResult;
/// @brief プロキシ・数値引数・出力を受け取って 1 つの selector を実行する処理。
using NavAction = void (*)(NavProxy&, NavValues, NavOutput&);
/// @brief NavMeshAgent の selector と、引数の形 (フラグ・数値の個数) と、その処理の対応。文字列と整数の引数は取らない。
struct NavEntry {
    NavMeshAgentSelector selector; ///< 対象の selector。
    uint32_t flags;                ///< 期待するフラグ (読み取りなら 1、書き込みなら 0)。
    size_t floatCount;             ///< 期待する数値引数の個数。
    NavAction action;              ///< 引数の形が合ったときに実行する処理。
};
/// @brief 引数の形が単純な selector の表。目的地・停止・再開・追従・状態と設定の読み書き・視認。
constexpr NavEntry NAV_TABLE[] = {
    {NavMeshAgentSelector::SET_DESTINATION, 0, 3, [](NavProxy& p, NavValues v, NavOutput&) { p.SetDestination(math::Vector3{v[0], v[1], v[2]}); }},
    {NavMeshAgentSelector::CANCEL_PATH, 0, 0, [](NavProxy& p, NavValues, NavOutput&) { p.CancelPath(); }},
    {NavMeshAgentSelector::PAUSE, 0, 0, [](NavProxy& p, NavValues, NavOutput&) { p.Pause(); }},
    {NavMeshAgentSelector::RESUME, 0, 0, [](NavProxy& p, NavValues, NavOutput&) { p.Resume(); }},
    {NavMeshAgentSelector::CLEAR_TARGET, 0, 0, [](NavProxy& p, NavValues, NavOutput&) { p.ClearTarget(); }},
    {NavMeshAgentSelector::IS_FOLLOWING_TARGET, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.IsFollowingTarget()); }},
    {NavMeshAgentSelector::BAKE_NAV_MESH, 0, 0, [](NavProxy& p, NavValues, NavOutput&) { p.BakeNavMesh(); }},
    {NavMeshAgentSelector::IS_PAUSED, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.IsPaused()); }},
    {NavMeshAgentSelector::IS_MOVING, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.IsMoving()); }},
    {NavMeshAgentSelector::HAS_PATH, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.HasPath()); }},
    {NavMeshAgentSelector::HAS_ARRIVED, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.HasArrived()); }},
    {NavMeshAgentSelector::IS_STUCK, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.IsStuck()); }},
    {NavMeshAgentSelector::GET_REMAINING_DISTANCE, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.values = {p.GetRemainingDistance()}; }},
    {NavMeshAgentSelector::GET_VELOCITY, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) {
        const auto velocity = p.GetVelocity();
        o.values = {velocity.x, velocity.y, velocity.z};
    }},
    {NavMeshAgentSelector::SET_SPEED, 0, 1, [](NavProxy& p, NavValues v, NavOutput&) { p.SetSpeed(v[0]); }},
    {NavMeshAgentSelector::GET_SPEED, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.values = {p.GetSpeed()}; }},
    {NavMeshAgentSelector::SET_ANGULAR_SPEED, 0, 1, [](NavProxy& p, NavValues v, NavOutput&) { p.SetAngularSpeed(v[0]); }},
    {NavMeshAgentSelector::GET_ANGULAR_SPEED, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.values = {p.GetAngularSpeed()}; }},
    {NavMeshAgentSelector::GET_DESTINATION, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) {
        const auto destination = p.GetDestination();
        o.values = {destination.x, destination.y, destination.z};
    }},
    {NavMeshAgentSelector::GET_STOPPING_DISTANCE, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.values = {p.GetStoppingDistance()}; }},
    {NavMeshAgentSelector::SET_STOPPING_DISTANCE, 0, 1, [](NavProxy& p, NavValues v, NavOutput&) { p.SetStoppingDistance(v[0]); }},
    {NavMeshAgentSelector::GET_AREA_MASK, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.GetAreaMask()); }},
    {NavMeshAgentSelector::CAN_SEE_TARGET, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.integer = static_cast<int64_t>(p.CanSeeTarget()); }},
    {NavMeshAgentSelector::GET_DETECTED_TARGET, 1, 0, [](NavProxy& p, NavValues, NavOutput& o) { o.object = p.GetDetectedTarget(); }},
};
/// @brief 物理 bridge で位置を移し、移動中の経路を止める (WARP)。
ManagedBridgeStatus WarpAgent(ManagedPhysicsBridge& physics, const ManagedServiceCall& call, const ManagedServiceArguments& arguments)
{
    if (!MatchesServiceArguments(call.request, arguments, 0u, 3, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto& values = arguments.values;
    const auto status = physics.MoveWorld(call.target, {values[0], values[1], values[2]}, call.fixedUpdate);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    call.target.GetComponent<NavMeshAgentComponent>()->Stop();
    return ManagedBridgeStatus::OK;
}
/// @brief 追従ターゲットを設定する (SET_TARGET)。ターゲットは関連オブジェクトで、数値引数は追従の距離。
ManagedBridgeStatus SetAgentTarget(const ManagedServiceCall& call, const ManagedServiceArguments& arguments)
{
    if (call.request.flags != 0u || arguments.values.size() != 1 || !arguments.text.empty() || arguments.integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!call.related || !arguments.relatedId) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    ScriptProxyFor<ScriptNavigationProxy>(call.view).SetTarget(*call.related, arguments.values[0]);
    return ManagedBridgeStatus::OK;
}
}

/// @brief NavMeshAgent の selector を、表引きできるものは表から、そのほかは専用の処理から実行する。
ManagedBridgeStatus RunManagedNavigationService(ManagedPhysicsBridge& physics, const ManagedServiceCall& call,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // 対象に NavMeshAgentComponent が付いていることを確かめる。
    if (!call.target.GetComponent<NavMeshAgentComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto selector = static_cast<NavMeshAgentSelector>(call.request.index);
    switch (selector) {
    case NavMeshAgentSelector::WARP:
        return WarpAgent(physics, call, arguments);
    case NavMeshAgentSelector::SET_TARGET:
        return SetAgentTarget(call, arguments);
    case NavMeshAgentSelector::SET_AREA_MASK:
        return RunWithIntArgument(call.request, arguments, 0, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(call.view).SetAreaMask(static_cast<int>(arguments.integer)); });
    default:
        break;
    }
    for (const NavEntry& entry : NAV_TABLE) {
        if (entry.selector != selector) {
            continue;
        }
        return RunWithArguments(call.request, arguments, entry.flags, entry.floatCount, 0, [&] {
            auto proxy = ScriptProxyFor<ScriptNavigationProxy>(call.view);
            entry.action(proxy, arguments.values, output);
        });
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}

}
