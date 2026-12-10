/// @file    PassResources.cpp
/// @brief   未申告アクセスの検出と報告。
/// @author  Hasegawa Jin
/// @date    2026-09-10
/// @note PassResources は、描画パスがレンダーグラフのリソースを取り出す窓口。パスは Setup 時に「読む・書くリソース」を申告し (m_accesses)、
/// @note 実際に取り出すときに申告と食い違っていれば警告する。申告が漏れるとレンダーグラフが依存を知らず、実行順が偶然に頼ってしまうため。
#include <Graphics/Frame/Resources/PassResources.hpp>

#include <Core/Logger/Logger.hpp>

#include <cassert>
#include <mutex>
#include <string>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace fbzz::renderer {

namespace {

/// @brief 未申告アクセスを «落ちる» 側に倒すか。環境変数 `FBZZ_RENDER_STRICT_DECLARATIONS`。
/// @note 既定で落とさない理由: 申告漏れを見つけた時点で全部塞げているとは限らず、塞ぎ切る前に落とすとエディタが起動しなくなり直す作業自体ができない。
/// @note 警告止まりにしない理由: 依存辺の無いパスは順序が偶然に依存する状態で、ログは流れて読まれなくなるため、塞ぎ終えた後に落ちる側へ倒せる口を用意する。

bool StrictDeclarations()
{
    // 厳格モードかどうかを返す。初回に環境変数を読み、以降は結果を使い回す (static 初期化は 1 度だけ実行される)。
    static const bool strict = [] {
        // Win32 API で環境変数を読む。値は短い ("0" / "1") ので 8 文字の入れ物で足りる。
        wchar_t     value[8]{};
        const DWORD length = GetEnvironmentVariableW(L"FBZZ_RENDER_STRICT_DECLARATIONS", value, 8);
        // 設定されていて、先頭が '0' 以外なら有効。
        const bool  on     = (length > 0 && length < 8) && value[0] != L'0';
        if (on) {
            FBZZ_LOG_WARN("PassResources: will stop on undeclared access "
                          "(set FBZZ_RENDER_STRICT_DECLARATIONS=0 to turn this off)");
        }
        return on;
    }();
    return strict;
}

} // namespace

bool PassResources::IsDeclared(std::string_view name) const
{
    // 名前のリソースを、このパスが申告済み (読む・書くのどちらかで) かを返す。
    for (const auto& access : m_accesses) {
        if (access.name == name) {
            return true;
        }
    }
    return false;
}

bool PassResources::IsBlackboardDeclared(std::string_view keyName) const
{
    // ブラックボードのキー名を、このパスが申告済みかを返す。
    // 申告は "bb:" を前置した名前で保存されているので、文字列を作らずに接頭辞とキー名を直接比べる (毎回の割り当てを避けるため)。
    for (const auto& access : m_accesses) {
        // 長さが違えば一致しないので、安い比較で先に除外する。
        if (access.name.size() != BLACKBOARD_RESOURCE_PREFIX.size() + keyName.size()) {
            continue;
        }
        if (std::string_view(access.name).starts_with(BLACKBOARD_RESOURCE_PREFIX)
            && std::string_view(access.name).substr(BLACKBOARD_RESOURCE_PREFIX.size()) == keyName) {
            return true;
        }
    }
    return false;
}

void PassResources::WarnIfUndeclaredBlackboard(std::string_view keyName) const
{
    // ブラックボードの値を取り出すときに呼ばれ、申告漏れなら警告する。
    if (IsBlackboardDeclared(keyName)) {
        return;
    }
    WarnIfUndeclared(BlackboardResourceName(keyName));
}

RenderBlackboard& PassResources::OutsideGraphBlackboard()
{
    // レンダーグラフの外 (反射プローブの撮影など) で使うブラックボードの代わりの入れ物を返す。

    // 使い捨ての領域。グラフの外ではパス間の連絡が無いので、値は保証しない。
    static thread_local RenderBlackboard scratch;
    return scratch;
}

void PassResources::WarnIfUndeclared(std::string_view name) const
{
    // パスがリソースを取り出すたびに呼ばれ、申告していないリソースなら警告 (厳格モードなら停止) する。

    // 申告済みなら問題なし。
    if (IsDeclared(name)) {
        return;
    }
    // グラフの外から引いた場合 (反射プローブ捕捉など) は申告する相手が居ない。
    // 依存も順序も存在しないので、報告する意味が無い。
    if (m_accesses.empty()) {
        return;
    }

    // printf 系の %.*s に渡すため、文字列の長さを int にしておく (string_view は終端文字がないので長さ指定が必要)。
    const int passLen = static_cast<int>(m_passName.size());
    const int nameLen = static_cast<int>(name.size());

    // 厳格モード: エラーを出し、assert で止めて開発者にすぐ気づかせる。
    if (StrictDeclarations()) {
        FBZZ_LOG_ERROR("PassResources: pass \"%.*s\" fetched \"%.*s\" without declaring it. "
                       "Add Read/Write to Setup.",
                       passLen, m_passName.data(), nameLen, name.data());
        assert(false && "undeclared render resource access (FBZZ_RENDER_STRICT_DECLARATIONS)");
        return;
    }

    // 同じ組み合わせで毎フレーム出すとログが読めなくなるので 1 回だけ。static は診断の «もう言ったか» だけを持ち、GPU の状態は持たない。
    // 通常モード: 同じ「パス → リソース」の組は 1 回だけ警告する。
    // 複数のビューが別々のスレッドでパスを実行することがあるので、表への追加は mutex で守る (守らないと同時の insert でデータ競合になる)。
    static std::mutex reportedMutex;
    static std::unordered_set<std::string> reported;
    std::string key(m_passName);
    key += " -> ";
    key += name;
    {
        const std::lock_guard<std::mutex> lock(reportedMutex);
        // insert の second は「新規に入ったか」。すでに報告済みなら何もしない。
        if (!reported.insert(key).second) {
            return;
        }
    }

    FBZZ_LOG_WARN("PassResources: pass \"%.*s\" fetched \"%.*s\" without declaring it. "
                  "Add Read/Write to Setup (no dependency edge is created, so the order depends on chance).",
                  passLen, m_passName.data(), nameLen, name.data());
}

} // namespace fbzz::renderer
