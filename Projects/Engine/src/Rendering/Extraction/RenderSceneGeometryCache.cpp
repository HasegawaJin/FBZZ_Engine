/// @file    RenderSceneGeometryCache.cpp
/// @brief   静的メッシュ・フレーム共有ジオメトリ・スナップショットの寿命を管理する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderSceneGeometryCache.hpp"
#include "../../Scene/Systems/UI/CanvasGeometryGuard.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include "RenderSceneMaterialDemand.hpp"
#include "../Passes/Geometry/SceneGeometryPasses.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>


namespace fbzz::scene {

namespace render_extraction_detail {

namespace {

std::atomic<uint64_t> s_renderSceneSerial{ 0 };

enum class SnapshotBuffers { NONE, ITEMS, ITEMS_AND_OBJECTS };

/// @note 抽出スレッドごとに空配列の容量だけを保持する。項目は各 16 MiB、個体は各 8 MiB を最大 2 本ずつ。
class RenderGeometryStorage {
public:
    static constexpr size_t MAXIMUM_OBJECT_BYTES = 8u * 1024u * 1024u;
    void Borrow(renderer::RenderInputs& output, SnapshotBuffers buffers)
    {
        const std::lock_guard lock(m_mutex);
        BorrowLargestBuffer(m_items, output.items);
        if (buffers == SnapshotBuffers::ITEMS_AND_OBJECTS) {
            BorrowLargestBuffer(m_objects, output.geometry.EditObjects());
        }
    }
    void RecycleItems(std::vector<renderer::RenderMeshItem>&& items)
    {
        // 空きプールが GPU 資源の寿命を延ばさないよう、ロック前に変形チケットを解放する。
        items.clear();
        ReturnBuffer(m_items, std::move(items), 16u * 1024u * 1024u);
    }
    void RecycleObjects(std::vector<renderer::RenderObject>&& objects)
    {
        objects.clear();
        ReturnBuffer(m_objects, std::move(objects), MAXIMUM_OBJECT_BYTES);
    }
private:
    template<typename T>
    static void BorrowLargestBuffer(std::array<std::vector<T>, 2>& availableBuffers, std::vector<T>& output)
    {
        auto* largestBuffer = &availableBuffers.front();
        for (auto& buffer : availableBuffers)
            if (buffer.capacity() > largestBuffer->capacity()) {
                largestBuffer = &buffer;
            }
        output.swap(*largestBuffer);
    }
    template<typename T>
    void ReturnBuffer(std::array<std::vector<T>, 2>& availableBuffers, std::vector<T>&& retiredValues, size_t maximumBytes)
    {
        if (retiredValues.capacity() == 0 || retiredValues.capacity() > maximumBytes / sizeof(T)) {
            return;
        }
        // 最後の描画側所有者が別スレッドでも、元の抽出スレッドのプールへ返す。
        const std::lock_guard lock(m_mutex);
        for (auto& buffer : availableBuffers) {
            if (buffer.capacity() != 0) {
                continue;
            }
            buffer = std::move(retiredValues);
            return;
        }
    }
    std::mutex m_mutex;
    std::array<std::vector<renderer::RenderMeshItem>, 2> m_items;
    std::array<std::vector<renderer::RenderObject>, 2> m_objects;
};

const std::shared_ptr<RenderGeometryStorage>& GeometryStorage()
{
    thread_local const auto storage = std::make_shared<RenderGeometryStorage>();
    return storage;
}

struct RenderSnapshotLease {
    RenderSnapshotLease(std::shared_ptr<RenderGeometryStorage> owner, SnapshotBuffers buffers) : storage(std::move(owner))
    {
        if (buffers != SnapshotBuffers::NONE) {
            storage->Borrow(snapshot, buffers);
        }
    }
    ~RenderSnapshotLease()
    {
        storage->RecycleItems(std::move(snapshot.items));
        if (!snapshot.geometry.IsShared()) {
            storage->RecycleObjects(std::move(snapshot.geometry.EditObjects()));
        }
    }
    std::shared_ptr<RenderGeometryStorage> storage;
    renderer::RenderInputs snapshot;
};

std::shared_ptr<renderer::RenderInputs> MakeRenderSnapshot(SnapshotBuffers buffers)
{
    auto lease = std::make_shared<RenderSnapshotLease>(GeometryStorage(), buffers);
    auto* snapshot = &lease->snapshot;
    // 再入抽出や過去のビューを含め、最後の所有者が手放してから容量を返す。
    /// @see https://eel.is/c++draft/util.smartptr.shared.const 別名 shared_ptr の所有期間。
    return std::shared_ptr<renderer::RenderInputs>(std::move(lease), snapshot);
}

/// @note キャッシュの形状スナップショットが姿勢と差分を直接所有する。各ビューはその既存の所有権だけを共有する。
void ShareFrameGeometry(renderer::RenderInputs& view, const std::shared_ptr<const renderer::RenderInputs>& geometry)
{
    view.geometry.UseShared(std::shared_ptr<const renderer::RenderObjectGeometry>(geometry, &geometry->geometry.Read()));
}

std::shared_ptr<renderer::RenderInputs> PublishObjectGeometry(renderer::RenderInputs& source)
{
    auto geometry = MakeRenderSnapshot(SnapshotBuffers::NONE);
    geometry->geometry = std::move(source.geometry);
    ShareFrameGeometry(source, geometry);
    return geometry;
}

/// @note 材質抽出の再入で置換され得るため、コールバックをまたいでスロットを参照しない。
thread_local std::array<StaticSceneGeometry, 4> s_staticGeometry;
thread_local size_t s_nextStaticGeometry = 0;
thread_local uint64_t s_staticGeometryRevision = 0;

/// @note 内部公開済みのスナップショットだけを記録し、索引のない場合は全項目から探索する。
struct PreparedSnapshotItems {
    const renderer::RenderInputs* identity = nullptr;
    std::weak_ptr<const renderer::RenderInputs> owner;
    std::shared_ptr<const std::vector<uint32_t>> indices;
};
thread_local std::array<PreparedSnapshotItems, 32> s_preparedSnapshotItems;
thread_local size_t s_nextPreparedSnapshot = 0;

bool ShouldProfileFrameGeometry()
{
    if (!profiler::Profiler::IsEnabled()) {
        return false;
    }
    const auto filter = profiler::Profiler::GetRequestedCaptureFilter();
    return filter.scope == "RenderSystem::FrameGeometry"
        && (filter.category.empty() || filter.category == "Rendering");
}
/// @note 材質の有効状態は同フレーム中も変化するため、現在の値を照合してから共有姿勢を再利用する。
bool CanShareFrameGeometry(Scene& scene)
{
    const bool diagnostics = ShouldProfileFrameGeometry();
    std::optional<profiler::ProfileScope> scriptProfile;
    if (diagnostics) scriptProfile.emplace(
        profiler::ProfilerMarker("RenderSystem::FrameGeometry::ScriptGuard", "Rendering"));
    // C# の描画時コールバックは読み取り専用の Gizmo 問い合わせだけ。
    // Native の型と未解決のエントリは、副作用がないと判断できるまで共有しない。
    for (const auto id : scene.GetEntities<ScriptComponent>()) {
        const auto* component = scene.GetComponent<ScriptComponent>(id);
        if (!component || component->scripts.empty()) {
            return false;
        }
        const auto& managed = ManagedScriptRuntime::Instance();
        for (const auto& entry : component->scripts) {
            if (!entry.script || !managed.FindAdapter(entry.script.get())) {
                return false;
            }
        }
    }
    scriptProfile.reset();
    std::optional<profiler::ProfileScope> canvasProfile;
    if (diagnostics) canvasProfile.emplace(
        profiler::ProfilerMarker("RenderSystem::FrameGeometry::CanvasGuard", "Rendering"));
    return canvas_geometry_detail::CanShareCanvasFrameGeometry(scene);
}

bool CachedMeshVisibilityAndWindMatchScene(Scene& scene, const renderer::RenderInputs& geometry)
{
    std::optional<profiler::ProfileScope> eligibilityProfile;
    if (ShouldProfileFrameGeometry()) eligibilityProfile.emplace(
        profiler::ProfilerMarker("RenderSystem::FrameGeometry::Eligibility", "Rendering"));
    for (const auto& object : geometry.Objects()) {
        auto* go = scene.GetGameObject({ object.sourceIndex, object.sourceGeneration });
        if (!go) {
            return false;
        }
        const auto* component = go->GetComponent<MaterialComponent>();
        if (object.colorEligible != (!component || component->enabled)) {
            return false;
        }
        // 風境界は姿勢通知なしのアセット編集や、未解決だったアセットの準備完了でも変化する。
        const auto* skin = object.skinned ? go->GetComponent<SkinnedMeshRenderer>() : nullptr;
        if (ComputeLeafWindBoundsPadding(*go, skin ? skin->SubmeshCount() : 1) != object.leafWindBoundsPadding) {
            return false;
        }
    }
    return true;
}

/// @note 通常は形状抽出中に色描画の有効状態も読む。比較用の legacy 設定では従来の走査を使う。
bool UseFusedExtractionScans()
{
    const char* mode = std::getenv("FBZZ_RENDER_EXTRACTION_SCAN_MODE");
    const bool fused = !mode || std::strcmp(mode, "fused") == 0;
    static std::atomic<bool> configurationLogged{false};
    if (mode && !configurationLogged.exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stderr, "RENDER_EXTRACTION_SCAN_CONFIG mode=%s\n", fused ? "fused" : "legacy");
    }
    return fused;
}

FrameGeometryView BuildViewMeshInputsFromCache(RenderFrameGeometryCache& cache, bool fusedScans)
{
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::CachedGeometryInputs");
    auto snapshot = MakeRenderSnapshot(SnapshotBuffers::ITEMS);
    ShareFrameGeometry(*snapshot, cache.geometry);
    const auto& cachedView = cache.geometry->View();
    if (!cachedView.shadowBakeMeshObjects.empty() || !cachedView.meshExtensionPayloads.Empty()) {
        auto& view = snapshot->EditView();
        view.shadowBakeMeshObjects = cachedView.shadowBakeMeshObjects;
        view.meshExtensionPayloads = cachedView.meshExtensionPayloads;
    }
    snapshot->items.reserve(cache.itemGeometry.size());
    for (const auto& geometry : cache.itemGeometry) {
        snapshot->items.emplace_back().SetGeometry(geometry);
    }
    snapshot->sceneGeneration = cache.geometry->sceneGeneration;
    snapshot->frameStamp = cache.geometry->frameStamp;
    snapshot->snapshotSerial = NextRenderSnapshotSerial();
    if (fusedScans && cache.skinnedObjectRangeOwner == cache.geometry.get()
        && cache.skinnedObjectRangeSerial != 0
        && cache.skinnedObjectRangeSerial == cache.geometry->snapshotSerial) {
        return { std::move(snapshot), SkinnedObjectRange{ cache.skinnedObjectBegin, cache.skinnedObjectEnd } };
    }
    return { std::move(snapshot), std::nullopt };
}

/// @brief 後続ビューへ公開する形状キャッシュの、抽出時に決まった付帯情報。
struct GeometryPublishInfo {
    bool rayTracingInputs;                                     ///< レイトレーシング用の入力を含む形状か。
    renderer::ResourceEpoch resourceEpoch;                     ///< 形状を作った時点の資源の世代。
    uint64_t staticGeometryRevision;                           ///< 静的形状キャッシュのリビジョン。
    const std::optional<SkinnedObjectRange>& skinnedObjects;   ///< スキン付き物体の範囲 (融合走査のときだけ)。
};

void CacheMeshInputsForLaterViews(RenderFrameGeometryCache& cache, const RenderViewInputs& context,
    const std::shared_ptr<renderer::RenderInputs>& snapshot, const GeometryPublishInfo& info)
{
    const auto& skinnedObjects = info.skinnedObjects;
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::GeometryCachePublish");
    cache.materialResolver.reset();
    cache.scene = &context.scene;
    cache.resources = &context.resources;
    cache.frameStamp = context.frameCount;
    cache.resourceEpoch = info.resourceEpoch;
    cache.staticGeometryRevision = info.staticGeometryRevision;
    cache.rayTracingInputs = info.rayTracingInputs;
    cache.identityPalette = context.handles.bindPoseSkinningCB;
    auto geometry = PublishObjectGeometry(*snapshot);
    const auto& snapshotView = snapshot->View();
    if (!snapshotView.shadowBakeMeshObjects.empty() || !snapshotView.meshExtensionPayloads.Empty()) {
        auto& geometryView = geometry->EditView();
        geometryView.shadowBakeMeshObjects = snapshotView.shadowBakeMeshObjects;
        geometryView.meshExtensionPayloads = snapshotView.meshExtensionPayloads;
    }
    cache.itemGeometry.clear();
    cache.itemGeometry.reserve(snapshot->items.size());
    for (const auto& item : snapshot->items) {
        cache.itemGeometry.push_back(item.ShareGeometry());
    }
    geometry->snapshotSerial = snapshot->snapshotSerial;
    geometry->sceneGeneration = snapshot->sceneGeneration;
    geometry->frameStamp = snapshot->frameStamp;
    cache.skinnedObjectRangeOwner = skinnedObjects ? geometry.get() : nullptr;
    cache.skinnedObjectRangeSerial = skinnedObjects ? geometry->snapshotSerial : 0;
    cache.skinnedObjectBegin = skinnedObjects ? skinnedObjects->begin : 0;
    cache.skinnedObjectEnd = skinnedObjects ? skinnedObjects->end : 0;
    cache.geometry = std::move(geometry);
}

}

RenderFrameGeometryCache* ResolveSharedFrameGeometry(Scene& scene, RenderFrameGeometryCache* cache)
{
    if (!cache || CanShareFrameGeometry(scene)) {
        return cache;
    }

    // 描画コールバックに入るビューと後続ビューが、退役した形状を使い回さないようにする。
    cache->geometry.reset();
    cache->itemGeometry.clear();
    return nullptr;
}

uint64_t NextRenderSnapshotSerial()
{
    return ++s_renderSceneSerial;
}

void ShareMeshGeometryForViewCompletion(renderer::RenderInputs& snapshot)
{
    // 後段で材質・スキニングを補完する場合も、元のビューと同じ形状に対して検証した差分を保持する。
    if (!snapshot.geometry.IsShared() && snapshot.geometry.SpatialUpdate()) {
        PublishObjectGeometry(snapshot);
    }
}

std::shared_ptr<renderer::RenderInputs> ForkRenderInputsForMeshCompletion(
    const std::shared_ptr<const renderer::RenderInputs>& previous)
{
    auto completed = MakeRenderSnapshot(SnapshotBuffers::ITEMS);
    completed->items.assign(previous->items.begin(), previous->items.end());
    completed->SharePublishedView(*previous);
    // 既に共有されている姿勢の所有先を使い、直接所有の場合は公開済みの値を借りる。
    if (previous->geometry.IsShared()) {
        completed->geometry = previous->geometry;
    } else {
        ShareFrameGeometry(*completed, previous);
    }
    completed->snapshotSerial = NextRenderSnapshotSerial();
    completed->sceneGeneration = previous->sceneGeneration;
    completed->frameStamp = previous->frameStamp;
    return completed;
}

StaticSceneGeometry* FindStaticGeometry(Scene& scene, bool create)
{
    for (auto& cache : s_staticGeometry)
        if (cache.scene == &scene && cache.generation == scene.GetRenderSceneGeneration()) {
            return &cache;
        }
    if (!create) {
        return nullptr;
    }
    auto& cache = s_staticGeometry[s_nextStaticGeometry];
    s_nextStaticGeometry = (s_nextStaticGeometry + 1) % s_staticGeometry.size();
    cache = {};
    cache.scene = &scene;
    cache.generation = scene.GetRenderSceneGeneration();
    cache.revision = ++s_staticGeometryRevision;
    return &cache;
}

PreparedSnapshotLookup FindPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot)
{
    for (size_t offset = 0; offset < s_preparedSnapshotItems.size(); ++offset) {
        const size_t index = (s_nextPreparedSnapshot + s_preparedSnapshotItems.size() - 1 - offset) % s_preparedSnapshotItems.size();
        const auto& entry = s_preparedSnapshotItems[index];
        if (entry.identity == snapshot.get() && !entry.owner.expired()) {
            return {true, entry.indices};
        }
    }
    return {};
}

