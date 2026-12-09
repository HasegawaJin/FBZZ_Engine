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

/// @brief Script から Scene / GameObject 操作へ転送するショートハンド。
struct ScriptSceneProxy {
    Script* script = nullptr; ///< シーン操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief コンポーネント T を持つ最初の GameObject を返す。
    /// @param[in] includeInactive true なら無効な個体も対象にする。
    /// @name 検索
    /// @note 既定では親ごと無効化された GameObject を返さない。無効にしておいて後で有効化する物 (HUD・ポーズ画面など) を探すときは includeInactive = true を渡す。
    /// @{
    template<typename T> GameObject* FindObjectOfType(bool includeInactive = false) const;
    /// @brief コンポーネント T を持つ GameObject をすべて返す。
    /// @param[in] includeInactive true なら無効な個体も対象にする。
    template<typename T> std::vector<GameObject*> FindObjectsOfType(bool includeInactive = false) const;
    /// @brief この Script を持つ GameObject を返す。
    /// @}
    FBZZ_ENGINE_API GameObject* Self() const;
    /// @brief EntityID から GameObject を返す。
    /// @param[in] id 対象の個体。
    FBZZ_ENGINE_API GameObject* GetGameObject(EntityID id) const;
    /// @brief 保存された個体参照を GameObject へ解決する。
    /// @param[in] reference 解決する参照。
    /// @return 現在のScript Sceneで解決できない永続参照はnullptr。
    FBZZ_ENGINE_API GameObject* ResolveReference(const EntityRef& reference) const;
    /// @brief メインカメラの GameObject を返す。
    FBZZ_ENGINE_API GameObject* GetMainCameraObject() const;
    /// @brief 同じ GameObject のスクリプト T を返す。無ければ nullptr。
    template<typename T> T* GetScript() const;
    /// @brief 指定 GameObject のスクリプト T を返す。無ければ nullptr。
    /// @param[in] go 対象の GameObject。
    template<typename T> T* GetScript(GameObject& go) const;
    /// @param[in] go 対象の GameObject。nullptr なら nullptr を返す。
    template<typename T> T* GetScript(GameObject* go) const;  ///< @brief nullptr 安全なポインタ版
    /// @brief EntityID の個体のスクリプト T を返す。
    /// @param[in] id 対象の個体。
    /// @note EntityID から直接 Script を取得する。Inspector でアサインした参照に使う。
    template<typename T> T* GetScript(EntityID id) const;
    /// @brief 同じ GameObject のコンポーネント T を返す。無ければ nullptr。
    template<typename T> T* GetComponent() const;
    /// @param[in] go 対象の GameObject。
    /// @note 別 GameObject のコンポーネント。GetScript の GameObject 版と対になる。部位ごとに GameObject が分かれた構成では «自分の» コンポーネントだけでは足りない。Ref<T> が コンポーネント型を解決するのにも使う。
    template<typename T> T* GetComponent(GameObject& go) const;
    /// @param[in] go 対象の GameObject。nullptr なら nullptr を返す。
    template<typename T> T* GetComponent(GameObject* go) const;  ///< @brief nullptr 安全なポインタ版
    /// @brief 同じ GameObject のコンポーネント T を返し、無ければ追加する。
    template<typename T> T& GetOrAddComponent() const;
    /// @brief 同じ GameObject のコンポーネント T を返す。必須の前提で、無いと assert で検出する。
    template<typename T> T& RequireComponent() const;
    /// @brief Scene が待機化されておらず、GameObject が階層全体で有効で、Script の実行文脈が有効か返す。
    FBZZ_ENGINE_API bool IsActiveAndEnabled() const;
    /// @return 有効な Terrain 全体から、基準より下かつ maxDistance [ワールド m] 以内の最も近い床を返す。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetTerrainFloorAt(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
    /// @return 有効な Terrain 全体から、基準より上で最も近い天井を返す。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetTerrainCeilingAt(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
};

}
