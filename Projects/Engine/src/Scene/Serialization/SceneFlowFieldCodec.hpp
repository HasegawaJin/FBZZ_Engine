/// @file    SceneFlowFieldCodec.hpp
/// @brief   流れの場 Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <toml++/toml.hpp>

namespace fbzz::scene {

class GameObject;

namespace scene_codec {

/// @note 流れの場コンポーネント (FlowField) を読む。現行形式だけを読む。
/// @note 旧形式 (ForceField / ParticleForceField / WindZoneComponent / 半径 0 の環境風) は
/// @note SceneDocumentMigration が書き換える。
/// @note forces が空なら Component を作らない。
void ReadFlowFieldComponent(GameObject& go, const toml::table& goTbl);

} // namespace scene_codec
} // namespace fbzz::scene
