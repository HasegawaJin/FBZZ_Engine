/// @file    SceneRigCodec.hpp
/// @brief   シーンの保存形式から IK・スプリングボーン・ラグドール・ボーン所有者の参照を復元するコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <optional>
#include <toml++/toml.hpp>

namespace fbzz::scene {

class GameObject;
class Scene;
struct IKSolverComponent;

namespace scene_codec {

class GuidIndex;

/// @brief IK チェーンを復元し、正規の参照フィールドがあるかを旧形式の別名と区別する。
IKSolverComponent ReadIKSolverComponent(const toml::table& ikTable);

/// @note 全オブジェクト生成後に保存 ID を EntityID へ戻す。旧データの名前参照はフォールバックに限る。
void ResolveBoneOwners(Scene& scene, const toml::array& objects, const GuidIndex& guids);

/// @brief 1 個体分の IKSolverComponent / SpringBoneComponent / RagdollComponent を読んで go へ追加する。
/// @note シーン全体の復元と追加入力で同じ IK 参照形式を読む。
void ReadRigComponents(GameObject& go, const toml::table& object);

/// @brief 1 個体分の IKSolverComponent / SpringBoneComponent / RagdollComponent を goTbl へ書く。
/// @param[in,out] ikReferenceGuids IK の旧形式の名前を引く GuidIndex。最初に必要になった時点で作り、以降の個体で使い回す。
void WriteRigComponents(GameObject& go, toml::table& goTbl, Scene& scene,
                        std::optional<GuidIndex>& ikReferenceGuids);

} // namespace scene_codec
} // namespace fbzz::scene
