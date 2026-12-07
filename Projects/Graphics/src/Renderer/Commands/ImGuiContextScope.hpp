/// @file    ImGuiContextScope.hpp
/// @brief   ImGui の現在のコンテキストを、スコープの間だけ差し替える。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <imgui.h>

namespace fbzz::renderer {

/// @brief ImGui の現在のコンテキストを context へ切り替え、破棄時に元へ戻す。
/// @note スレッド親和性: ImGui の現在のコンテキストはスレッドごとの値。構築と破棄は同じスレッドで行う。
class ImGuiContextScope {
public:
    explicit ImGuiContextScope(ImGuiContext* context) : m_previous(ImGui::GetCurrentContext())
    {
        ImGui::SetCurrentContext(context);
    }
    ~ImGuiContextScope() { ImGui::SetCurrentContext(m_previous); }
private:
    ImGuiContext* m_previous; ///< 切り替える前の現在のコンテキスト。
};

/// @brief ImGuiContext の破棄を unique_ptr へ渡す削除子。nullptr は無視する。
struct ImGuiContextDeleter {
    void operator()(ImGuiContext* context) const
    {
        if (context) {
            ImGui::DestroyContext(context);
        }
    }
};

} // namespace fbzz::renderer
