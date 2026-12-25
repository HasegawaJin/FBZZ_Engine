/// @file    CollisionCheck.hpp
/// @brief   2 つの物が当たらない理由を、人と AI の両方に同じ言葉で説明する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Engine/Scene/Systems/Physics/CollisionDiagnosis.hpp>

namespace fbzz::editor {

struct EditorContext;

/// @brief 理由 1 つぶんの説明。
/// @note どれも英語の固定文。画面に出す側が LOCT で訳し、AI にはそのまま渡す。
struct CollisionReason {
    const char* code; ///< 理由の種類を表す固定の名前。AI とテストが読む。
    const char* reason; ///< 何が起きているか。
    const char* remedy; ///< 当てたいときに何を直すか。直す物が無ければ nullptr。
};

/// @brief 理由の説明を引く。
/// @param[in] verdict 調べた結果の理由。
[[nodiscard]] const CollisionReason& DescribeCollisionVerdict(scene::CollisionVerdict verdict);

/// @brief 形の種類の名前。
/// @param[in] type コライダーの種別。
/// @return 英語の固定文。画面に出す側が LOCT で訳す。
[[nodiscard]] const char* ColliderTypeLabel(physics::ColliderType type);

/// @brief 開いているシーンの 2 つの物について、当たらない理由を調べる。
/// @param[in,out] ctx 調べるシーンと、レイヤー衝突表・物理の刻みの読み取り元。
/// @param[in] a 1 番目の物。
/// @param[in] b 2 番目の物。
/// @pre ctx.activeScene が null でなく、a と b がそこに属する別の物であること。
[[nodiscard]] scene::CollisionDiagnosis CheckCollision(EditorContext& ctx, scene::GameObject& a, scene::GameObject& b);

} // namespace fbzz::editor
