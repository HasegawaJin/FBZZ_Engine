/// @file    RenderSceneSpatialQueries.hpp
/// @brief   ビュー別の視錐台から、不変のスナップショットを保持する描画候補列を得る。
/// @author  Hasegawa Jin
/// @date    2026-10-23
#pragma once
#include <Graphics/Api.hpp>

#include "RenderMeshFrustumQuery.hpp"
#include "RenderMeshSpatialIndex.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::renderer {
struct RenderPassInputs;
struct RenderCullingState;
}
namespace fbzz::renderer::spatial_detail {

struct BvhDebugCaptureTicket {
    RenderBvhDebugRequest request;  ///< デバッグ取得の要求。
    uint64_t revision = 0;  ///< 要求の版。
};

/// @brief ビュー別の BVH 診断要求と応答をスレッド間で同期する。
/// @note 保持するのは上限付きの不変な診断値。描画スナップショットや BVH 本体は所有しない。
class BvhDebugPublication {
public:
    bool SetRequest(const RenderBvhDebugRequest& request)
    {
        auto bounded = request;
        bounded.maxNodes = (std::min)(bounded.maxNodes, RENDER_BVH_DEBUG_MAX_NODES);
        if (bounded.sceneGeneration == 0) {
            bounded.enabled = false;
        }
        std::lock_guard lock(m_mutex);
        if (bounded == m_request) {
            return false;
        }
        m_request = bounded;
        ++m_revision;
        m_snapshot.reset();
        m_enabled.store(bounded.enabled, std::memory_order_release);
        return true;
    }

    [[nodiscard]] BvhDebugCaptureTicket Begin(uint64_t sceneGeneration, uint32_t viewOutputId = 0,
        uint32_t viewOutputGeneration = 0) const
    {
        if (!m_enabled.load(std::memory_order_acquire)) {
            return {};
        }
        std::lock_guard lock(m_mutex);
        const bool matchingView = m_request.viewOutputId == 0 || (m_request.viewOutputId == viewOutputId
            && m_request.viewOutputGeneration == viewOutputGeneration);
        return m_request.enabled && m_request.sceneGeneration == sceneGeneration && matchingView ? BvhDebugCaptureTicket{m_request, m_revision}
            : BvhDebugCaptureTicket{};
    }

    void Publish(const BvhDebugCaptureTicket& ticket, std::shared_ptr<const RenderBvhDebugSnapshot> snapshot)
    {
        if (!snapshot || ticket.revision == 0) {
            return;
        }
        std::lock_guard lock(m_mutex);
        if (!m_request.enabled || ticket.revision != m_revision || snapshot->requestRevision != ticket.revision
            || snapshot->sceneGeneration != m_request.sceneGeneration || snapshot->nodes.size() > m_request.maxNodes) {
            return;
        }
        if (m_request.viewOutputId != 0 && (snapshot->viewOutputId != m_request.viewOutputId
            || snapshot->viewOutputGeneration != m_request.viewOutputGeneration)) {
            return;
        }
        if (m_snapshot && snapshot->contextFrameStamp < m_snapshot->contextFrameStamp) {
            return;
        }
        m_snapshot = std::move(snapshot);
    }

    [[nodiscard]] std::shared_ptr<const RenderBvhDebugSnapshot> Snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_snapshot;
    }

    void Invalidate()
    {
        std::lock_guard lock(m_mutex);
        m_request.enabled = false;
        ++m_revision;
        m_snapshot.reset();
        m_enabled.store(false, std::memory_order_release);
    }

private:
    mutable std::mutex m_mutex;  ///< デバッグ状態を保護するミューテックス。
    std::atomic<bool> m_enabled{false};  ///< デバッグ取得が有効か。
    RenderBvhDebugRequest m_request;  ///< 現在の要求。
    uint64_t m_revision = 1;  ///< 現在の要求の版。
    std::shared_ptr<const RenderBvhDebugSnapshot> m_snapshot;  ///< 最新のスナップショット。
};

/// @brief 候補を参照先のスナップショットとともに保持する。
/// @note fullScan の場合は ordinals が空でも Objects() 全体が候補になる。
struct CandidateBatch {
    std::shared_ptr<const RenderInputs> snapshot;  ///< 問い合わせ対象のシーン (共有する不変値)。
    std::vector<uint32_t> ordinals;  ///< 候補の物体の添字。
    UpdateDiagnostics update;  ///< 更新の診断。
    QueryDiagnostics query;  ///< 問い合わせの診断。
    bool fullScan = true, refreshed = false, validated = false, validationMismatch = false;  ///< 全件走査したか・更新したか・検証したか・検証が食い違ったか。
    bool deltaApplied = false, geometryReused = false;  ///< 差分を適用したか・形状を再利用したか。

