/// @file    ManagedParticleServices.hpp
/// @brief   ParticleEmitter の追加設定と GPU 縮退診断の native 接続。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <span>
#include <string>
namespace fbzz::scene {
class Script;
class GameObject;
}
namespace fbzz::scene::managed_detail {
struct ManagedServiceResult;
/// @brief ParticleEmitter の selector 13 以降 (形状・描画・衝突・サブエミッター・素材などの設定) を実行する。
/// @note selector の番号・読み取りか・Play 中だけかは ManagedServiceSelectors.inl の ParticleSelector が決める。0〜12 は ManagedRuntimeServices が扱う。
/// @pre Runtime が exact caller/target/birth を照合し、view は target に bind 済み。
FBZZ_ENGINE_API ManagedBridgeStatus RunParticleServices(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result);
} // namespace fbzz::scene::managed_detail
