/// @file    RenderSceneGeometryCache.cpp
/// @brief   静的メッシュ・フレーム共有ジオメトリ・スナップショットの寿命を管理する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderSceneGeometryCache.hpp"
#include "../../Scene/Systems/UI/CanvasGeometryGuard.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include "RenderObjectBounds.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <atomic>
#include <mutex>
#include <utility>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>


namespace fbzz::scene {

namespace render_extraction_detail {

namespace {

/// 描画入力 (スナップショット) に付ける通し番号の発行元。全抽出スレッドが共有するので atomic にしている。
/// 用語: atomic は、複数スレッドが同時に触っても途中の値が見えず、増減が取りこぼされない変数。
/// 番号は互いに区別できればよく、ほかのデータの可視性を担わないので、既定の順序 (seq_cst) のままの ++ で足りる (性能が問題になる場所ではないため最も単純な指定にしている)。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> s_renderSceneSerial{ 0 };

enum class SnapshotBuffers { NONE, ITEMS, ITEMS_AND_OBJECTS };

/// @note 抽出スレッドごとに空配列の容量だけを保持する。項目は各 16 MiB、個体は各 8 MiB を最大 2 本ずつ。
/// 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、1 つ以上が書き込みであること。C++ では未定義動作になる。
/// このクラスは「空の vector の容量だけを使い回す」置き場。抽出のたびに大きな配列を確保し直すと遅いので、前回の確保済みの容量を借りて返す。
/// 置き場の本体は抽出スレッドごとに 1 つ (GeometryStorage の thread_local) だが、返す側が別スレッド (描画を終える最後の所有者) になりうるので、m_mutex で守る。
class RenderGeometryStorage {
public:
    static constexpr size_t MAXIMUM_OBJECT_BYTES = 8u * 1024u * 1024u;
    void Borrow(renderer::RenderInputs& output, SnapshotBuffers buffers)
    {
        // 呼ばれるスレッド: 抽出を実行するスレッド (置き場の持ち主)。ただし、別のスレッドが同時に Recycle で返却しうる。
        // m_items / m_objects (2 本ずつの配列) を読んで swap するので、返却側の書き込みと重ならないよう m_mutex を取る。取らないと、返却の途中の配列を借りて壊れる。
        // 範囲は借りる処理 (largest を選んで swap) だけで、重い抽出処理はロックの外で行う。
        const std::lock_guard lock(m_mutex);
        BorrowLargestBuffer(m_items, output.items);
        if (buffers == SnapshotBuffers::ITEMS_AND_OBJECTS) {
            BorrowLargestBuffer(m_objects, output.geometry.EditObjects());
        }
    }
    void RecycleItems(std::vector<renderer::RenderMeshItem>&& items)
    {
        // 呼ばれるスレッド: スナップショットの最後の所有者が手放したスレッド。描画側 (別スレッド) のこともある。
        // clear() はロックを取る前に行う。clear が走らせる要素のデストラクター (GPU 資源の参照を手放す処理) は重く、ロックを持ったまま実行するとほかのスレッドを待たせるうえ、ロックの中で別のロックを取る事態にもなりうるため。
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
        // 呼ばれるスレッド: 任意 (最後の所有者のスレッド)。置き場は抽出スレッドが借りるのと同じものなので、返す処理と借りる処理が同時に起きうる。
        // ロックの範囲は、空き (容量 0) の枠を探して move で入れる処理だけ。探してから入れる 2 手の間に別のスレッドが同じ枠を取らないよう、ひとまとめにロックする。
        // 入れ終わったら戻る。空きが無ければ何も入れずに vector を捨てる (枠は 2 本しか無く、増やさない)。
        const std::lock_guard lock(m_mutex);
        for (auto& buffer : availableBuffers) {
            if (buffer.capacity() != 0) {
                continue;
            }
            buffer = std::move(retiredValues);
            return;
        }
    }
    /// m_items と m_objects (どちらも 2 本の空き枠) を守る mutex。借りる側 (抽出スレッド) と返す側 (任意のスレッド) の両方が触る。
    std::mutex m_mutex;
    std::array<std::vector<renderer::RenderMeshItem>, 2> m_items;
    std::array<std::vector<renderer::RenderObject>, 2> m_objects;
};

const std::shared_ptr<RenderGeometryStorage>& GeometryStorage()
{
    // 呼ばれるスレッド: 抽出を実行するスレッド。thread_local は「スレッドごとに別の実体を持つ変数」で、各抽出スレッドが自分専用の置き場を持つ。
    // 借りる側が常に自分専用の置き場を使うので、借りる処理同士でロックを取り合うことは無い (返却との競合だけが mutex の対象)。
    // shared_ptr にしているのは寿命のため。置き場は、スレッド終了で thread_local が破棄されても、スナップショット (RenderSnapshotLease) がまだ参照していれば生き続ける。これで、別スレッドが後から返却しても、破棄済みの置き場へ書く事故が起きない。
    thread_local const auto storage = std::make_shared<RenderGeometryStorage>();
    return storage;
}

/// スナップショットの配列を置き場から借りて、最後の所有者が手放したときに返す RAII。
/// 借りるのはコンストラクター (抽出スレッド)、返すのはデストラクター (最後の所有者のスレッドで、抽出スレッドとは別かもしれない)。
/// storage を shared_ptr で持つので、返却時に置き場が必ず生きている (上の GeometryStorage の説明を参照)。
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
    // 呼ばれるスレッド: 抽出を実行するスレッド。借りる処理は、この関数の中のコンストラクターで同期的に終わる。
    // 返された shared_ptr は別スレッド (描画側) へ渡ってよい。参照カウントの増減は atomic で、最後の 1 本が消えたスレッドがデストラクターを実行する。
    auto lease = std::make_shared<RenderSnapshotLease>(GeometryStorage(), buffers);
    auto* snapshot = &lease->snapshot;
    // 再入抽出や過去のビューを含め、最後の所有者が手放してから容量を返す。
    /// @see https://eel.is/c++draft/util.smartptr.shared.const 別名 shared_ptr の所有期間。
    return std::shared_ptr<renderer::RenderInputs>(std::move(lease), snapshot);
}

/// @note キャッシュの形状スナップショットが姿勢を直接所有する。各ビューはその既存の所有権だけを共有する。
void ShareFrameGeometry(renderer::RenderInputs& view, const std::shared_ptr<const renderer::RenderInputs>& geometry)
{
    view.geometry.UseShared(std::shared_ptr<const std::vector<renderer::RenderObject>>(geometry, &geometry->geometry.Read()));
}

std::shared_ptr<renderer::RenderInputs> PublishObjectGeometry(renderer::RenderInputs& source)
{
    auto geometry = MakeRenderSnapshot(SnapshotBuffers::NONE);
    geometry->geometry = std::move(source.geometry);
    ShareFrameGeometry(source, geometry);
    return geometry;
}

/// @note 材質抽出の再入で置換され得るため、コールバックをまたいでスロットを参照しない。
/// 以下 2 つの thread_local は、抽出スレッドごとの静的形状キャッシュ。各スレッドが自分専用の実体を持つので、ロックは要らない。
/// 引き換えに、スレッドをまたいでは共有されない。別のスレッドで抽出するビューは、自分のキャッシュを最初から作る。
/// そのため「キャッシュを無効にする」操作は、呼んだスレッドのキャッシュだけでは足りない (s_invalidationEpoch の説明を参照)。
thread_local std::array<StaticSceneGeometry, 4> s_staticGeometry;
thread_local size_t s_nextStaticGeometry = 0;

/// 静的形状キャッシュの revision の発行元。全スレッドで 1 本の atomic にして、どのスレッドが発行した番号も重ならず比較できるようにする。
/// 以前はスレッドごとに 0 から数えていたので、別のスレッドの revision と偶然同じ値になり、古い形状を再利用してしまう余地があった。
/// 番号は互いに区別できればよく、ほかのデータの可視性を担わないので relaxed で足りる (可視性は s_invalidationEpoch の release/acquire が担う)。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> s_staticGeometryRevision{ 0 };

/// InvalidateCachedMeshInputs が呼ばれた回数 (無効化の世代番号)。シーンを変更するスレッドが進め、各抽出スレッドが自分のキャッシュを読む前に比べる。
/// 無効化の書き手は 1 つのスレッドでも、効かせたい相手のキャッシュは thread_local で別のスレッドにあるので、直接は書き換えられない。
/// そこで「無効化があった」ことだけを共有の atomic に置き、各スレッドが読むときに自分の見た世代と比べて、違えば自分のキャッシュの revision を進める (遅延無効化)。
/// 進める側は release、読む側は acquire で対にする。これで、無効化の前にシーンへ書いた変更 (位置や有効状態) が、世代の変化を見た抽出スレッドには必ず先に見える。
/// relaxed だと、世代の変化は見えてもシーンの変更がまだ見えず、古い内容で再抽出してしまいうる。
/// 世代は Scene を区別しない (全 Scene のキャッシュの revision が進む)。余分に進んでも、フレーム内の形状キャッシュを作り直すだけで、結果は変わらない。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> s_invalidationEpoch{ 0 };

/// このスレッドのキャッシュがどの世代まで反映したか (thread_local なのでロック不要)。s_invalidationEpoch より小さければ、無効化を取り込んでいない。
thread_local uint64_t s_observedInvalidationEpoch = 0;

/// このスレッドの静的形状キャッシュへ、ほかのスレッドが行った無効化を取り込む。キャッシュを読む前に必ず呼ぶ。
/// 呼ばれるスレッド: 抽出スレッド。自分の thread_local だけを書くのでロックは要らない。
void ApplyPendingInvalidations()
{
    const uint64_t epoch = s_invalidationEpoch.load(std::memory_order_acquire);
    if (epoch == s_observedInvalidationEpoch) {
        return;
    }
    s_observedInvalidationEpoch = epoch;
    for (auto& cache : s_staticGeometry) {
        if (cache.scene) {
            cache.revision = ++s_staticGeometryRevision;
        }
    }
}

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

FrameGeometryView BuildViewMeshInputsFromCache(const RenderFrameGeometryCache& cache)
{
    // 呼ばれるスレッド: ビューの抽出を実行するスレッド。cache はそのフレームの抽出を担当するスレッドが 1 本だけ触る前提で、ロックは無い。
    // cache->geometry は共有の不変データ (shared_ptr) で、ここでは読むだけ。各ビューが同じ形状を安全に共有できるのは、公開後に書き換えないからである。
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
    return { std::move(snapshot), SkinnedObjectRange{ cache.skinnedObjectBegin, cache.skinnedObjectEnd } };
}

/// @brief 後続ビューへ公開する形状キャッシュの、抽出時に決まった付帯情報。
struct GeometryPublishInfo {
    bool rayTracingInputs;                                     ///< レイトレーシング用の入力を含む形状か。
    renderer::ResourceEpoch resourceEpoch;                     ///< 形状を作った時点の資源の世代。
    uint64_t staticGeometryRevision;                           ///< 静的形状キャッシュのリビジョン。
    SkinnedObjectRange skinnedObjects;                         ///< スキン付き物体を包含する範囲。
};

void CacheMeshInputsForLaterViews(RenderFrameGeometryCache& cache, const RenderViewInputs& context,
    const std::shared_ptr<renderer::RenderInputs>& snapshot, const GeometryPublishInfo& info)
{
    // 呼ばれるスレッド: 抽出を実行するスレッド。cache (RenderFrameGeometryCache) の複数メンバーを書き換えるが、ロックは取らない。
    // 前提: 1 つの cache を同時に触るのは 1 本の抽出スレッドだけ。これらのメンバーは「一組で整合する」ので、2 つのスレッドが交互に書くと不整合になる。
    // 後続のビューへの受け渡し: geometry は PublishObjectGeometry で不変にしてから cache.geometry へ入れる。入れたあとに書き換えない約束で、後続のビューが読むだけで済む。
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::GeometryCachePublish");
    cache.materialResolver.reset();
    cache.scene = &context.scene;
    cache.resources = &context.resources;
    cache.frameStamp = context.frameCount;
    cache.resourceEpoch = info.resourceEpoch;
    cache.staticGeometryRevision = info.staticGeometryRevision;
    cache.rayTracingInputs = info.rayTracingInputs;
    cache.identityPalette = renderer::ReadPart<renderer::SkinningComputeResources>(context).bindPoseSkinningCB;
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
    cache.skinnedObjectBegin = info.skinnedObjects.begin;
    cache.skinnedObjectEnd = info.skinnedObjects.end;
    // 最後に公開する。geometry への書き込み (snapshotSerial など) をすべて終えたあとで cache へ渡すので、後続のビューは完成した形状だけを見る。
    // 渡した時点から geometry を書き換えてはならない (std::move で持ち主を cache へ移し、この関数の手元には残さない)。
    cache.geometry = std::move(geometry);
}

}

RenderFrameGeometryCache* ResolveSharedFrameGeometry(Scene& scene, RenderFrameGeometryCache* cache)
{
    if (!cache || CanShareFrameGeometry(scene)) {
        return cache;
    }

    // 呼ばれるスレッド: ビューの抽出を実行するスレッド (抽出の入口)。
    // 共有できない場合は、キャッシュの形状と項目を捨てて nullptr を返す。捨てることで、描画コールバックが形状を書き換えうる状況で、後続のビューが古い共有形状を読むのを防ぐ。
    // 描画コールバックに入るビューと後続ビューが、退役した形状を使い回さないようにする。
    cache->geometry.reset();
    cache->itemGeometry.clear();
    return nullptr;
}

uint64_t NextRenderSnapshotSerial()
{
    // 呼ばれるスレッド: 任意の抽出スレッド。++ は atomic の不可分な加算で、複数スレッドが同時に呼んでも同じ番号を 2 回返さない。
    return ++s_renderSceneSerial;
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
    // 呼ばれるスレッド: 抽出スレッド。s_staticGeometry は thread_local なので、自分のスレッドのキャッシュだけを探す (ロック不要)。
    // 探す前に、ほかのスレッドが行った InvalidateCachedMeshInputs を自分のキャッシュへ取り込む (取り込まないと、無効化したのに古い revision のまま形状を再利用してしまう)。
    ApplyPendingInvalidations();
    // 同じシーン・同じ世代のものがあれば再利用する。無ければ create のときだけ、古いものを順に (リング状に) 上書きして作る。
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

FrameGeometryView GetOrBuildViewMeshInputs(const RenderViewInputs& context, RenderFrameGeometryCache* frameCache,
    bool rayTracingInputs, renderer::ResourceEpoch resourceEpoch)
{
    // 呼ばれるスレッド: ビューの抽出を実行するスレッド。frameCache は 1 フレーム分の共有キャッシュで、その持ち主の抽出スレッドだけが触る前提 (ロックは無い)。
    // 流れ: (1) 使い回せるキャッシュがあれば不変の形状を共有して返す → (2) 無ければ新しく抽出し、キャッシュを借りていれば後続のビューへ公開する。
    // 後続ビューへ渡すのは「公開後は書き換えない不変の形状」なので、読む側にロックは要らない。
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
            && frameCache->identityPalette == renderer::ReadPart<renderer::SkinningComputeResources>(context).bindPoseSkinningCB;
        // 同じ候補 ID のまま Renderer の種類や Component の寿命が変わる場合もある。
        const auto objects = frameCache->geometry->Objects();
        const size_t itemCount = objects.empty() ? 0 : static_cast<size_t>(objects.back().firstItem) + objects.back().itemCount;
        if (matchesGeometryInputs && staticGeometry->registrations == context.scene.AcquireMeshRegistrations()
            && frameCache->itemGeometry.size() == itemCount
            && CachedMeshVisibilityAndWindMatchScene(context.scene, *frameCache->geometry)) {
            return BuildViewMeshInputsFromCache(*frameCache);
        }
    }

    // 新しく抽出した不変の形状は、キャッシュを借りている場合だけ後続ビューへ公開する。
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::GeometryBuild");
    uint64_t builtStaticRevision = 0;
    auto snapshot = MakeRenderSnapshot(SnapshotBuffers::ITEMS_AND_OBJECTS);
    SkinnedObjectRange skinnedObjects;
    const GeometryBuildOptions options{
        .resources = &context.resources,
        .rayTracingInputs = rayTracingInputs,
        .identityPalette = renderer::ReadPart<renderer::SkinningComputeResources>(context).bindPoseSkinningCB,
    };
    BuildSceneMeshInputs(*snapshot, context.scene, context.frameCount,
        options, &builtStaticRevision, &skinnedObjects);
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
    // 呼ばれるスレッド: シーンを変更するスレッド (通常はメインスレッド)。抽出するスレッドと同じとは限らない。
    // 静的形状のキャッシュは thread_local で、ここから他スレッドの分は書き換えられない。そこで共有の世代番号 (s_invalidationEpoch) を進めるだけにして、
    // 各抽出スレッドが FindStaticGeometry で自分のキャッシュを読むときに世代を比べ、違えば revision を進める。これで、どのスレッドで抽出していても次の読み取りで作り直される。
    // release で進めるのは、この呼び出しの前に行ったシーンの変更を、世代の変化を見たスレッドへ先に見せるため。
    // scene は世代を区別しないので使わない (全 Scene のキャッシュが無効になる)。
    static_cast<void>(scene);
    s_invalidationEpoch.fetch_add(1, std::memory_order_release);
}

}
