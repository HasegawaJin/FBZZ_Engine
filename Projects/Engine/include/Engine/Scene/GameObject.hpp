/// @file    GameObject.hpp
/// @brief   EntityID を包み、コンポーネント・階層・検索・遅延破棄を提供する OOP ラッパー。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note  Scene が unique_ptr で所有し、ComponentArray への入口を提供する。
/// @note  親子関係は EntityID で持ち、TransformSystem が world 値を更新する。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Reflection/References/Entity.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include "ManagedBridgeAbi.hpp"
#include <bitset>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class Scene;
namespace managed_detail { class ManagedObjectControls; }

/// @brief EntityID を包み、コンポーネント・階層・検索・遅延破棄を提供する OOP ラッパー。
class GameObject {
public:
    std::string name = "GameObject"; ///< 階層表示と名前検索に使う表示名。複数の個体で同じ名前を持てる。
    std::string tag = "Untagged"; ///< 分類名。
    std::string instanceId; ///< Scene が発行する個体の永続 UUID。改名後も IK などの参照解決に使う。
    /// @note 空なら非インスタンス。改名・移動時も同じ GUID の定義を Apply/Revert が参照する。
    std::string prefabAssetPath; ///< 出所プレファブのアセット参照。GUID が正本で、旧データは Assets 相対パスも受け付ける。
    std::string prefabSourceId; ///< 出所プレファブ内の元オブジェクトの instanceId。階層を照合して個別差分を計算する。
    /// @see Docs/design/prefab-safety.md
    std::string prefabSourceSnapshot; ///< ルートが最後に適用したプレファブ定義の TOML。個別差分を測る基準。
    __declspec(property(get=GetLayer, put=SetLayer)) int layer; ///< 描画・照会のレイヤーマスクに使うレイヤー番号。
    /// @brief レイヤー番号を返す。
    int GetLayer() const { return m_layer; }
    /// @brief レイヤー番号を設定する。変更時は静的な影の入力を失効させる。
    /// @param[in] layer 新しいレイヤー番号。
    /// @return 設定後のレイヤー番号。
    FBZZ_ENGINE_API int SetLayer(int layer);

    /// @brief システムが実行時に作った GO か (VFX Graph のノード実体・Water splash 等)。生成側が必ず立てる。
    /// @note 名前 "__" 接頭辞での判別をやめ意図を型で持たせた。SceneSerializer が保存対象から除外し、Hierarchy も既定で隠す。
    [[nodiscard]] bool IsRuntimeGenerated() const { return m_runtimeGenerated; }
    /// @brief 実行時生成フラグを設定する。
    /// @param[in] generated システムが作った個体なら true。
    FBZZ_ENGINE_API void SetRuntimeGenerated(bool generated);

    Transform transform; ///< 個体が直接所有する位置・回転・スケール。階層同期に使う。

    /// @brief 個体自身の有効状態を設定する。
    /// @param[in] active 有効にするなら true。
    /// @note  自身の有効状態 (activeSelf) と、親の無効化を含めた実効状態 (activeInHierarchy) を扱う。
    FBZZ_ENGINE_API void SetActive(bool active);
    /// @brief 個体自身の有効フラグを返す。親の状態は含まない。
    bool activeSelf()        const { return m_isActive; }
    /// @brief 親の無効化を含めた実効の有効状態を返す。
    FBZZ_ENGINE_API bool activeInHierarchy() const;

    /// @brief コンポーネントを追加する。
    /// @param[in] component 追加する値。
    /// @return 追加したコンポーネントへの参照。
    /// @note  コンポーネントの追加・取得・削除と、同じ GameObject のスクリプトの取得。
    /// @note  template 本体は Scene.hpp の末尾で定義する (Scene が完全型である必要があるため)
    template<typename T> T& AddComponent(T component = {});
    /// @brief コンポーネント T を返す。無ければ nullptr。
    template<typename T> T* GetComponent();
    /// @brief コンポーネント T を除去する。
    template<typename T> void RemoveComponent();
    /// @brief スクリプト T を返す。無ければ nullptr。
    template<typename T> T* GetScript();

