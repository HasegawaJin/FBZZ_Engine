/// @file    RenderSceneSpatialQueries.cpp
/// @brief   ライト視錐台の和集合を使った影候補の検索と診断出力。
/// @author  Hasegawa Jin
/// @date    2026-10-23
/// @note 影を落とす物体の候補を、ライトごとの視錐台 (ライトから見える範囲) に入るものだけに絞り込む処理。
/// @note 全物体を 1 つずつ調べる代わりに、BVH (物体を囲む箱を木構造にまとめ、箱ごとに丸ごと除外できる空間の索引) を使う。
/// @note 1 フレームの流れでは、影マップを描く前に呼ばれ、描く対象の候補の一覧を作る。
/// @note 動作は環境変数で切り替える診断用の設定で決まり、既定は全件を調べる方式 (LINEAR)。
#include "RenderSceneSpatialQueries.hpp"
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <io.h>
#include <mutex>
#include <share.h>
#include <string>
#include <sys/stat.h>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::renderer::spatial_detail {
namespace {
/// 環境変数から読んだ設定。プロセスの開始後に変わらないので、最初に 1 度だけ読む。
struct Configuration {
    IndexOptions options;  ///< 索引のオプション。
    bool validate = false;  ///< 結果を検証するか。
    std::string tracePath;  ///< トレース出力のパス。
};

std::string EnvironmentValue(const char* name)
{
    // 環境変数の値を文字列で返す。未設定なら空文字列。

    // _dupenv_s は値を複製して返す Windows の安全な取得関数。使い終えたら free で返す必要がある。
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || !value) {
        return {};
    }
    const std::string result(value);
    std::free(value);
    return result;
}

const Configuration& Config()
{
    // 設定を返す。初回の呼び出しで環境変数を読み、以降は同じ値を使う。
    // FBZZ_MESH_SPATIAL_MODE: bvh / validate (BVH で調べ、全件走査の結果と突き合わせる) / auto / それ以外 (全件走査)。
    // FBZZ_MESH_SPATIAL_DENSE_UPDATE: 多くの物体が動いたときの更新方式 (refit = 木の箱だけ更新、linear = 全件走査へ切り替え、既定は再構築)。
    // FBZZ_MESH_SPATIAL_UPDATE_MODE: stable で安定した更新方式。FBZZ_MESH_SPATIAL_TRACE: 診断記録の出力先ファイル。
    static const Configuration config = [] {
        Configuration value;
        const auto mode = EnvironmentValue("FBZZ_MESH_SPATIAL_MODE");
        if (mode == "bvh" || mode == "validate") {
            value.options.mode = QueryMode::BVH;
        }
        else if (mode == "auto") {
            value.options.mode = QueryMode::AUTO;
        }
        // 検証モードなら、BVH の結果が全件走査の結果と一致するかを毎回確かめる。
        value.validate = mode == "validate";
        // 物体が 64 個未満のときは、木を作るより全件走査の方が速いので木を使わない。
        value.options.minimumTreeItems = 64;
        const auto dense = EnvironmentValue("FBZZ_MESH_SPATIAL_DENSE_UPDATE");
        if (dense == "refit") {
            value.options.denseUpdate = DenseUpdate::REFIT;
        }
        else if (dense == "linear") {
            value.options.denseUpdate = DenseUpdate::LINEAR;
        }
        if (EnvironmentValue("FBZZ_MESH_SPATIAL_UPDATE_MODE") == "stable") {
            value.options.updateMode = UpdateMode::STABLE;
        }
        std::fprintf(stderr, "SPATIAL_UPDATE_CONFIG mode=%s\n", value.options.updateMode == UpdateMode::STABLE ? "stable" : "legacy");
        value.tracePath = EnvironmentValue("FBZZ_MESH_SPATIAL_TRACE");
        return value;
    }();
    return config;
}