    [[nodiscard]] size_t Size() const { return fullScan ? (snapshot ? snapshot->Objects().size() : 0) : ordinals.size(); }
    /// @pre position は [0, Size()) の候補列添字。戻り値は snapshot->Objects() の添字。
    [[nodiscard]] uint32_t ObjectIndex(size_t position) const
    {
        return fullScan ? static_cast<uint32_t>(position) : ordinals[position];
    }
};

/// @brief Collect の検証と BVH 診断取得の指定。
struct CollectDebugOptions {
    bool validate = false;  ///< 線形走査の結果と照合して検証するか。
    const RenderBvhDebugRequest* request = nullptr;  ///< BVH 診断の要求。nullptr なら取得しない。
    RenderBvhDebugSnapshot* snapshot = nullptr;  ///< 診断の書き込み先。request が有効なときだけ使う。
};

/// @brief シーンごとに形状境界を再利用するビュー横断キャッシュ。
/// @note インスタンスは 1 スレッドで使う。通常経路では thread_local の有限スロットに保持する。
/// @note 配列領域が再利用されるため、公開版は shared_ptr の所有者と公開番号・フレーム・シーン世代で照合する。
/// @note キャッシュの更新後も、返却済みの候補は各候補列が所有するスナップショットを指す。
class RenderSceneSpatialCache {
public:
    /// @param[in] padding 正のワールド境界半径に加える余白 [m]。負値は 0 として扱う。
    /// @param[in] frusta 候補を集める視錐台の和集合。各視錐台は呼び出し中だけ参照する。
    /// @param[in] debug 検証と診断取得の指定。
    [[nodiscard]] CandidateBatch Collect(std::shared_ptr<const RenderInputs> snapshot, float padding,
        std::span<const math::Frustum* const> frusta, const IndexOptions& options, const CollectDebugOptions& debug = {})
    {
        CandidateBatch batch;
        batch.snapshot = std::move(snapshot);
        auto* capture = BeginDebugCapture(batch, frusta.size(), debug);
        if (!batch.snapshot || options.mode == QueryMode::LINEAR || batch.snapshot->sceneGeneration == 0) {
            return batch;
        }
        auto& slot = SlotFor(batch.snapshot->sceneGeneration);
        const bool sameOwner = !slot.owner.owner_before(batch.snapshot) && !batch.snapshot.owner_before(slot.owner);
        const bool samePublication = batch.snapshot->snapshotSerial != 0 && sameOwner
            && slot.serial == batch.snapshot->snapshotSerial && slot.frame == batch.snapshot->frameStamp;
        const bool compatible = slot.padding == std::bit_cast<uint32_t>(padding) && SameOptions(slot.options, options);
        if (!samePublication || !compatible) {
            RefreshSlot(slot, batch, padding, options, compatible);
        }
        batch.update = slot.update;
        if (!batch.refreshed) {
            batch.update.changedBounds = batch.update.changedMembership = 0;
            batch.update.witnessedSources = 0;
            batch.update.rebuiltTrees = batch.update.refittedTrees = batch.update.refittedLeaves = 0;
            batch.update.refitSortedAncestors = batch.update.refitScannedNodes = 0;
        }
        {
            FBZZ_PROFILE_SCOPE("RenderMeshSpatial::QueryUnion");
            RenderMeshFrustumQuery(slot.index).QueryUnion(frusta, batch.ordinals, batch.query, options.mode, debug.request, capture);
        }
        batch.fullScan = false;
        if (debug.validate) {
            ValidateUnion(slot, batch, frusta, padding, options, capture);
        }
        return batch;
    }

private:
    /// @note スナップショットは Component の寿命トークンを持たない。抽出側の差分記録が置換と確定した境界を記録する。
    static MeshSource Project(const RenderObject& object, float padding)
    {
        return {{object.sourceIndex, object.sourceGeneration, 0, object.skinned}, object.boundsCenter,
            object.boundsRadius > 0 ? object.boundsRadius + (std::max)(padding, 0.0f) : 0.0f, object.skinned};
    }

