/// @file    SpatialDebugSnapshot.hpp
/// @brief   UI と Physics の所有境界を越える値リクエストと不変の公開データ。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include <Engine/Reflection/References/Entity.hpp>
#include <Physics/Collision/BroadPhase/BroadPhaseDebugSnapshot.hpp>
#include <cstdint>
#include <memory>

namespace fbzz::scene {

/// @note sceneGeneration は Scene::GetRenderSceneGeneration() の値。0 で公開を無効にする。
/// @note selectedEntity の解決は PhysicsSystem だけが行い、physics.selected と selectedWorldEpoch は使わない。
struct PhysicsSpatialDebugRequest {
    uint64_t sceneGeneration = 0; ///< 公開を要求する Scene の描画世代。0 で無効。
    EntityID selectedEntity; ///< 空間デバッグで選択中の個体。
    physics::BroadPhaseDebugRequest physics; ///< ブロードフェーズのデバッグ要求。
};

/// @note 保持する値は別スレッドで利用できる。Scene、World、Collider のポインターは公開しない。
struct PhysicsSpatialDebugSnapshot {
    uint64_t sceneGeneration = 0; ///< スナップショットを作った Scene の描画世代。
    uint64_t revision = 0; ///< スナップショットの版。内容が変わるたびに進む。
    std::shared_ptr<const physics::BroadPhaseDebugSnapshot> physics; ///< ブロードフェーズのデバッグ結果。作成後は変更しない。
};

}