BvhDebugPublication& DebugPublication()
{
    // エディターの BVH 可視化 (デバッグ表示) のための要求と結果を受け渡す共有の窓口。
    static BvhDebugPublication publication;
    return publication;
}

/// @note frameStamp は抽出側、contextFrameStamp は資源コンテキスト側のフレーム番号。記録する値は整数のみ。
#define FBZZ_SPATIAL_TRACE_COLUMNS(X) \
    X(snapshotSerial, batch.snapshot->snapshotSerial) X(frameStamp, batch.snapshot->frameStamp) \
    X(contextFrameStamp, context.frameStamp) X(sceneGeneration, batch.snapshot->sceneGeneration) \
    X(objectCount, batch.snapshot->Objects().size()) X(diagnosticsAvailable, !batch.fullScan || batch.validationMismatch) \
    X(cascadeCount, std::clamp(cascades, 0, kMaxShadowCascades)) \
    X(punctualCount, std::clamp(context.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows)) \
    X(sources, batch.update.sources) X(staticSources, batch.update.staticSources) \
    X(dynamicSources, batch.update.dynamicSources) X(unboundedSources, batch.update.unboundedSources) \
    X(changedBounds, batch.update.changedBounds) X(changedMembership, batch.update.changedMembership) \
    X(witnessedSources, batch.update.witnessedSources) X(deltaApplied, batch.deltaApplied) X(geometryReused, batch.geometryReused) \
    X(rebuiltTrees, batch.update.rebuiltTrees) X(refittedTrees, batch.update.refittedTrees) \
    X(refitSortedAncestors, batch.update.refitSortedAncestors) X(refitScannedNodes, batch.update.refitScannedNodes) \
    X(refittedLeaves, batch.update.refittedLeaves) X(treeNodes, batch.update.nodes) \
    X(activeSlotRetainedBytes, batch.update.retainedBytes) X(visitedNodes, batch.query.visitedNodes) \
    X(testedLeaves, batch.query.testedLeaves) X(candidates, batch.query.candidates) X(batchCandidates, batch.Size()) \
    X(fullScan, batch.fullScan) X(indexRefreshed, batch.refreshed) X(validated, batch.validated) \
    X(validationMismatch, batch.validationMismatch) X(linearQuery, batch.query.linear) \
    X(numericFallback, batch.query.numericFallback) X(denseLinearFallback, batch.update.denseLinearFallback)

/// 診断記録の 1 行。上の X マクロの列 (名前と値の式の一覧) から、同じ名前のフィールドを自動で作る (列を足すだけで項目が増える)。
struct SpatialTraceRow {
    uint64_t ordinal = 0;
#define FBZZ_SPATIAL_TRACE_FIELD(name, expression) uint64_t name = 0;
    FBZZ_SPATIAL_TRACE_COLUMNS(FBZZ_SPATIAL_TRACE_FIELD)
#undef FBZZ_SPATIAL_TRACE_FIELD
};
static_assert(std::is_trivially_copyable_v<SpatialTraceRow>);

const char* ModeName(QueryMode mode, bool validate)
{
    // 診断記録のヘッダーに書く、方式の名前を返す。
    if (validate) {
        return "validate";
    }
    return mode == QueryMode::BVH ? "bvh" : (mode == QueryMode::AUTO ? "auto" : "linear");
}
const char* DenseName(DenseUpdate mode)
{
    return mode == DenseUpdate::REFIT ? "refit" : (mode == DenseUpdate::LINEAR ? "linear" : "rebuild");
}
const char* UpdateName(UpdateMode mode)
{
    return mode == UpdateMode::STABLE ? "stable" : "legacy";
}

