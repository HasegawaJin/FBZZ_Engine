/// @file    ManagedMaterialServices.hpp
/// @brief   型付き Material override (slot 単位の property・texture 操作) の同期サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <span>
#include <string>
namespace fbzz::scene {
class Script;
class GameObject;
namespace managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @note call.view は現在の target へ同期 bind 済み。Material slot の範囲を確認してから既存 proxy を呼ぶ。
FBZZ_ENGINE_API ManagedBridgeStatus RunManagedMaterialService(const ManagedServiceCall& call, ManagedServiceResult& result);
} // namespace managed_detail
} // namespace fbzz::scene
