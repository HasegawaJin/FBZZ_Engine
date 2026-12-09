/// @file    RenderBindingGuard.cpp
/// @brief   束縛毒スイッチの有効判定。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <Graphics/RHI/Commands/RenderBindingGuard.hpp>

#include <Core/Logger/Logger.hpp>

#include <Windows.h>

namespace fbzz::renderer::bindingguard {

// 「パス境界でレンダーターゲット (RT) の束縛を無効にする検査機能」を使うかどうかを返す。
// 環境変数 FBZZ_RENDER_BINDING_GUARD を見て決める。描画パスが自分で RT を指定し忘れていないかを調べるデバッグ用の仕組み。
// 初回呼び出し時に 1 回だけ判定し、以降は同じ結果を返す。
bool IsEnabled()
{
    // この機能がビルドに組み込まれていなければ、環境変数を調べるまでもなく常に無効。
    if constexpr (!kBuiltIn) {
        return false;
    } else {
        // 起動中に変わるものではないので 1 回だけ読む (static 変数の初期化は 1 回しか走らない)。
        // ラムダ式をその場で呼び出して、結果を const 変数に入れている。
        static const bool enabled = [] {
            // 環境変数の値を受け取る小さなバッファー。"0" や "1" のような短い値しか使わないので 8 文字で足りる。
            // 戻り値の length は値の文字数で、未設定なら 0、バッファーに収まらなければ必要なサイズを返す。
            wchar_t     value[8]{};
            const DWORD length = GetEnvironmentVariableW(L"FBZZ_RENDER_BINDING_GUARD", value, 8);
            // 設定されていて (length > 0)、バッファーに収まり (length < 8)、先頭が '0' でなければ有効。
            // "0" だけが明示的な無効指定で、それ以外の値はすべて有効として扱う。
            const bool  on     = (length > 0 && length < 8) && value[0] != L'0';

            // 有効になったことを起動ログに残す。描画が消える副作用があるので、気付かないまま使わないように警告で出す。
            if (on) {
                FBZZ_LOG_WARN("RenderBindingGuard: invalidating the render-target binding at pass boundaries. "
                              "Passes that do not call SetRenderTarget themselves will disappear from the screen "
                              "(切るには FBZZ_RENDER_BINDING_GUARD=0)");
            }
            return on;
        }();
        return enabled;
    }
}

} // namespace fbzz::renderer::bindingguard