    /// すべての物体を境界へ射影して sources へ詰め直す。差分を使えないときの再構築と、検証用の参照索引の両方が使う。
    static void ProjectAll(std::span<const RenderObject> objects, float padding, std::vector<MeshSource>& sources)
    {
        sources.clear();
        sources.reserve(objects.size());
        for (const auto& object : objects) {
            sources.push_back(Project(object, padding));
        }
    }

    struct Slot {
        uint64_t generation = 0, serial = 0, frame = 0;  ///< 世代・通し番号・フレーム番号。
        uint64_t geometryVersion = 0;  ///< 形状の版。
        uint32_t padding = 0;  ///< 構造体の整列用の詰め物。
        std::weak_ptr<const RenderInputs> owner;  ///< このスロットを作ったシーン (弱参照)。
        IndexOptions options;  ///< 索引のオプション。
        RenderMeshSpatialIndex index;  ///< 空間索引。
        std::vector<MeshSource> sources;  ///< 索引へ登録した元の列。
        UpdateDiagnostics update;  ///< 更新の診断。
    };

    Slot& SlotFor(uint64_t generation)
    {
        // 最新の公開版が退役したシーンのスロットは、他シーンの問い合わせ時に解放する。
        for (auto& slot : m_slots) {
            if (slot.generation != 0 && slot.generation != generation && slot.owner.expired()) {
                slot = {};
            }
        }
        for (auto& slot : m_slots) {
            if (slot.generation == generation) {
                return slot;
            }
        }
        for (auto& slot : m_slots) {
            if (slot.generation == 0) {
                slot.generation = generation;
                return slot;
            }
        }
        auto& slot = m_slots[m_nextSlot];
        m_nextSlot = (m_nextSlot + 1) % m_slots.size();
        slot = {};
        slot.generation = generation;
        return slot;
    }

    /// 診断の取得先を初期化して返す。要求が無効、またはシーン世代が合わなければ nullptr。
    static RenderBvhDebugSnapshot* BeginDebugCapture(const CandidateBatch& batch, size_t frustumCount, const CollectDebugOptions& debug)
    {
        auto* capture = debug.request && debug.request->enabled && debug.snapshot && batch.snapshot
            && debug.request->sceneGeneration == batch.snapshot->sceneGeneration ? debug.snapshot : nullptr;
        if (!capture) {
            return nullptr;
        }
        capture->sceneGeneration = batch.snapshot->sceneGeneration;
        capture->snapshotSerial = batch.snapshot->snapshotSerial;
        capture->frameStamp = batch.snapshot->frameStamp;
        capture->shadowVolumeCount = static_cast<uint32_t>(frustumCount);
        capture->availability = RenderBvhDebugAvailability::LINEAR_MODE;
        capture->nodes.clear();
        capture->totalNodes = capture->unboundedSources = capture->visitedNodes = capture->testedLeaves = capture->candidates = 0;
        capture->examinedNodes = capture->selectionSourcesExamined = 0;
        capture->truncated = capture->selectedFound = capture->selectedLookupTruncated = false;
        return capture;
    }

    /// 抽出側の差分記録 (journal) を使って、変わった物体だけを射影し直して索引へ反映する。使えなければ false。
    bool TryApplyJournal(Slot& slot, CandidateBatch& batch, std::span<const RenderObject> objects,
        const RenderSpatialUpdate& journal, float padding, const IndexOptions& options)
    {
        for (uint32_t ordinal : journal.changedObjectOrdinals) {
            if (ordinal >= objects.size()) {
                return false;
            }
        }
        {
            FBZZ_PROFILE_SCOPE("RenderMeshSpatial::SourceProjection");
            for (uint32_t ordinal : journal.changedObjectOrdinals) {
                slot.sources[ordinal] = Project(objects[ordinal], padding);
            }
        }
        FBZZ_PROFILE_SCOPE("RenderMeshSpatial::WitnessAndUpdate");
        batch.deltaApplied = slot.index.ApplyChanges(batch.snapshot->sceneGeneration, slot.sources,
            journal.changedObjectOrdinals, options, slot.update);
        return batch.deltaApplied;
    }

