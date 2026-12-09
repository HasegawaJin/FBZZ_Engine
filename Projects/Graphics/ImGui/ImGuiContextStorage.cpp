/// @file    ImGuiContextStorage.cpp
/// @brief   共有 ImGui DLL のスレッド別 context 参照を所有する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/UI/ImGuiContextConfig.hpp>

namespace fbzz::renderer {
ImGuiContext*& ImGuiContextForThread()
{
    // ImGui の「現在の context (UI の状態一式を持つ箱)」を、スレッドごとに 1 つ保管する場所を返す。
    // ImGui は描画データの作成や UI の呼び出しの前に、どの context を使うかを知る必要がある。
    // 共有 DLL をまたいでも同じ保管場所を見られるよう、ここ (1 つの .cpp) にだけ実体を置く。
    // 呼ばれる時期: ImGui の context を切り替える処理 (ImGuiContextScope など) から、必要になるたびに呼ばれる。
    // thread_local: 変数がスレッドごとに別々に作られる。描画スレッドと UI スレッドが互いの context を上書きしない。
    // 初期値 nullptr は「このスレッドではまだ context が選ばれていない」状態を表す。
    static thread_local ImGuiContext* context = nullptr;
    // 参照で返すので、呼び出し側は代入でこのスレッドの context を差し替えられる。
    return context;
}
} // namespace fbzz::renderer
