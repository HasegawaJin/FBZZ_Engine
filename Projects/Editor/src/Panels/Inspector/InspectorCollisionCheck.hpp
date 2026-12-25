/// @file    InspectorCollisionCheck.hpp
/// @brief   2 つの物を選んだときに、当たらない理由を出す Inspector の欄。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once

namespace fbzz::scene { class GameObject; }

namespace fbzz::editor {

struct EditorContext;

/// @brief 2 つの物が当たるか、当たらないなら何が理由かを描く。
/// @param[in,out] ctx 調べるシーンと、レイヤー衝突表の読み取り元。
/// @param[in] a 1 番目に選んだ物。
/// @param[in] b 2 番目に選んだ物。
/// @note どちらにもコライダーが無ければ、何も描かない。当たり判定と関係の無い物を選んだだけなので。
void DrawCollisionCheck(EditorContext& ctx, scene::GameObject& a, scene::GameObject& b);

} // namespace fbzz::editor