    /// @brief 親を設定する。不正な親子関係は assert で検出する。
    /// @param[in] parent 新しい親。
    /// @note  親子関係の設定と、子の個数・添字による取得。
    FBZZ_ENGINE_API void        SetParent(GameObject& parent);
    /// @brief 親を設定する。nullptr ならルートへ戻す。
    /// @param[in] parent 新しい親。別 Scene・自身・自身の子孫は拒否する。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool        SetParent(GameObject* parent);
    /// @brief 親を外してルートへ戻す。
    /// @return 成功したら true。
    FBZZ_ENGINE_API bool        ClearParent();
    /// @brief ancestor の子孫か判定する。
    /// @param[in] ancestor 祖先候補。
    /// @return 同じ Scene の子孫なら true。
    FBZZ_ENGINE_API bool        IsDescendantOf(const GameObject& ancestor) const;
    /// @brief 親を返す。ルートなら nullptr。
    FBZZ_ENGINE_API GameObject* GetParent()         const;
    /// @brief 親の識別子を持つか。親が見つからない個体は GetParent() が null でも true になり、Scene のルートには含まれない。
    [[nodiscard]] bool HasParentId() const { return m_parent.IsValid(); }
    /// @brief 直下の子の数を返す。
    FBZZ_ENGINE_API int         GetChildCount()     const;
    /// @brief 添字で直下の子を返す。
    /// @param[in] index 子の添字。
    /// @return 範囲外なら nullptr。
    FBZZ_ENGINE_API GameObject* GetChild(int index) const;

    /// @note  自分を含む部分木を子の表示順に深さ優先で検索する。非アクティブも含む。
    /// @note  同名は最初の1件、未検出は nullptr。戻り値は Scene が所有する非所有参照。
    [[nodiscard]] FBZZ_ENGINE_API GameObject* FindInSubtree(std::string_view objectName);

    /// @brief 兄弟内の並び順の取得と設定。
    /// @note 兄弟内の表示順 (Hierarchy の並び)。親がいない場合はルート同士の並び順を指す。Hierarchy パネルのドラッグ並べ替え (挿入ライン) に使う。
    FBZZ_ENGINE_API int  GetSiblingIndex() const;
    /// @param[in] index 新しい並び順。
    /// @return 変更できたら true。
    FBZZ_ENGINE_API bool SetSiblingIndex(int index);

    /// @brief アクティブな Scene から名前で GameObject を検索する。
    /// @param[in] n 検索する名前。
    /// @param[in] includeInactive true なら無効な個体も対象にする。
    /// @note  名前・GUID・型による検索。
    /// @note 既定では親ごと無効化された GameObject を返さない。FindByGuid は参照解決用なので無効な物も返す。
    FBZZ_ENGINE_API static GameObject*              Find(const std::string& n, bool includeInactive = false);
    /// @brief アクティブな Scene から GUID で GameObject を検索する。
    /// @param[in] guid 検索する GUID。
    FBZZ_ENGINE_API static GameObject*              FindByGuid(const std::string& guid);
    /// @brief アクティブな Scene からコンポーネント T を持つ個体をすべて返す。
    template<typename T>
    static std::vector<GameObject*> FindObjectsOfType();

    /// @brief 遅延破棄を予約する。
    /// @param[in] go 破棄する個体。
    /// @param[in] delay 破棄までの待ち時間 [s]。
    /// @note  遅延破棄を予約する。
    /// @note  delay=0 → 次フレーム末尾で削除 / delay>0 → 毎フレーム減算後に削除
    FBZZ_ENGINE_API static void Destroy(GameObject& go, float delay = 0.0f);

    /// @brief 所属する Scene を返す。未所属なら nullptr。
    [[nodiscard]] Scene* GetScene() const { return m_scene; }
    /// @brief 所属 Scene でまだ生存している個体か。
    FBZZ_ENGINE_API bool     IsValid() const;
    /// @brief Scene 内の世代付き識別子を返す。
    EntityID GetID()   const { return m_id; }

private:
    EntityID m_id = EntityID::INVALID; ///< 所属 Scene 内の世代付き識別子。未所属なら無効。
    int m_layer = 0; ///< 描画・照会のレイヤーマスクに使うレイヤー番号。
    bool m_isActive = true; ///< 親の状態を含まない個体自身の有効フラグ。
    EntityID m_parent = EntityID::INVALID; ///< 親の Scene 内識別子。ルートなら無効。
    std::vector<EntityID> m_children; ///< 直下の子の Scene 内識別子。Hierarchy の表示順で保持する。
    Scene* m_scene = nullptr; ///< この個体を所有する Scene の非所有参照。未所属なら null。
    std::size_t m_sceneStorageIndex = 0; ///< Scene の所有位置。破棄時の全検索を避け、並べ替えと一括整理で更新する。
    bool m_destroying = false; ///< Scene による破棄処理が進行しているか。
    std::bitset<static_cast<std::size_t>(ManagedNativeComponentKind::COUNT)> m_pendingManagedComponentRemovals; ///< Cleanup で確定する Managed 側からの内蔵コンポーネント削除要求。

    bool m_runtimeGenerated = false; ///< 実行時生成物として保存と標準の階層表示から除外するか。
    friend class Scene;
    friend class managed_detail::ManagedObjectControls;
};

} // namespace fbzz::scene