    /// スロットの索引を現在のスナップショットへ更新する。形状が同じ版なら再利用し、差分が使えれば差分、無理なら全件を作り直す。
    void RefreshSlot(Slot& slot, CandidateBatch& batch, float padding, const IndexOptions& options, bool compatible)
    {
        const auto objects = batch.snapshot->Objects();
        const auto* journal = batch.snapshot->geometry.SpatialUpdate();
        const bool knownJournal = options.updateMode == UpdateMode::STABLE && journal && journal->version != 0
            && journal->objectCount == objects.size();
        const bool matchingShape = compatible && slot.sources.size() == objects.size();
        batch.geometryReused = knownJournal && matchingShape && slot.geometryVersion == journal->version;
        if (!batch.geometryReused) {
            const bool canApply = knownJournal && matchingShape && !journal->fullReplacement && journal->baseVersion != 0
                && journal->version > journal->baseVersion && slot.geometryVersion == journal->baseVersion;
            if (!(canApply && TryApplyJournal(slot, batch, objects, *journal, padding, options))) {
                {
                    FBZZ_PROFILE_SCOPE("RenderMeshSpatial::SourceProjection");
                    ProjectAll(objects, padding, slot.sources);
                }
                FBZZ_PROFILE_SCOPE("RenderMeshSpatial::WitnessAndUpdate");
                slot.update = slot.index.Refresh(batch.snapshot->sceneGeneration, slot.sources, options);
            }
            slot.update.retainedBytes += slot.sources.capacity() * sizeof(MeshSource);
            batch.refreshed = true;
        }
        slot.geometryVersion = knownJournal ? journal->version : 0;
        slot.owner = batch.snapshot;
        slot.serial = batch.snapshot->snapshotSerial;
        slot.frame = batch.snapshot->frameStamp;
        slot.padding = std::bit_cast<uint32_t>(padding);
        slot.options = options;
    }

    /// 線形走査で作り直した参照の結果と、索引の結果が一致するかを検証する。食い違えば全件走査へ戻し、そのスロットの公開版を捨てる。
    void ValidateUnion(Slot& slot, CandidateBatch& batch, std::span<const math::Frustum* const> frusta, float padding,
        const IndexOptions& options, RenderBvhDebugSnapshot* capture)
    {
        FBZZ_PROFILE_SCOPE("RenderMeshSpatial::ValidateUnion");
        QueryDiagnostics referenceDiagnostics;
        std::vector<uint32_t> reference;
        std::vector<MeshSource> currentSources;
        ProjectAll(batch.snapshot->Objects(), padding, currentSources);
        RenderMeshSpatialIndex referenceIndex;
        auto referenceOptions = options;
        referenceOptions.mode = QueryMode::LINEAR;
        (void)referenceIndex.Refresh(batch.snapshot->sceneGeneration, currentSources, referenceOptions);
        RenderMeshFrustumQuery(referenceIndex).QueryUnion(frusta, reference, referenceDiagnostics, QueryMode::LINEAR);
        batch.validated = true;
        batch.validationMismatch = reference != batch.ordinals;
        if (!batch.validationMismatch) {
            return;
        }
        if (capture) {
            capture->availability = RenderBvhDebugAvailability::VALIDATION_FAILED;
            capture->nodes.clear();
        }
        batch.fullScan = true;
        batch.ordinals.clear();
        // 検証に失敗した形状の公開版は、後続の差分適用や同一版の再利用の基点にしない。
        slot.geometryVersion = 0;
        slot.owner.reset();
        slot.serial = 0;
    }

    std::array<Slot, 4> m_slots;  ///< 空間索引のスロット。
    size_t m_nextSlot = 0;  ///< 次に使うスロット。
};

/// @note 未設定・linear では境界変換と索引更新を省く。環境変数はプロセス内の初回呼び出しで確定する。
[[nodiscard]] FBZZ_GRAPHICS_API bool MeshSpatialQueriesEnabled();
/// @note 影の候補はライト視錐台の和集合で求める。カメラや反射面の可視判定とは独立する。
/// @param[in] context 照明 (カスケードと点光源の影ビューの視錐台)・シーン入力・フレーム番号を持つ入力データ。
/// @param[in] outputRT このビューの出力先。BVH の可視化の要求を、どのビューの結果かで照合するために使う。
/// @param[in] culling カリング設定。境界球に足す余白 (cullingBoundsPadding) だけを読む。
/// @param[in] updateMask 今フレーム更新するカスケードのビット集合。
[[nodiscard]] FBZZ_GRAPHICS_API CandidateBatch CollectShadowCandidates(const RenderPassInputs& context,
    ResourceHandle<RenderTargetTag> outputRT, const RenderCullingState& culling, uint32_t updateMask);

} // namespace fbzz::renderer::spatial_detail