/// @note null の索引は既知の空集合。弱参照はスナップショットや GPU チケットの寿命を延ばさない。
void RememberPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot,
    std::shared_ptr<const std::vector<uint32_t>> indices)
{
    s_preparedSnapshotItems[s_nextPreparedSnapshot] = {snapshot.get(), snapshot, std::move(indices)};
    s_nextPreparedSnapshot = (s_nextPreparedSnapshot + 1) % s_preparedSnapshotItems.size();
}

std::shared_ptr<const std::vector<uint32_t>> OwnPreparedSnapshotItems(std::vector<uint32_t> indices)
{
    return indices.empty() ? nullptr : std::make_shared<const std::vector<uint32_t>>(std::move(indices));
}

void RecordPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot,
    std::vector<uint32_t> preparedItemIndices)
{
    RememberPreparedSnapshotItems(snapshot, OwnPreparedSnapshotItems(std::move(preparedItemIndices)));
}

FrameGeometryView GetOrBuildViewMeshInputs(const RenderViewInputs& context, RenderFrameGeometryCache* frameCache,
    bool rayTracingInputs, renderer::ResourceEpoch resourceEpoch)
{
    const bool fusedScans = UseFusedExtractionScans();
    const auto* staticGeometry = FindStaticGeometry(context.scene, false);
    const uint64_t staticGeometryRevision = staticGeometry ? staticGeometry->revision : 0;

    // 既存の形状を使えるのは、Scene・描画資源・フレームの世代が一致する場合に限る。
    if (staticGeometry && frameCache && frameCache->geometry) {
        const bool matchesScene = frameCache->scene == &context.scene
            && frameCache->geometry->sceneGeneration == context.scene.GetRenderSceneGeneration();
        const bool matchesFrame = matchesScene && frameCache->resources == &context.resources
            && frameCache->frameStamp == context.frameCount
            && frameCache->resourceEpoch == resourceEpoch;

        // 手軽に照合できる入力を先に確認し、候補の走査は再利用できそうな場合だけ行う。
        const bool matchesGeometryInputs = matchesFrame
            && frameCache->staticGeometryRevision == staticGeometryRevision
            && frameCache->rayTracingInputs == rayTracingInputs
            && frameCache->identityPalette == context.handles.bindPoseSkinningCB;
        // 同じ候補 ID のまま Renderer の種類や Component の寿命が変わる場合もある。
        const auto objects = frameCache->geometry->Objects();
        const size_t itemCount = objects.empty() ? 0 : static_cast<size_t>(objects.back().firstItem) + objects.back().itemCount;
        if (matchesGeometryInputs && staticGeometry->registrations == context.scene.AcquireMeshRegistrations()
            && frameCache->itemGeometry.size() == itemCount
            && CachedMeshVisibilityAndWindMatchScene(context.scene, *frameCache->geometry)) {
            return BuildViewMeshInputsFromCache(*frameCache, fusedScans);
        }
    }

    // 新しく抽出した不変の形状は、キャッシュを借りている場合だけ後続ビューへ公開する。
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::GeometryBuild");
    uint64_t builtStaticRevision = 0;
    auto snapshot = MakeRenderSnapshot(SnapshotBuffers::ITEMS_AND_OBJECTS);
    std::optional<SkinnedObjectRange> skinnedObjects;
    if (fusedScans) {
        skinnedObjects.emplace();
    }
    const GeometryBuildOptions options{
        .resources = &context.resources,
        .rayTracingInputs = rayTracingInputs,
        .extractItemMaterialState = false,
        .fuseColorEligibility = fusedScans,
        .identityPalette = context.handles.bindPoseSkinningCB,
    };
    BuildSceneMeshInputs(*snapshot, context.scene, context.frameCount,
        options, &builtStaticRevision, skinnedObjects ? &*skinnedObjects : nullptr);
    if (frameCache) {
        CacheMeshInputsForLaterViews(*frameCache, context, snapshot,
            { rayTracingInputs, resourceEpoch, builtStaticRevision, skinnedObjects });
    }
    return { std::move(snapshot), skinnedObjects };
}

}

