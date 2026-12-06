/// @file    SceneNavigationCodec.hpp
/// @brief   ナビゲーション Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <toml++/toml.hpp>

namespace fbzz::scene {

class GameObject;
class Scene;
struct NavMeshPatrolComponent;

namespace scene_codec {

/// @brief 巡回経路の参照を復元し、旧形式の埋め込みウェイポイント配列も読む。
NavMeshPatrolComponent ReadNavMeshPatrolComponent(const toml::table& patrolTable);

void ReadNavigationComponents(GameObject& go, const toml::table& object);

/// @brief 1 個体分の NavMesh 系コンポーネントの設計値を goTbl へ書く。Bake 結果や進行状態は保存しない。
void WriteNavigationComponents(GameObject& go, toml::table& goTbl, Scene& scene);

} // namespace scene_codec
} // namespace fbzz::scene
