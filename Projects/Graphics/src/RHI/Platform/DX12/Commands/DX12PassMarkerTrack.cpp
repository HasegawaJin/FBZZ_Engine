/// @file    DX12PassMarkerTrack.cpp
/// @brief   パスの区間の通し番号の割り当てと、GPU が書いた番号からの止まった場所の割り出し。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include "DX12PassMarkerTrack.hpp"

#include <algorithm>

namespace fbzz::renderer {
namespace {

constexpr std::size_t MAX_SHOWN_SCOPES = 8; ///< 終わっていない区間を出す件数。多すぎると、ログの末尾から原因が押し出される。

} // namespace

DX12PassMarkerTrack::DX12PassMarkerTrack(uint64_t lastSerial) : m_scopes(SCOPE_CAPACITY), m_lastSerial(lastSerial) {}

uint32_t DX12PassMarkerTrack::Begin(std::string_view name)
{
    // 最も古い区間の場所を使い回す。名前の領域も残るので、同じ長さまでなら確保し直さない。
    const uint64_t scopeNumber = m_scopeCount++;
    Scope& scope = m_scopes[scopeNumber % SCOPE_CAPACITY];
    scope.name.assign(name);
    scope.beginSerial = ++m_lastSerial;
    scope.endSerial = 0;
    scope.parent = m_open.empty() ? NO_SCOPE : m_open.back();
    m_open.push_back(scopeNumber);

    // GPU の即値の書き込みは 32 bit なので、下位だけを渡す。読むときに Expand で戻す。
    return static_cast<uint32_t>(scope.beginSerial);
}

bool DX12PassMarkerTrack::End(uint32_t& value)
{
    if (m_open.empty()) {
        return false;
    }
    const uint64_t scopeNumber = m_open.back();
    m_open.pop_back();
    const uint64_t serial = ++m_lastSerial;

    // 1 フレームの区間が多すぎて上書きされていても、番号だけは進める。
    if (Find(scopeNumber) != nullptr) {
        m_scopes[scopeNumber % SCOPE_CAPACITY].endSerial = serial;
    }
    value = static_cast<uint32_t>(serial);
    return true;
}

std::vector<std::string> DX12PassMarkerTrack::Describe(std::string_view queueName, uint32_t begun, uint32_t ended) const
{
    if (m_scopeCount == 0) {
        return {};
    }
    const uint64_t begunSerial = Expand(begun);
    const uint64_t endedSerial = Expand(ended);
    const uint64_t oldest = m_scopeCount > SCOPE_CAPACITY ? m_scopeCount - SCOPE_CAPACITY : 0;

    // 1 周目: GPU が始めたのに終えていない区間を、古い順に集める。内側に同じ状態の区間があれば、外側は場所の説明にしか使わない。
    std::vector<uint64_t> running;
    uint64_t lastFinished = NO_SCOPE;
    uint64_t next = NO_SCOPE;
    for (uint64_t number = oldest; number < m_scopeCount; ++number) {
        const Scope& scope = m_scopes[number % SCOPE_CAPACITY];
        if (scope.beginSerial > begunSerial) {
            next = number;
            break;
        }
        const bool finished = scope.endSerial != 0 && scope.endSerial <= endedSerial;
        if (!finished) {
            std::erase(running, scope.parent);
            running.push_back(number);
            continue;
        }
        // 内側の区間は外側より先に終わる。最後に始まって終わった区間が、止まる直前のパスに最も近い。
        lastFinished = number;
    }

    // 2 周目: 文にする。最も古い区間が原因の第一候補になる。後の区間は、それを待っているだけのことが多い。
    std::vector<std::string> lines;
    const std::string queue = "  \"" + std::string(queueName) + "\" ";
    if (running.empty()) {
        lines.push_back(queue + "finished every pass it had started");
    }
    else {
        lines.push_back(queue + "stopped inside: " + PathOf(running.front()));
    }
    const std::size_t shown = (std::min)(running.size(), MAX_SHOWN_SCOPES);
    for (std::size_t index = 1; index < shown; ++index) {
        lines.push_back("    also started: " + PathOf(running[index]));
    }
    if (running.size() > shown) {
        lines.push_back("    ... and " + std::to_string(running.size() - shown) + " more");
    }
    if (const Scope* const scope = Find(lastFinished)) {
        lines.push_back("    last finished: " + scope->name);
    }
    if (const Scope* const scope = Find(next)) {
        lines.push_back("    not started: " + scope->name);
    }
    return lines;
}

const DX12PassMarkerTrack::Scope* DX12PassMarkerTrack::Find(uint64_t scopeNumber) const
{
    if (scopeNumber >= m_scopeCount || m_scopeCount - scopeNumber > SCOPE_CAPACITY) {
        return nullptr;
    }
    return &m_scopes[scopeNumber % SCOPE_CAPACITY];
}

uint64_t DX12PassMarkerTrack::Expand(uint32_t value) const
{
    // 32 bit の差は、一周をまたいでも「最後に渡した番号からどれだけ前か」を表す。GPU の遅れは一周よりずっと小さい。
    const uint32_t behind = static_cast<uint32_t>(m_lastSerial) - value;
    return behind > m_lastSerial ? 0 : m_lastSerial - behind;
}

std::string DX12PassMarkerTrack::PathOf(uint64_t scopeNumber) const
{
    // 内側から外側へたどり、前へ足していく。外側が上書きされていれば、残っている所までを出す。
    std::string path;
    for (const Scope* scope = Find(scopeNumber); scope != nullptr; scope = Find(scope->parent)) {
        path = path.empty() ? scope->name : scope->name + " > " + path;
    }
    return path;
}

} // namespace fbzz::renderer
