/// @file    ControlPointInspectorCommon.hpp
/// @brief   制御点 Inspector (ControlPointInspector.cpp / AdditionalControlPointInspector.cpp) が共有する小さな部品。
/// @author  Hasegawa Jin
/// @date    2026-12-09
/// @note 内部ヘッダー。Invoke(ctx, state, id, args) は各 .cpp が持つ (PanelState の ADL で解決する)。
#pragma once

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/GameObject.hpp>

#include <imgui.h>

#include <cstddef>
#include <string>

namespace fbzz::editor::control_point_inspector {

/// @brief ImGui の ID スタックを、スコープの間だけ積む。
struct IdScope {
    explicit IdScope(const char* id) { ImGui::PushID(id); }
    explicit IdScope(int id) { ImGui::PushID(id); }
    ~IdScope() { ImGui::PopID(); }
};

/// @brief 制御点 Operator の共通引数 (node と kind) を作る。
inline OpArgs OwnerArgs(const scene::GameObject& owner, const char* kind)
{
    OpArgs args;
    args.Set("node", owner.instanceId);
    args.Set("kind", std::string(kind));
    return args;
}

/// @brief Operator を呼べないときは無効にするボタン。押されたら Invoke する。
/// @return 押されて Invoke が true を返したら true。
template <typename State>
bool Button(EditorContext& ctx, State& state, const char* label, const char* opId, const OpArgs& args)
{
    ImGui::BeginDisabled(!CanInvokeOperator(ctx, opId, args));
    const bool pressed = ImGui::Button(label);
    ImGui::EndDisabled();
    return pressed && Invoke(ctx, state, opId, args);
}

/// @brief 参照行の操作ボタン (参照を外す・行を消す・上へ・下へ) を並べる。
/// @param[in,out] ctx エディターコンテキスト。
/// @param[in,out] state パネルの状態。
/// @param[in,out] args 行の Operator 引数 (owner と id を設定済み)。上下では toIndex を書き足す。
/// @param[in] index 行の番号。
/// @param[in] rowCount 行の数。
/// @param[in] alreadyHandled すでに操作が行われたか。行われていれば何も押せない。
/// @return 操作が行われたら true。
template <typename State>
bool DrawRowActions(EditorContext& ctx, State& state, OpArgs& args, std::size_t index, std::size_t rowCount,
    bool alreadyHandled)
{
    bool handled = alreadyHandled;
    if (!handled && ImGui::SmallButton(LOC("Clear Reference"))) {
        handled = Invoke(ctx, state, "control_points.unbind", args);
    }
    ImGui::SameLine();
    if (!handled && ImGui::SmallButton(LOC("Delete Row"))) {
        handled = Invoke(ctx, state, "control_points.remove", args);
    }
    ImGui::SameLine();
    if (!handled && index > 0 && ImGui::SmallButton(LOC("Up"))) {
        args.Set("toIndex", static_cast<int>(index - 1));
        handled = Invoke(ctx, state, "control_points.reorder", args);
    }
    ImGui::SameLine();
    if (!handled && index + 1 < rowCount && ImGui::SmallButton(LOC("Down"))) {
        args.Set("toIndex", static_cast<int>(index + 1));
        handled = Invoke(ctx, state, "control_points.reorder", args);
    }
    return handled;
}

} // namespace fbzz::editor::control_point_inspector
