/// @file    ManagedRagdollControls.hpp
/// @brief   ラグドール操作APIの型付き入力検証。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#pragma once
#include "../ManagedComponentServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
namespace fbzz::scene {struct RagdollComponent;}
namespace fbzz::scene::managed_detail {
inline constexpr std::size_t RAGDOLL_DRIVE_PROFILE_MAX_BODIES = 128;
inline constexpr std::size_t RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS = 10;
/// 部位ごとの操作に渡す、対象・関連オブジェクト・引数。
struct RagdollControlInput {
    GameObject& target;
    GameObject* related;
    int64_t integer;
    std::span<const float> values;
    std::span<const std::string> text;
};
/// @brief 部位ごとの操作 (目標・外力・把持・観測・ドライブ) の入力を検証して実行する。
/// @param[in] row 対象の Ragdoll Component。
/// @param[in] input 対象・関連オブジェクト・検証前の引数。
/// @param[in] selector 契約 (ManagedServiceSelectors.inl) の Ragdoll の selector。
/// @param[out] output 値応答の書き込み先。
/// @return この関数の担当外の selector なら nullopt。担当の selector なら実行結果。
std::optional<ManagedBridgeStatus> RunRagdollControls(RagdollComponent& row, const RagdollControlInput& input,
    RagdollSelector selector, ManagedServiceResult& output);
}
