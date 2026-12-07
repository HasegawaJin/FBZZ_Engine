/// @file    PassResources.cpp
/// @brief   未申告アクセスの検出と報告。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <Graphics/Pipeline/Resources/PassResources.hpp>

#include <Core/Logger/Logger.hpp>

#include <cassert>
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
    static const bool strict = [] {
        wchar_t     value[8]{};
        const DWORD length = GetEnvironmentVariableW(L"FBZZ_RENDER_STRICT_DECLARATIONS", value, 8);
        const bool  on     = (length > 0 && length < 8) && value[0] != L'0';
        if (on) {
            FBZZ_LOG_WARN("PassResources: 未申告アクセスで停止します "
                          "(切るには FBZZ_RENDER_STRICT_DECLARATIONS=0)");
        }
        return on;
    }();
    return strict;
}

} // namespace

bool PassResources::IsDeclared(std::string_view name) const
{
    for (const auto& access : m_accesses) {
        if (access.name == name) {
            return true;
        }
    }
    return false;
}

bool PassResources::IsBlackboardDeclared(std::string_view keyName) const
{
    for (const auto& access : m_accesses) {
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
    if (IsBlackboardDeclared(keyName)) {
        return;
    }
    WarnIfUndeclared(BlackboardResourceName(keyName));
}

RenderBlackboard& PassResources::OutsideGraphBlackboard()
{
    // 使い捨ての領域。グラフの外ではパス間の連絡が無いので、値は保証しない。
    static thread_local RenderBlackboard scratch;
    return scratch;
}

void PassResources::WarnIfUndeclared(std::string_view name) const
{
    if (IsDeclared(name)) {
        return;
    }
    // グラフの外から引いた場合 (反射プローブ捕捉など) は申告する相手が居ない。
    // 依存も順序も存在しないので、報告する意味が無い。
    if (m_accesses.empty()) {
        return;
    }

    const int passLen = static_cast<int>(m_passName.size());
    const int nameLen = static_cast<int>(name.size());

    if (StrictDeclarations()) {
        FBZZ_LOG_ERROR("PassResources: pass \"%.*s\" が申告していない \"%.*s\" を引きました。"
                       "Setup へ Read/Write を足すこと",
                       passLen, m_passName.data(), nameLen, name.data());
        assert(false && "undeclared render resource access (FBZZ_RENDER_STRICT_DECLARATIONS)");
        return;
    }

    // 同じ組み合わせで毎フレーム出すとログが読めなくなるので 1 回だけ。static は診断の «もう言ったか» だけを持ち、GPU の状態は持たない。
    static std::unordered_set<std::string> reported;
    std::string key(m_passName);
    key += " -> ";
    key += name;
    if (!reported.insert(key).second) {
        return;
    }

    FBZZ_LOG_WARN("PassResources: pass \"%.*s\" が申告していない \"%.*s\" を引きました。"
                  "Setup へ Read/Write を足すこと (依存辺が張られず、順序が偶然に依存します)",
                  passLen, m_passName.data(), nameLen, name.data());
}

} // namespace fbzz::renderer
