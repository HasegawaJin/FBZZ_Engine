/// @file    ScriptSceneProxy.hpp
/// @brief   Script から Scene / GameObject 操作へ転送するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-01
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Reflection/References/PrefabRef.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class GameObject;
class Script;
struct EntityRef;

struct ScriptSceneProxy {
    Script* script = nullptr; ///< シーン操作で実行スコープを照合する、非所有の Script 参照。

    /// @name 検索 (Unity の FindObjectsOfType と同じ規則)
    /// @note 既定では親ごと無効化された GameObject を返さない。無効にしておいて後で有効化する物 (HUD・ポーズ画面など) を探すときは includeInactive = true を渡す。
    /// @{
    template<typename T> GameObject* FindObjectOfType(bool includeInactive = false) const;
    template<typename T> std::vector<GameObject*> FindObjectsOfType(bool includeInactive = false) const;
    /// @}
    FBZZ_ENGINE_API GameObject* Self() const;
    FBZZ_ENGINE_API GameObject* GetGameObject(EntityID id) const;
    /// @return 現在のScript Sceneで解決できない永続参照はnullptr。
    FBZZ_ENGINE_API GameObject* ResolveReference(const EntityRef& reference) const;
    FBZZ_ENGINE_API GameObject* GetMainCameraObject() const;
    template<typename T> T* GetScript() const;
    template<typename T> T* GetScript(GameObject& go) const;
    template<typename T> T* GetScript(GameObject* go) const;  ///< @brief nullptr 安全なポインタ版
    /// @note EntityID から直接 Script を取得する。Inspector でアサインした参照に使う。
    template<typename T> T* GetScript(EntityID id) const;
    template<typename T> T* GetComponent() const;
    /// @note 別 GameObject のコンポーネント。GetScript の GameObject 版と対になる。部位ごとに GameObject が分かれた構成では «自分の» コンポーネントだけでは足りない。Ref<T> が コンポーネント型を解決するのにも使う。
    template<typename T> T* GetComponent(GameObject& go) const;
    template<typename T> T* GetComponent(GameObject* go) const;  ///< @brief nullptr 安全なポインタ版
    template<typename T> T& GetOrAddComponent() const;
    template<typename T> T& RequireComponent() const;
    FBZZ_ENGINE_API bool IsActiveAndEnabled() const;
    /// @return 有効な Terrain 全体から、基準より下かつ maxDistance [ワールド m] 以内の最も近い床を返す。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetTerrainFloorAt(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
    /// @return 有効な Terrain 全体から、基準より上で最も近い天井を返す。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetTerrainCeilingAt(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
};

}
