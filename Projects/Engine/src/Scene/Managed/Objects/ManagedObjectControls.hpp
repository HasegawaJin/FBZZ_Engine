/// @file    ManagedObjectControls.hpp
/// @brief   managed オブジェクト制御と反復階層検索を既存 Scene へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {
class Scene;
class GameObject;
namespace managed_detail {
/// 階層検索の条件。空の name・tag・part は条件なし、includeInactive が false なら無効なオブジェクトを除く。
struct ManagedObjectFilter {
    std::string_view name;
    std::string_view tag;
    std::string_view part;
    bool includeInactive = false;
};

class ManagedObjectControls final {
public:
    /// @note Runtime が live callback・Scene 寿命を検証する。read の text は未使用なら空にする。
    FBZZ_ENGINE_API static ManagedBridgeStatus Read(GameObject& target, uint32_t selector, ManagedBridgeReply& reply, std::string& text);
    FBZZ_ENGINE_API static ManagedBridgeStatus Write(GameObject& target, uint32_t selector, int64_t value, std::string_view text);
    /// @note pending removal は read から即時に隠し、同じ型の Add は Cleanup が除去するまで拒否する。
    FBZZ_ENGINE_API static ManagedBridgeStatus Component(GameObject& target, uint32_t kind, ManagedBridgeOp op, bool& exists, uint64_t* lifetime = nullptr);
    FBZZ_ENGINE_API static bool IsPendingComponentRemoval(const GameObject& target, uint32_t kind);
    /// @note local を維持した親変更を子孫の world pose まで検証し、失敗時は階層・Transform を未変更にする。
    FBZZ_ENGINE_API static bool SetParent(GameObject& target, GameObject* parent);
    /// @note callback と physics 配送の終了後、Scene の破棄 queue を処理する前に呼ぶ。
    FBZZ_ENGINE_API static void FlushScriptRemovals(Scene& scene);
    /// @note scope は 0=Scene、1=直下、2=子孫、3=Prefab source 部位（root 自身を含む）。順序は Hierarchy 深さ優先。
    /// @return 循環・無効リンクを全件検証し、失敗時の results は未変更。
    FBZZ_ENGINE_API static ManagedBridgeStatus Query(Scene& scene, GameObject* root, uint32_t scope, const ManagedObjectFilter& filter,
        std::vector<GameObject*>& results);

private:
    /// @brief 削除を求められた内蔵コンポーネントを外す。求めた個体が無ければ、個体を 1 つも調べない。
    /// @param[in,out] scene 対象のシーン。
    static void FlushNativeComponentRemovals(Scene& scene);
};
} // namespace managed_detail
} // namespace fbzz::scene
