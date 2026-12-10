/// @file    ManagedAiCrowdTransfer.cpp
/// @brief   群衆バッチのパケット検証とスナップショット公開を 1 回の呼び出しで原子的に行う。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include "ManagedAiCrowdTransfer.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <array>
#include <bit>
#include <cstring>
#include <functional>
#include <type_traits>

namespace fbzz::scene::managed_detail {
namespace {
constexpr std::uint32_t VERSION = 1, HEADER_BYTES = 48, MAX_PACKET_BYTES = 1024 * 1024;
constexpr std::uint32_t MAX_AGENTS = 4096, MAX_PROFILES = 64, MAX_THREATS = 64, MAX_OBSTACLES = 256;
static_assert(std::endian::native == std::endian::little);
static_assert(std::is_trivially_copyable_v<ai::CrowdSettings> && std::is_trivially_copyable_v<ai::CrowdProfile>
    && std::is_trivially_copyable_v<ai::CrowdAgent> && std::is_trivially_copyable_v<ai::CrowdThreat>
    && std::is_trivially_copyable_v<ai::CrowdObstacle> && std::is_trivially_copyable_v<ai::CrowdStats>);

template<typename T>
void Read(const char* bytes, std::size_t& offset, std::uint32_t count, std::vector<T>& values)
{
    values.resize(count);
    if (count) {
        std::memcpy(values.data(), bytes + offset, count * sizeof(T));
    }
    offset += count * sizeof(T);
}

/// 数値シミュレーションの要求が、パケット以外の引数を使っていないかを返す。
bool UsesOnlyPacketArguments(const ManagedBridgeRequest& request)
{
    if (request.flags || request.index || request.integer || request.reserved0 || request.reserved1) {
        return false;
    }
    return request.x == 0 && request.y == 0 && request.z == 0 && request.w == 0;
}

/// ポインターを参照する前に、ヘッダーが読めることと入出力の転送サイズ上限を確かめる。
bool HasValidTransferBounds(const ManagedBridgeRequest& request)
{
    if (!request.input || request.inputBytes < HEADER_BYTES || request.inputBytes > MAX_PACKET_BYTES) {
        return false;
    }
    return request.outputCapacity <= MAX_PACKET_BYTES && (!request.outputCapacity || request.output);
}

/// パケットのヘッダーのレイアウトと各配列の件数を検証し、counts へ読み出す。パケットの総バイト数が一致しなければ false。
bool ParseCrowdHeader(const ManagedBridgeRequest& request, CrowdPacketCounts& counts)
{
    std::array<std::uint32_t, 12> header{};
    std::memcpy(header.data(), request.input, HEADER_BYTES);
    if (header[0] != VERSION || header[1] != sizeof(ai::CrowdSettings) || header[2] != sizeof(ai::CrowdProfile)
        || header[3] != sizeof(ai::CrowdAgent) || header[4] != sizeof(ai::CrowdThreat)
        || header[5] != sizeof(ai::CrowdObstacle) || header[6] != sizeof(ai::CrowdStats) || header[11]) {
        return false;
    }
    counts.agents = header[7];
    counts.profiles = header[8];
    counts.threats = header[9];
    counts.obstacles = header[10];
    if (counts.agents > MAX_AGENTS || !counts.profiles || counts.profiles > MAX_PROFILES || counts.threats > MAX_THREATS
        || counts.obstacles > MAX_OBSTACLES) {
        return false;
    }
    counts.inputBytes = HEADER_BYTES + sizeof(ai::CrowdSettings) + counts.profiles * sizeof(ai::CrowdProfile)
        + counts.agents * sizeof(ai::CrowdAgent) + counts.threats * sizeof(ai::CrowdThreat)
        + counts.obstacles * sizeof(ai::CrowdObstacle);
    counts.outputBytes = sizeof(ai::CrowdStats) + counts.agents * sizeof(ai::CrowdAgent);
    return counts.inputBytes == request.inputBytes;
}

/// 入力と出力のメモリ範囲が重なっているかを返す。
bool OverlapsInputOutput(const ManagedBridgeRequest& request, const CrowdPacketCounts& counts)
{
    const std::less<const char*> before;
    return before(request.input, request.output + counts.outputBytes) && before(request.output, request.input + counts.inputBytes);
}
}

ManagedBridgeStatus ManagedAiCrowdTransfer::Run(const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    FBZZ_PROFILE_SCOPE("LateScriptSystem::NativeCrowdTransfer");
    reply.index = 0;
    reply.flags = 0;
    reply.outputBytes = 0;
    reply.reserved = 0;

    // 作業バッファを共有するため、前の呼び出しが終わるまで再入を拒否する。
    if (m_inFlight) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // スナップショットをコピーする前に、要求の形・転送サイズ・パケットのレイアウトを検証する。
    CrowdPacketCounts counts;
    if (!UsesOnlyPacketArguments(request) || !HasValidTransferBounds(request) || !ParseCrowdHeader(request, counts)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 容量照会では、シミュレーションを実行せずに必要なバイト数だけ返す。
    if (request.outputCapacity < counts.outputBytes || !request.output) {
        reply.outputBytes = static_cast<std::uint32_t>(counts.outputBytes);
        return ManagedBridgeStatus::BUFFER_TOO_SMALL;
    }
    // 入出力のメモリ範囲が重複している場合は拒否する。エラーで呼び出し元の入力スナップショットを上書きしない。
    if (OverlapsInputOutput(request, counts)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return Simulate(request, counts, reply);
}

ManagedBridgeStatus ManagedAiCrowdTransfer::Simulate(const ManagedBridgeRequest& request, const CrowdPacketCounts& counts,
    ManagedBridgeReply& reply)
{
    // バイト列を作業領域にコピーし、シミュレーションの結果を出力バッファと分離する。
    m_inFlight = true;
    struct FlightGuard {
        bool& flight;
        ~FlightGuard() { flight = false; }
    } guard{m_inFlight};
    std::size_t offset = HEADER_BYTES;
    ai::CrowdSettings settings{};
    std::memcpy(&settings, request.input + offset, sizeof(settings));
    offset += sizeof(settings);
    Read(request.input, offset, counts.profiles, m_profiles);
    Read(request.input, offset, counts.agents, m_agents);
    Read(request.input, offset, counts.threats, m_threats);
    Read(request.input, offset, counts.obstacles, m_obstacles);
    m_output.resize(counts.agents);
    ai::CrowdStats stats{};
    {
        FBZZ_PROFILE_SCOPE("LateScriptSystem::NativeCrowdStep");
        if (!ai::StepCrowd({settings, m_profiles, m_agents, m_threats, m_obstacles}, m_output, stats, m_workspace)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    // 全個体の更新に成功してから、統計とスロット順のスナップショットを公開する。
    std::memcpy(request.output, &stats, sizeof(stats));
    if (counts.agents) {
        std::memcpy(request.output + sizeof(stats), m_output.data(), counts.agents * sizeof(ai::CrowdAgent));
    }
    reply.index = counts.agents;
    reply.outputBytes = static_cast<std::uint32_t>(counts.outputBytes);
    return ManagedBridgeStatus::OK;
}
}
