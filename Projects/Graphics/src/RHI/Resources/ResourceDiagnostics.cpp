/// @file    ResourceDiagnostics.cpp
/// @brief   ResourceDiagnostics の実装: 生存資源の集計とリーク見張り。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 終了時の取り残しと、フレームをまたいで増え続ける資源を発生位置ごとに数えてログへ出す。
#include <Graphics/RHI/Resources/ResourceDiagnostics.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <mutex>
#include <tuple>
#include <utility>

namespace fbzz::renderer {

namespace {

// 「どのファイルの何行目で作られたリソースか」ごとの集計 (個数と合計バイト数)。リソースのリーク調査に使う。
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
// 生きているリソースの一覧を、作られた場所 (確保元の名前・ファイル・行) ごとにまとめ、個数の多い順に並べて返す。
std::vector<OriginTotal> SummarizeByOrigin(const std::vector<core::AllocationInfo>& live)
{
    std::vector<OriginTotal> totals;
    for (const core::AllocationInfo& info : live) {
        // すでに同じ作成場所の行があるか探し、あればそこへ加算、なければ新しい行を作る。
        const auto found = std::find_if(totals.begin(), totals.end(), [&](const OriginTotal& t) {
            return t.line == info.line && t.file == info.file && t.allocatorName == info.allocatorName;
        });
        OriginTotal& total = (found != totals.end())
            ? *found
            : totals.emplace_back(OriginTotal{ info.allocatorName, info.file, info.line, 0, 0 });
        // 個数と合計バイト数を加算する。
        ++total.count;
        total.bytes += info.size;
    }
    // 個数の多い順に並べる。増え続けているリソースほど上に来る。
    std::sort(totals.begin(), totals.end(), [](const OriginTotal& a, const OriginTotal& b) {
        return a.count > b.count;
    });
    return totals;
}

// 集計結果を警告ログへ出す。maxRows 行までに絞り、超えた分は「あと何か所」とだけ書く。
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

// 診断機能を、調べる対象のリソース管理に結び付ける。
ResourceDiagnostics::ResourceDiagnostics(const ResourceManager& manager)
    : m_manager(manager)
{
}

// 終了時に、まだ解放されていないリソースがあれば警告ログに出す (リーク検出)。
// リソース管理の破棄の最初に呼ぶ。何も残っていなければ何も出さない。
void ResourceDiagnostics::LogLiveDebugResources() const
{
    // 作成場所ごとに集計して、上位 8 か所をログに出す。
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

// 診断の対象となるリソースの置き場 (プール) を、種類ごとにまとめて返す。
// 種類が増えたらここに足せば、個数・バイト数・一覧の集計がすべて追従する。
auto ResourceDiagnostics::DebugResourcePools() const
{
    const ResourceRegistry& registry = m_manager;
    return std::tie(registry.m_shaders, registry.m_textures, registry.m_buffers, registry.m_constantBuffers,
                    registry.m_pipelineStates, registry.m_renderTargets, registry.m_structuredBuffers,
                    registry.m_accelerationStructures);
}

// 生きているリソースの合計バイト数を返す。
// 空のライティング用テクスチャは別のロックで守られているため、ロックを取って最後に足している。
std::size_t ResourceDiagnostics::GetLiveDebugResourceBytes() const
{
    const ResourceRegistry& registry = m_manager;
    const auto bytes = std::apply([](const auto&... pools) { return (pools.GetLiveDebugBytes() + ...); }, DebugResourcePools());
    std::lock_guard lock(registry.m_skyLightingMutex);
    return bytes + registry.m_skyLightingTextures.GetLiveDebugBytes();
}

// 生きているリソースの合計個数を返す。数え方はバイト数版と同じ。
std::size_t ResourceDiagnostics::GetLiveDebugResourceCount() const
{
    const ResourceRegistry& registry = m_manager;
    const auto count = std::apply([](const auto&... pools) { return (pools.GetLiveDebugCount() + ...); }, DebugResourcePools());
    std::lock_guard lock(registry.m_skyLightingMutex);
    return count + registry.m_skyLightingTextures.GetLiveDebugCount();
}

// 毎フレーム呼ばれる、リソースの増えすぎの見張り。GPU 検証ビルド (FBZZ_GPU_VALIDATION) でだけ働く。
// 合計バイト数が長い間増え続けていたら、リークの疑いとして作成場所の上位を警告ログに出す。
void ResourceDiagnostics::TickLeakWatchdog()
{
#if defined(FBZZ_GPU_VALIDATION)
    // 連続で増え続けた «フレーム数» のしきい値。まばらな生成 (シーン読み込み・
    // プールの立ち上がり) で鳴らないよう、数秒ぶん増え続けたときだけ疑う。
    // 180 フレームは 60fps で約 3 秒。
    constexpr uint32_t kGrowthFrames = 180;
    // 同じ実行で何度も出しても読み切れない。上限を決めて黙る。
    constexpr uint32_t kMaxReports = 3;

    // エディタは 1 フレームで Scene / Game の 2 面を描く。フレームが変わったときだけ数える。
    // 同じフレームに複数回呼ばれても、1 回だけ数えるようにする。
    const uint64_t frameStamp = m_manager.Lifetime().FrameStamp();
    if (m_watchdogFrame == frameStamp) {
        return;
    }
    m_watchdogFrame = frameStamp;

    // 今のバイト数が前回より増えていれば連続増加を 1 進め、増えていなければ連続記録を 0 に戻す。
    const std::size_t bytes = GetLiveDebugResourceBytes();
    if (bytes > m_watchdogLastBytes) {
        ++m_watchdogGrowthFrames;
    } else {
        m_watchdogGrowthFrames = 0;
    }
    m_watchdogLastBytes = bytes;

    // しきい値に届いていない、または報告回数の上限なら何もしない。報告したら連続記録を戻す。
    if (m_watchdogGrowthFrames < kGrowthFrames || m_watchdogReportCount >= kMaxReports) {
        return;
    }
    m_watchdogGrowthFrames = 0;
    ++m_watchdogReportCount;

    std::vector<core::AllocationInfo> live;
    CollectLiveDebugResources(live);
    FBZZ_LOG_WARN("ResourceManager: renderer resources grew for %u consecutive frames "
                  "(now %zu resources / %zu bytes). most frequent origins first:",
                  kGrowthFrames, live.size(), bytes);
    LogOriginTotals(SummarizeByOrigin(live), 8);
#endif
}

// 生きているリソースの情報 (確保元・サイズなど) を、すべてのプールから集めて out に追加する。
void ResourceDiagnostics::CollectLiveDebugResources(std::vector<core::AllocationInfo>& out) const
{
    const ResourceRegistry& registry = m_manager;
    std::apply([&out](const auto&... pools) { (pools.CollectLiveDebugInfo(out), ...); }, DebugResourcePools());
    std::lock_guard lock(registry.m_skyLightingMutex);
    registry.m_skyLightingTextures.CollectLiveDebugInfo(out);
}

} // namespace fbzz::renderer