/// @note 診断専用。行の確保・ロック・コピーが計測へ影響するため、時間計測ではトレースを無効にする。
/// @note Graphics の終了処理の前に記録側を停止する。記録行はシーンや資源を参照しない。
/// 診断記録を貯めて、プロセス終了時 (デストラクター) にまとめてファイル (1 行 1 JSON) へ書き出す入れ物。
/// 複数スレッドから呼ばれうるので、行の追加はミューテックス (同時に 1 つだけ入れる鍵) で守る。
class SpatialTraceCapture {
public:
    static constexpr size_t MAX_ROWS = 4096;  ///< 記録する行数の上限。
    explicit SpatialTraceCapture(const Configuration& config)
        : m_path(config.tracePath), m_mode(config.options.mode), m_dense(config.options.denseUpdate),
          m_updateMode(config.options.updateMode), m_validate(config.validate)
    {
        m_rows.reserve(MAX_ROWS);
    }

    /// 1 行を追加する。上限を超えた分は貯めず、捨てた数だけ数える。
    void Add(SpatialTraceRow row)
    {
        std::lock_guard lock(m_mutex);
        row.ordinal = m_seen++;
        if (m_rows.size() < MAX_ROWS) {
            m_rows.push_back(row);
        }
        else {
            ++m_dropped;
        }
    }

    /// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/sopen-s-wsopen-s _sopen_s の排他的な出力ファイル作成。
    /// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/fdopen-wfdopen _fdopen 成功後のファイル記述子の所有権。
    /// 終了時に貯めた行をファイルへ書き出す。既存のファイルは上書きせず (_O_EXCL)、新しく作れないときは何も書かない。
    ~SpatialTraceCapture()
    {
        int descriptor = -1;
        const int error = _sopen_s(&descriptor, m_path.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY | _O_NOINHERIT,
            _SH_DENYRW, _S_IREAD | _S_IWRITE);
        if (error != 0) {
            std::fprintf(stderr, "MeshSpatialTrace: cannot create new output (errno=%d): %s\n", error, m_path.c_str());
            return;
        }
        // ファイル記述子を FILE* に変換する。成功後は fclose が記述子も閉じる。失敗したときだけ自分で閉じる。
        auto* output = _fdopen(descriptor, "wb");
        if (!output) {
            _close(descriptor);
            std::fprintf(stderr, "MeshSpatialTrace: cannot open output stream\n");
            return;
        }
        // 1 行目: 設定と形式を示すヘッダー。続いて各行、最後に件数の要約を書く。
        const auto* mode = ModeName(m_mode, m_validate);
        const auto* dense = DenseName(m_dense);
        const auto* updateMode = UpdateName(m_updateMode);
        std::fprintf(output, "{\"kind\":\"header\",\"schema\":\"fbzz.mesh-spatial.v1\",\"capacity\":%zu,"
            "\"mode\":\"%s\",\"densePolicy\":\"%s\",\"updateMode\":\"%s\",\"timing\":false,\"memoryScope\":\"active-slot-capacity\","
            "\"traceRowBytes\":%zu,\"traceCapacityBytes\":%zu}\n",
            MAX_ROWS, mode, dense, updateMode, sizeof(SpatialTraceRow), m_rows.capacity() * sizeof(SpatialTraceRow));
        for (const auto& row : m_rows) {
            std::fprintf(output, "{\"kind\":\"row\",\"ordinal\":%llu,\"mode\":\"%s\",\"densePolicy\":\"%s\",\"updateMode\":\"%s\"",
                static_cast<unsigned long long>(row.ordinal), mode, dense, updateMode);
#define FBZZ_SPATIAL_TRACE_WRITE(name, expression) \
            std::fprintf(output, ",\"" #name "\":%llu", static_cast<unsigned long long>(row.name));
            FBZZ_SPATIAL_TRACE_COLUMNS(FBZZ_SPATIAL_TRACE_WRITE)
#undef FBZZ_SPATIAL_TRACE_WRITE
            std::fputs("}\n", output);
        }
        std::fprintf(output, "{\"kind\":\"summary\",\"storedRows\":%zu,\"droppedRows\":%llu,\"seenRows\":%llu,\"complete\":true}\n",
            m_rows.size(), static_cast<unsigned long long>(m_dropped), static_cast<unsigned long long>(m_seen));
        // 書き込みの失敗は、フラッシュ (ディスクへの書き出し) が行われる fclose の後で確定するので、両方確認する。
        const bool failed = std::ferror(output) != 0;
        const int closed = std::fclose(output);
        if (failed || closed != 0) {
            std::fprintf(stderr, "MeshSpatialTrace: output write failed\n");
        }
    }

private:
    std::string m_path;  ///< トレース出力のパス。
    QueryMode m_mode;  ///< 問い合わせの方式。
    DenseUpdate m_dense;  ///< 変更が多いときの更新方式。
    UpdateMode m_updateMode;  ///< 更新方式。
    bool m_validate;  ///< 結果を検証するか。
    std::mutex m_mutex;  ///< 行の記録を保護するミューテックス。
    std::vector<SpatialTraceRow> m_rows;  ///< 記録した行。
    uint64_t m_seen = 0, m_dropped = 0;  ///< 見た行数と、上限超過で捨てた行数。
};

SpatialTraceCapture& TraceCapture()
{
    // 診断記録の入れ物を返す。初めて使うときに作る。
    static SpatialTraceCapture capture(Config());
    return capture;
}

void RecordTrace(const RenderPassInputs& context, int cascades, const CandidateBatch& batch)
{
    // 今回の候補収集の結果を診断記録に 1 行追加する。出力先が指定されていなければ何もしない。
    if (Config().tracePath.empty()) {
        return;
    }
    SpatialTraceRow row;
#define FBZZ_SPATIAL_TRACE_CAPTURE(name, expression) row.name = static_cast<uint64_t>(expression);
    FBZZ_SPATIAL_TRACE_COLUMNS(FBZZ_SPATIAL_TRACE_CAPTURE)
#undef FBZZ_SPATIAL_TRACE_CAPTURE
    TraceCapture().Add(row);
}
#undef FBZZ_SPATIAL_TRACE_COLUMNS
} // namespace

