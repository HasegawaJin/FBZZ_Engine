/// @file    ColliderSync.hpp
/// @brief   ColliderComponent → physics::Collider の遅延構築・形状同期・ワールド姿勢反映。
/// @author  Hasegawa Jin
/// @date    2026-08-14

/// @note 元は PhysicsSystem.cpp (RunMode::SimOnly) に閉じていたため、エディタ停止中は
/// @note collider が nullptr のままで可視化・Inspector 編集が反映されなかった。
/// @note 独立モジュールへ切り出し、Physics と可視化の双方から同じ手順で呼ぶ。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <type_traits>

namespace fbzz::scene {

class Scene;
class GameObject;

/// @note GameObject の Transform ワールドスケール。
/// @note PrepareCollider はテンプレートで実体がここに要るが、GameObject は前方宣言のみ。
/// @note メンバーに触る部分だけ .cpp 側の関数へ逃がしている。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 ColliderTransformScale(const GameObject& go);

/// @brief コライダーが、どの GameObject の剛体に属して動くかを返す。
/// @param[in] go コライダーを持つ GameObject。
/// @param[in] col 調べるコライダー。
/// @return 有効な剛体を持つ GameObject。自分に無く、col.attachToParentBody が true なら最も近い祖先。どこにも無ければ nullptr。
/// @note 物理への登録・接触の通知・可視化が、同じ規則で剛体を決めるための正本。
[[nodiscard]] FBZZ_ENGINE_API GameObject* FindColliderBodyOwner(GameObject& go, const ColliderComponent& col);

/// @note Collider のローカル center を GameObject の worldScale でスケールしたオフセット。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 ColliderCenterOffset(const GameObject& go, const ColliderComponent& col);

/// @note Collider 中心のワールド座標 (worldPosition + worldRotation * scaledCenter)。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 ColliderWorldCenter(const GameObject& go, const ColliderComponent& col);

/// @note プリミティブの現在の設定とワールド姿勢から境界を測る。物理実体を変更しない。
/// @note 非アクティブ・無効の形状も含む。複数形状は統合し、未対応形状のみなら false。
/// @note 失敗時 outBounds は未変更。Transform の world 値が更新済みであること。
[[nodiscard]] FBZZ_ENGINE_API bool TryGetPrimitiveColliderBounds(GameObject& go, physics::AABB& outBounds);

/// @note コンポーネントの形状パラメータ (size / radius / halfHeight) を physics::Collider へ反映する。
/// @note 実体の型が食い違っていれば作り直す。基底版は何もしない。
/// @note worldScale は Inspector 表示の寸法 (スケール前) に掛けて渡す。中心オフセットは既に
/// @note スケール済みのため、寸法側を省くと Transform 倍率ぶん当たり判定が小さくなる。
/// @note メッシュ系コライダーは UpdateColliderPose の UpdateWithScale 経由のためここには来ない。
FBZZ_ENGINE_API void SyncColliderShape(ColliderComponent& col, const math::Vector3& worldScale);
/// @brief 軸平行ボックスの形状を反映する。
/// @param[in,out] col 対象のコライダー。
/// @param[in] worldScale ワールドスケール。
FBZZ_ENGINE_API void SyncColliderShape(AabbColliderComponent& col, const math::Vector3& worldScale);
/// @brief ボックスの形状を反映する。
/// @param[in,out] col 対象のコライダー。
/// @param[in] worldScale ワールドスケール。
FBZZ_ENGINE_API void SyncColliderShape(BoxColliderComponent& col, const math::Vector3& worldScale);
/// @brief 球の形状を反映する。
/// @param[in,out] col 対象のコライダー。
/// @param[in] worldScale ワールドスケール。
FBZZ_ENGINE_API void SyncColliderShape(SphereColliderComponent& col, const math::Vector3& worldScale);
/// @brief カプセルの形状を反映する。
/// @param[in,out] col 対象のコライダー。
/// @param[in] worldScale ワールドスケール。
FBZZ_ENGINE_API void SyncColliderShape(CapsuleColliderComponent& col, const math::Vector3& worldScale);
/// @brief 円柱の形状を反映する。
/// @param[in,out] col 対象のコライダー。
/// @param[in] worldScale ワールドスケール。
FBZZ_ENGINE_API void SyncColliderShape(CylinderColliderComponent& col, const math::Vector3& worldScale);

/// @note メッシュ由来コライダーの遅延構築。MeshRenderer / SkinnedMeshRenderer / meshPath の
/// @note 順にソースメッシュを解決し、CPU 頂点が揃っていなければ何もしない (次フレーム再試行)。
/// @note 作り直しの根拠: col.collider が null であること (未構築、または呼び出し側が reset した直後)。
/// @note 構築済みなら meshPath / meshIndex が変わっても作り直さない。変更後に反映するには collider を reset する。
/// @note 呼び出しは更新の同期段 (PrepareCollider、NavMeshBakeSystem の障害物収集の前) に限り、取得関数からは呼ばない。
FBZZ_ENGINE_API void SyncMeshCollider(GameObject& go, MeshColliderComponent& col);
/// @brief 凸包コライダーを遅延構築する。
/// @param[in,out] go 対象の GameObject。
/// @param[in,out] col 対象のコライダー。
FBZZ_ENGINE_API void SyncConvexHullCollider(GameObject& go, ConvexHullColliderComponent& col);

/// @note 同一 GameObject の TerrainComponent から HeightFieldCollider を構築 / 再構築する。
/// @note 隣接タイルとの境界高さは平均化して繋ぎ、描画メッシュと段差が出ないようにする。
FBZZ_ENGINE_API void SyncTerrainCollider(Scene& scene, GameObject& go, TerrainColliderComponent& col);

/// @note Transform のワールド姿勢を physics::Collider へ書き込む。
/// @note useTransformScale=false のときはスケールを適用せず、元のメッシュ寸法を保つ。
/// @note 祖先の剛体に属するコライダーは、その剛体の向きになる。物理は剛体の回転だけで当たりを動かすため、
/// @note 自分の Transform の向きを書くと、可視化と停止中の表示だけが実際の判定とずれる。
FBZZ_ENGINE_API void UpdateColliderPose(GameObject& go, ColliderComponent& col, bool useTransformScale);

/// @note PrepareCollider — 「構築 → 形状同期 → 姿勢反映」を型ごとに正しい順で 1 回にまとめる。
/// @return physics::Collider が利用可能になったか。false なら描画も物理登録もしない。
/// @note 呼び出しは同期段に限る (PhysicsSystem と、診断表示用の SyncRenderSceneState)。診断パスは同期済みの collider を読むだけ。
/// @note 同期段ごとに手順を組み立てると、Sync 忘れや
/// @note スケール規約のずれといった差異が必ず生まれる。
template<typename T>
bool PrepareCollider(Scene& scene, GameObject& go, T& col)
{
    if constexpr (std::is_same_v<T, MeshColliderComponent>) {
        SyncMeshCollider(go, col);
    } else if constexpr (std::is_same_v<T, ConvexHullColliderComponent>) {
        SyncConvexHullCollider(go, col);
    } else if constexpr (std::is_same_v<T, TerrainColliderComponent>) {
        SyncTerrainCollider(scene, go, col);
    } else {
        SyncColliderShape(col, ColliderTransformScale(go));
    }

    if (!col.collider) {
        return false;
    }

    bool useTransformScale = true;
    if constexpr (std::is_same_v<T, MeshColliderComponent> ||
                  std::is_same_v<T, ConvexHullColliderComponent>) {
        useTransformScale = col.useTransformScale;
    }
    UpdateColliderPose(go, col, useTransformScale);
    return true;
}

} // namespace fbzz::scene