using namespace render_extraction_detail;

void InvalidateCachedMeshInputs(Scene& scene, EntityID entity)
{
    if (!entity.IsValid()) {
        return;
    }
    if (auto* cache = FindStaticGeometry(scene, false)) {
        cache->revision = ++s_staticGeometryRevision;
    }
}

std::shared_ptr<const renderer::RenderInputs> PublishCompletedSkinningOutputs(RenderViewInputs& context)
{
    if (!context.renderInputs) {
        return {};
    }
    const auto findCurrentWrite = [](const renderer::RenderMeshItem& item) {
        if (!item.Geometry().preparedSkinning) {
            return renderer::PreparedSkinningWrite{};
        }
        const auto writes = item.Geometry().preparedSkinning->Writes();
        return item.Geometry().preparedSkinningWrite < writes.size() && item.Geometry().preparedSkinning->IsWriteCurrent(item.Geometry().preparedSkinningWrite) ? writes[item.Geometry().preparedSkinningWrite]
            : renderer::PreparedSkinningWrite{};
    };
    const auto cachedPreparedItems = FindPreparedSnapshotItems(context.renderInputs);
    if (cachedPreparedItems.known && !cachedPreparedItems.indices) {
        return {};
    }
    std::vector<uint32_t> discoveredPreparedItems;
    if (!cachedPreparedItems.known) {
        for (size_t itemIndex = 0; itemIndex < context.renderInputs->items.size(); ++itemIndex)
            if (context.renderInputs->items[itemIndex].Geometry().preparedSkinning) {
                discoveredPreparedItems.push_back(static_cast<uint32_t>(itemIndex));
            }
    }
    const std::span<const uint32_t> preparedItemIndices = cachedPreparedItems.known ? std::span<const uint32_t>(*cachedPreparedItems.indices)
        : std::span<const uint32_t>(discoveredPreparedItems);
    bool hasChangedOutput = false;
    for (uint32_t itemIndex : preparedItemIndices) {
        const auto& item = context.renderInputs->items[itemIndex];
        const auto write = findCurrentWrite(item);
        if (item.Geometry().deformedVertexBuffer != (write.recorded ? write.output : renderer::ResourceHandle<renderer::BufferTag>{}) || item.Geometry().deformedContentVersion != (write.recorded ? write.resultingVersion : 0)) {
            hasChangedOutput = true;
            break;
        }
    }
    if (!hasChangedOutput) {
        return {};
    }
    auto previous = context.renderInputs;
    auto completed = ForkRenderInputsForMeshCompletion(previous);
    for (uint32_t itemIndex : preparedItemIndices) {
        auto& item = completed->items[itemIndex];
        const auto write = findCurrentWrite(item);
        item.EditGeometry().deformedVertexBuffer = write.recorded ? write.output : renderer::ResourceHandle<renderer::BufferTag>{};
        item.EditGeometry().deformedContentVersion = write.recorded ? write.resultingVersion : 0;
    }
    RememberPreparedSnapshotItems(completed, cachedPreparedItems.known ? cachedPreparedItems.indices : OwnPreparedSnapshotItems(std::move(discoveredPreparedItems)));
    context.renderInputs = completed;
    material_demand_detail::RetargetBindings(previous, completed);
    return previous;
}

}
