/// @file    ResourceManagerDiagnostics.cpp
/// @brief   ResourceManager の診断: 生存資源の集計とリーク見張り。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 終了時の取り残しと、フレームをまたいで増え続ける資源を発生位置ごとに数えてログへ出す。
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include "ResourceManagerLifetime.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/Renderer/Shaders/BuiltinShader.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <cstdint>
#include <functional>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <tuple>
#include <utility>

namespace fbzz::renderer {

namespace {

struct OriginTotal {
    const char* allocatorName = "Unknown";
    const char* file = "Unknown";
    int         line = 0;
    std::size_t count = 0;
    std::size_t bytes = 0;
};

/// @note 生存リソースを «発生位置ごとの本数» に畳んで、多い順に返す。
/// @note プロセス寿命のキャッシュ (シェーダー/テクスチャ/既定メッシュ) は最後まで生きているのが
/// @note       正しく、生の一覧では数百行のうちどれが漏れなのか読めない。同じ file:line の本数で
/// @note       並べれば «撒いた数だけ増えているもの» が一目で分かる。
std::vector<OriginTotal> SummarizeByOrigin(const std::vector<core::AllocationInfo>& live)
{
    std::vector<OriginTotal> totals;
    for (const core::AllocationInfo& info : live) {
        const auto found = std::find_if(totals.begin(), totals.end(), [&](const OriginTotal& t) {
            return t.line == info.line && t.file == info.file && t.allocatorName == info.allocatorName;
        });
        OriginTotal& total = (found != totals.end())
            ? *found
            : totals.emplace_back(OriginTotal{ info.allocatorName, info.file, info.line, 0, 0 });
        ++total.count;
        total.bytes += info.size;
    }
    std::sort(totals.begin(), totals.end(), [](const OriginTotal& a, const OriginTotal& b) {
        return a.count > b.count;
    });
    return totals;
}

void LogOriginTotals(const std::vector<OriginTotal>& totals, std::size_t maxRows)
{
    const std::size_t reportCount = (std::min)(totals.size(), maxRows);
    for (std::size_t i = 0; i < reportCount; ++i) {
        const OriginTotal& total = totals[i];
        FBZZ_LOG_WARN("  x%zu %s %zu bytes (%s:%d)",
                      total.count, total.allocatorName, total.bytes, total.file, total.line);
    }
    if (totals.size() > reportCount) {
        FBZZ_LOG_WARN("  ... %zu more origins", totals.size() - reportCount);
    }
}

} // namespace

void ResourceManager::LogLiveDebugResources() const
{
    std::vector<core::AllocationInfo> live;
    CollectLiveDebugResources(live);
    if (live.empty()) {
        return;
    }

    FBZZ_LOG_WARN("ResourceManager shutdown: %zu renderer resources still held (%zu bytes) — "
                  "process-lifetime caches are expected here; look for one origin with an unusual count",
                  live.size(), GetLiveDebugResourceBytes());
    LogOriginTotals(SummarizeByOrigin(live), 16);
}

auto ResourceManager::DebugResourcePools() const
{
    return std::tie(m_shaders, m_textures, m_buffers, m_constantBuffers,
                    m_pipelineStates, m_renderTargets, m_structuredBuffers, m_accelerationStructures);
}

std::size_t ResourceManager::GetLiveDebugResourceBytes() const
{
    const auto bytes = std::apply([](const auto&... pools) { return (pools.GetLiveDebugBytes() + ...); }, DebugResourcePools());
    std::lock_guard lock(m_skyLightingMutex);
    return bytes + m_skyLightingTextures.GetLiveDebugBytes();
}

std::size_t ResourceManager::GetLiveDebugResourceCount() const
{
    const auto count = std::apply([](const auto&... pools) { return (pools.GetLiveDebugCount() + ...); }, DebugResourcePools());
    std::lock_guard lock(m_skyLightingMutex);
    return count + m_skyLightingTextures.GetLiveDebugCount();
}

void ResourceManager::TickLeakWatchdog()
{
#if defined(FBZZ_GPU_VALIDATION)
    // 連続で増え続けた «フレーム数» のしきい値。まばらな生成 (シーン読み込み・
    // プールの立ち上がり) で鳴らないよう、数秒ぶん増え続けたときだけ疑う。
    constexpr uint32_t kGrowthFrames = 180;
    // 同じ実行で何度も出しても読み切れない。上限を決めて黙る。
    constexpr uint32_t kMaxReports = 3;

    // エディタは 1 フレームで Scene / Game の 2 面を描く。フレームが変わったときだけ数える。
    if (m_watchdogFrame == FrameStamp()) {
        return;
    }
    m_watchdogFrame = FrameStamp();

    const std::size_t bytes = GetLiveDebugResourceBytes();
    if (bytes > m_watchdogLastBytes) {
        ++m_watchdogGrowthFrames;
    } else {
        m_watchdogGrowthFrames = 0;
    }
    m_watchdogLastBytes = bytes;

    if (m_watchdogGrowthFrames < kGrowthFrames || m_watchdogReportCount >= kMaxReports) {
        return;
    }
    m_watchdogGrowthFrames = 0;
    ++m_watchdogReportCount;

    std::vector<core::AllocationInfo> live;
    CollectLiveDebugResources(live);
    FBZZ_LOG_WARN("ResourceManager: renderer resources grew for %u consecutive frames "
                  "(now %zu resources / %zu bytes). 発生位置の多い順:",
                  kGrowthFrames, live.size(), bytes);
    LogOriginTotals(SummarizeByOrigin(live), 8);
#endif
}

void ResourceManager::CollectLiveDebugResources(std::vector<core::AllocationInfo>& out) const
{
    std::apply([&out](const auto&... pools) { (pools.CollectLiveDebugInfo(out), ...); }, DebugResourcePools());
    std::lock_guard lock(m_skyLightingMutex);
    m_skyLightingTextures.CollectLiveDebugInfo(out);
}

} // namespace fbzz::renderer