bool MeshSpatialQueriesEnabled()
{
    // BVH などの空間索引による絞り込みが有効かを返す。全件走査 (LINEAR) のときは false で、呼び出し側は従来どおり全物体を調べる。
    const auto& config = Config();
    // 診断記録が有効なら、終了時にファイルを書き出せるよう、ここで入れ物を先に作っておく。
    if (!config.tracePath.empty()) {
        (void)TraceCapture();
    }
    return config.options.mode != QueryMode::LINEAR;
}

CandidateBatch CollectShadowCandidates(const RenderPassInputs& context, ResourceHandle<RenderTargetTag> outputRT,
    const RenderCullingState& culling, uint32_t updateMask)
{
    // 影を描く対象の候補を集める。対象は、今フレーム更新するカスケード (カメラからの距離で分けた複数枚の影マップ) と、
    // 点光源・スポットライトの影ビューの視錐台のいずれかに入る可能性のある物体。updateMask のビットが更新するカスケード。
    // 空間索引が無効な場合やシーンが無い場合は、空の結果 (呼び出し側が全件を調べる) を返す。
    CandidateBatch batch;
    batch.snapshot = context.renderInputs;
    if (!MeshSpatialQueriesEnabled() || !batch.snapshot) {
        return batch;
    }
    FBZZ_PROFILE_SCOPE("RenderMeshSpatial::ShadowCandidates");
    // 問い合わせる視錐台の一覧 (volumes) を作る。まず更新対象のカスケード、続けて点光源・スポットライトのビュー。
    std::array<const math::Frustum*, kMaxShadowCascades + kMaxPunctualShadows> volumes{};
    size_t count = 0;
    for (int cascade = 0; cascade < kMaxShadowCascades; ++cascade) {
        if ((updateMask & (1u << cascade)) != 0) {
            volumes[count++] = &context.Lighting().shadowCascades[cascade].frustum;
        }
    }
    const int directionalCount = static_cast<int>(count);
    for (int view = 0; view < std::clamp(context.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows); ++view) {
        volumes[count++] = &context.Lighting().punctualShadowViews[view].frustum;
    }
    // 空間索引のキャッシュ。フレームをまたいで使い回し、物体が少ししか動いていなければ差分だけ更新する (スレッドごとに持つ)。
    // thread_local でも他スレッドからの無効化漏れは起きない。Collect が毎回スナップショットの公開番号・フレーム・シーン世代で照合し、違えば作り直すため、無効化の通知を必要としない。
    static thread_local RenderSceneSpatialCache cache;
    // エディターが BVH の可視化を要求しているときだけ、デバッグ用の情報も一緒に集める。
    const auto ticket = DebugPublication().Begin(batch.snapshot->sceneGeneration, outputRT.id, outputRT.gen);
    std::shared_ptr<RenderBvhDebugSnapshot> debug;
    if (ticket.revision != 0) {
        debug = std::make_shared<RenderBvhDebugSnapshot>();
        debug->requestRevision = ticket.revision;
        debug->contextFrameStamp = context.frameStamp;
        debug->viewOutputId = outputRT.id;
        debug->viewOutputGeneration = outputRT.gen;
    }
    // 視錐台の和集合に入る物体の候補を取り出す。
    batch = cache.Collect(batch.snapshot, culling.cullingBoundsPadding,
        std::span<const math::Frustum* const>(volumes.data(), count), Config().options,
        CollectDebugOptions{Config().validate, debug ? &ticket.request : nullptr, debug.get()});
    // 検証モードで BVH の結果が全件走査と食い違ったら、エラーを出して全件走査の結果に切り替える。
    if (batch.validationMismatch) {
        FBZZ_LOG_ERROR("RenderMeshSpatial BVH union differs from current linear bounds; using full shadow candidate scan");
    }
    // 診断記録とデバッグ表示用の情報を出力する。
    RecordTrace(context, directionalCount, batch);
    if (debug) {
        DebugPublication().Publish(ticket, std::move(debug));
    }
    return batch;
}

} // namespace fbzz::renderer::spatial_detail

