/// @file    ManagedAudioSourceServices.hpp
/// @brief   AudioSource の追加設定を検証する managed 実行境界。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <span>
#include <string>
namespace fbzz::scene { class GameObject; }
namespace fbzz::scene::managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @pre caller・Scene・row lifetime の権限は Runtime が検証済み。
/// @return 不正 packet・scope・不在では対象と result を変更しない。
FBZZ_ENGINE_API ManagedBridgeStatus RunAudioSourceSettings(const ManagedServiceCall& call, uint64_t relatedId, ManagedServiceResult& result);
} // namespace fbzz::scene::managed_detail
