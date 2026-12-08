/// @file    SkinningTrace.hpp
/// @brief   Engine と Graphics が1回の Skinning 処理で共有する計測契約。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <cstdint>

#include <Graphics/Api.hpp>

namespace fbzz::renderer::skinning_trace_detail {
/// @note Update fields count void API calls/argument bytes; dispatch successes mean TryDispatch returned true.
struct RequestCounters {
    uint64_t bonePaletteUploadCalls = 0, bonePaletteUploadBytes = 0;  ///< ボーンパレットの転送回数とバイト数。
    uint64_t backendRowPoolCreateAttempts = 0, backendRowPoolCreateSuccesses = 0, backendRowPoolReuses = 0;  ///< バックエンドの行プールの作成試行数・成功数・再利用数。
    uint64_t backendDispatchAttempts = 0, backendDispatchSuccesses = 0, backendDispatchedVertexCount = 0;  ///< バックエンドの Dispatch の試行数・成功数・処理した頂点数。
};
/// @note Graphics owns the TLS pointer; Engine borrows only stack-owned counters and restores nested callers.
FBZZ_GRAPHICS_API RequestCounters* ExchangeRequestCounters(RequestCounters* counters);

class RequestCounterScope {
public:
    explicit RequestCounterScope(RequestCounters* counters) : m_active(counters != nullptr)
    {
        if (m_active) {
            m_previous = ExchangeRequestCounters(counters);
        }
    }
    ~RequestCounterScope() { if (m_active) ExchangeRequestCounters(m_previous); }
    RequestCounterScope(const RequestCounterScope&) = delete;
    RequestCounterScope& operator=(const RequestCounterScope&) = delete;
private:
    RequestCounters* m_previous = nullptr;  ///< 1 つ前のカウンター。スコープを抜けると戻す。
    bool m_active = false;  ///< このスコープがカウンターを差し替えたか。
};
} // namespace fbzz::renderer::skinning_trace_detail