namespace fbzz::renderer {

void RenderBvhDebug::SetRequest(const RenderBvhDebugRequest& request)
{
    // エディターから BVH 可視化の要求 (どのシーン・どのビューか) を受け取る。
    // 要求が変わったら、すぐに「待機中」(または「全件走査モードで利用不可」) の状態を公開して、画面が古い結果を出し続けないようにする。
    auto& publication = spatial_detail::DebugPublication();
    if (!publication.SetRequest(request)) {
        return;
    }
    const auto ticket = publication.Begin(request.sceneGeneration, request.viewOutputId, request.viewOutputGeneration);
    if (ticket.revision == 0) {
        return;
    }
    auto snapshot = std::make_shared<RenderBvhDebugSnapshot>();
    snapshot->requestRevision = ticket.revision;
    snapshot->sceneGeneration = ticket.request.sceneGeneration;
    snapshot->viewOutputId = ticket.request.viewOutputId;
    snapshot->viewOutputGeneration = ticket.request.viewOutputGeneration;
    snapshot->availability = spatial_detail::Config().options.mode == spatial_detail::QueryMode::LINEAR
        ? RenderBvhDebugAvailability::LINEAR_MODE : RenderBvhDebugAvailability::WAITING;
    publication.Publish(ticket, std::move(snapshot));
}

std::shared_ptr<const RenderBvhDebugSnapshot> RenderBvhDebug::GetSnapshot()
{
    // 最新の BVH 可視化データ (読み取り専用の共有スナップショット) を返す。
    return spatial_detail::DebugPublication().Snapshot();
}

void RenderBvhDebug::Invalidate()
{
    // 公開済みの BVH 可視化データを無効にする。シーンの切り替えなどで古いデータを見せないために呼ぶ。
    spatial_detail::DebugPublication().Invalidate();
}

} // namespace fbzz::renderer
