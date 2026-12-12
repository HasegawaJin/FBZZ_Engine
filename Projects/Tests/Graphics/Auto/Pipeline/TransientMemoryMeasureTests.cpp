/// @file    TransientMemoryMeasureTests.cpp
/// @brief   Game View と Scene View の中間資源の「実際の確保量」を、グラフの計画 (ヒープの配置) と突き合わせて GPU なしで測り、出力する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
///
/// @note 設計メモ Design-TransientBarriers.md §2 の T0 (計測) で立てた見積もり (現状 323 / 554 MiB → 詰めると約 55.5 / 134.6 MiB) に、T2 (ビューごとのヒープ) と T3 (ビューをまたいで共有するヒープ) の実装が届いたかを測る。
/// @note 実際の RenderResources::PrepareView・BuildViewPipeline・RenderPipeline::Execute を偽の描画器 (ResourceTrackingRenderer) の上で動かし、
/// @note       確保の要求 (m_allocations) とヒープの作成 (m_heaps) を偽の描画器に記録させる。大きさは確保の要求から求めるので、寸法や形式の対応表をこのファイルに持たない。
/// @note 詰め方そのもの (どの資源をどこへ置くか) は製品の RenderGraphPlanner が決めた結果 (RenderPipeline::LastReport().heaps / lifetimes) を読む。ここに詰め方の写しは持たない。
/// @note 時間は測らない。数値は printf と RecordProperty に出し、検証するのは «実際の確保量が計画と一致すること» «計画が下限と別々の合計の間に収まること»
/// @note       «計画が変わらない限り毎フレームの確保が 0 であること» と、実装前の確保量より減ったこと。
/// @note テスト専用の公開関数やスイッチは製品コードへ足していない。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/TransientHeapPool.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

constexpr uint32_t SCREEN_WIDTH = 1920; ///< 代表的な設定の描画解像度 (幅)。
constexpr uint32_t SCREEN_HEIGHT = 1080; ///< 代表的な設定の描画解像度 (高さ)。
constexpr uint32_t SCENE_VIEW_WIDTH = 1280; ///< Scene View の描画解像度 (幅)。Game View より小さいのが普通。
constexpr uint32_t SCENE_VIEW_HEIGHT = 720; ///< Scene View の描画解像度 (高さ)。
constexpr double BYTES_PER_MIB = 1024.0 * 1024.0; ///< 1 MiB のバイト数。
constexpr uint32_t COMPUTE_TEXEL_BYTES = 8; ///< Compute 用テクスチャ (RGBA16F) の 1 テクセルのバイト数。DX12 の CreateComputeTexture と同じ。
constexpr uint32_t DEPTH_BYTES = 4; ///< 深度面 (D32) の 1 画素のバイト数。
constexpr uint32_t DEPTH_STENCIL_BYTES = 8; ///< 深度とステンシル (D32 + S8、パディング込み) の 1 画素のバイト数。

/// @brief 実装前 (T0 の計測、Measure-TransientBarriers.md) の 1920x1080 の Game View の確保量と、詰めたときの見積もり。品質の組ごとの比較の基準。
struct Baseline {
    double ownedMiB; ///< RenderViewResources が握っていた合計 [MiB]。
    double idleMiB; ///< そのうち今フレームの計画で使わない資源 [MiB]。
    double estimateMiB; ///< 寿命でオフセット詰めしたときの見積もり [MiB]。
};

/// @brief 品質の組ごとの実装前の数値。T0 の計測結果をそのまま写したもの (実装後の数値はここへ入れず、毎回測る)。
constexpr Baseline BASELINE_DEFAULT{322.99, 225.44, 55.50};
constexpr Baseline BASELINE_HIGH{553.70, 110.74, 134.62};

/// @brief 描画の品質の組。既定は RenderSettings の初期値、高品質は画面空間の効果をできるだけ有効にしたもの。
enum class Quality { DEFAULT, HIGH };

/// @brief 品質の組の表示名。
const char* QualityName(Quality quality)
{
    return quality == Quality::HIGH ? "high" : "default";
}

/// @brief 品質の組に合わせた描画設定を作る。
r::RenderSettings MakeSettings(Quality quality)
{
    // 既定は RenderSettings の初期値のまま。高品質は Deferred・TAA・SSR・モーションブラー・体積光・フロクセル霧・接触影・ブルーム・自動露出を有効にする。
    r::RenderSettings settings;
    if (quality == Quality::HIGH) {
        settings.plan.pipeline = r::RenderingPipeline::Deferred;
        settings.taa.enabled = true;
        settings.postProcess.fxaaEnabled = false;
        settings.gtao.enabled = true;
        settings.postProcess.ambientOcclusion.enabled = false;
        settings.ssr.enabled = true;
        settings.motionBlur.enabled = true;
        settings.volumetricLight.enabled = true;
        settings.froxelFog.enabled = true;
        settings.contactShadow.enabled = true;
        settings.postProcess.bloom.enabled = true;
        settings.autoExposure.enabled = true;
    }
    return settings;
}

/// @brief 偽の描画器が記録した確保 1 件のバイト数。実描画器の確保と同じ式 (色 + 深度) で求める。
uint64_t AllocationBytes(const tk::ResourceTrackingRenderer::Allocation& allocation)
{
    using Kind = tk::ResourceTrackingRenderer::Allocation::Kind;
    const uint64_t pixels = static_cast<uint64_t>(allocation.width) * allocation.height;
    if (allocation.kind == Kind::COMPUTE_TEXTURE_2D) {
        return pixels * COMPUTE_TEXEL_BYTES;
    }
    if (allocation.kind == Kind::COMPUTE_TEXTURE_3D) {
        return pixels * allocation.depth * COMPUTE_TEXEL_BYTES;
    }
    const auto& desc = allocation.desc;
    uint64_t perPixel = static_cast<uint64_t>(desc.colorCount) * r::BytesPerPixel(desc.format);
    if (desc.withDepth) {
        perPixel += desc.withStencil ? DEPTH_STENCIL_BYTES : DEPTH_BYTES;
    }
    return pixels * perPixel;
}

/// @brief 確保の形を 1 行の文字列にする。同じ形かの判定にも使う。
std::string DescribeAllocation(const tk::ResourceTrackingRenderer::Allocation& allocation)
{
    using Kind = tk::ResourceTrackingRenderer::Allocation::Kind;
    std::ostringstream text;
    text << allocation.width << 'x' << allocation.height;
    if (allocation.kind == Kind::COMPUTE_TEXTURE_3D) {
        text << 'x' << allocation.depth << " 3D RGBA16F";
    } else if (allocation.kind == Kind::COMPUTE_TEXTURE_2D) {
        text << " tex RGBA16F";
    } else {
        text << " RT c" << allocation.desc.colorCount << ' ' << r::RenderGraphPlanner::DescribeFormat(allocation.desc.format);
        if (allocation.desc.withDepth) {
            text << (allocation.desc.withStencil ? " +DS" : " +D");
        }
    }
    return text.str();
}

/// @brief ビューが所有する確保 1 行。グラフが所有する一時資源ではなく、RenderViewResources が握る資源 (GBuffer・履歴・作業用の描画先など)。
struct InventoryRow {
    std::string label; ///< RenderViewResources 側のメンバー名。
    std::string shape; ///< 確保の形。未確保なら「未確保」。
    uint64_t bytes = 0; ///< 確保したバイト数。未確保は 0。
    bool crossFrame = false; ///< フレームをまたいで中身を持ち越すか (履歴・キャッシュ・持ち越しの状態)。
};

/// @brief ビューが握る資源を 1 つずつ登録して、偽の描画器の確保の記録と突き合わせた一覧を作る。
class ViewInventory {
public:
    /// @param[in] device 確保の記録を持つ偽の描画器。
    /// @param[in] resources 資源の実体を引く管理者。
    ViewInventory(const tk::ResourceTrackingRenderer& device, r::ResourceManager& resources)
        : m_device(device), m_resources(resources) {}

    /// @brief 描画先 1 つを登録する。
    void AddTarget(std::string_view label, r::ResourceHandle<r::RenderTargetTag> handle, bool crossFrame = false)
    {
        AddRow(label, handle.IsValid() ? m_resources.Get(handle) : nullptr, crossFrame);
    }

    /// @brief Compute 用テクスチャ 1 つを登録する。
    void AddTexture(std::string_view label, r::ResourceHandle<r::TextureTag> handle, bool crossFrame = false)
    {
        AddRow(label, handle.IsValid() ? m_resources.Get(handle) : nullptr, crossFrame);
    }

    /// @brief 取り出した一覧。
    [[nodiscard]] const std::vector<InventoryRow>& Rows() const { return m_rows; }

private:
    /// @brief 実体のアドレスから、最後に作られた確保の記録を探す。
    const tk::ResourceTrackingRenderer::Allocation* FindAllocation(const void* native) const
    {
        for (auto it = m_device.m_allocations.rbegin(); it != m_device.m_allocations.rend(); ++it) {
            if (it->native == native) {
                return &*it;
            }
        }
        return nullptr;
    }

    /// @brief 一覧へ 1 行足す。native は ResourceManager::Get が返した実体のアドレス。
    void AddRow(std::string_view label, const void* native, bool crossFrame)
    {
        InventoryRow row;
        row.label = label;
        row.crossFrame = crossFrame;
        const auto* allocation = native ? FindAllocation(native) : nullptr;
        if (allocation) {
            row.bytes = AllocationBytes(*allocation);
            row.shape = DescribeAllocation(*allocation);
        } else {
            row.shape = "未確保";
        }
        m_rows.push_back(std::move(row));
    }

    const tk::ResourceTrackingRenderer& m_device; ///< 確保の記録を持つ偽の描画器。
    r::ResourceManager& m_resources; ///< 資源の実体を引く管理者。
    std::vector<InventoryRow> m_rows; ///< 登録した資源の一覧。
};

/// @brief RenderViewResources が今も所有する描画先・Compute テクスチャを一覧へ登録する。
/// @note HDR・LDR・マスク・ブルーム・AO などの中間資源はグラフが所有するので、ここには無い (計画のヒープ側で数える)。
void CollectViewResources(const r::RenderViewResources& view, ViewInventory& inventory)
{
    // ビューが固定で確保する描画先 (PrepareView が解像度ごとに作る)。GBuffer はグラフの外から読まれるので、ビューが持ち続ける。
    inventory.AddTarget("upscaleSrc", view.upscaleSrc);
    inventory.AddTarget("gbuffer", view.gbuffer);
    // パスが Ensure で確保する作業用の描画先。
    inventory.AddTarget("occluderDepth", view.occluderDepth.Handle());
    inventory.AddTarget("cloudRT", view.cloudRT.Handle());
    inventory.AddTarget("cloudDepthRT", view.cloudDepthRT.Handle());
    inventory.AddTarget("waterSceneColorRT", view.waterSceneColorRT.Handle());
    inventory.AddTarget("waterSceneDepthRT", view.waterSceneDepthRT.Handle());
    inventory.AddTarget("waterMediumAtlasRT", view.waterMediumAtlasRT.Handle());
    inventory.AddTarget("waterInterfaceRT", view.waterInterfaceRT.Handle());
    inventory.AddTarget("particleSceneColorRT", view.particleSceneColorRT.Handle());
    inventory.AddTarget("particleOverdrawRT", view.particleOverdrawRT.Handle());
    inventory.AddTarget("particleReactiveRT", view.particleReactiveRT.Handle());
    inventory.AddTarget("causticsDepthRT", view.causticsDepthRT.Handle());
    // フレームをまたぐもの: TAA の履歴・フロクセル霧の散乱ボリューム (前フレームを読む)・固定影のキャッシュ。
    inventory.AddTarget("taa.colorA", view.taa.ColorA(), true);
    inventory.AddTarget("taa.colorB", view.taa.ColorB(), true);
    for (size_t phase = 0; phase < r::TaaCycleCB::PHASE_COUNT; ++phase) {
        inventory.AddTarget("taa.phase[" + std::to_string(phase) + "]", view.taa.PhaseHistory(phase), true);
    }
    inventory.AddTexture("froxelScatter", view.froxelScatter, true);
    inventory.AddTexture("froxelScatterHistory", view.froxelScatterHistory, true);
    inventory.AddTexture("froxelIntegrated", view.froxelIntegrated);
    inventory.AddTarget("staticShadowAtlas", view.staticShadowAtlas.Handle(), true);
    inventory.AddTarget("staticPunctualShadowAtlas", view.staticPunctualShadowAtlas.Handle(), true);
}

/// @brief バリアの種類ごとの数。DX12 の描画器 (DX12StateTracker) が数えるものと同じ分け方。
struct BarrierTally {
    size_t transitions = 0; ///< 遷移バリアの本数 (状態・レイアウトを切り替えた面の数)。
    size_t aliasing = 0; ///< aliasing barrier の本数 (ヒープの同じ領域を使う資源への切り替え)。
    size_t uav = 0; ///< UAV バリアの本数 (同じ UAV への書き込みの順序づけ)。
    size_t discards = 0; ///< DiscardResource の回数 (使い回した描画先・深度の初期化)。
    size_t calls = 0; ///< ResourceBarrier の呼び出し回数 (バリアを 1 本以上まとめて出した回数)。
};

/// @brief 偽の描画器の束縛の記録を、実描画器の状態追跡 (DX12StateTracker) と同じ規則でたどったときの数。
struct TransitionStats {
    BarrierTally graph; ///< 描画グラフの計画から出したバリア (SubmitGraphBarriers)。
    BarrierTally outside; ///< 束縛のたびに状態追跡が出したバリア (グラフの外の判断)。
    size_t undeclaredUses = 0; ///< グラフが状態を決めた資源を、計画と違う使い方で束縛した回数 (申告漏れ)。
    size_t targetBinds = 0; ///< 描画先の設定の回数。
    size_t draws = 0; ///< 描画の回数。
    size_t dispatches = 0; ///< Dispatch の回数。
};

/// @brief 資源の状態の種類。DX12StateTracker が覚える D3D12_RESOURCE_STATES のうち、束縛と計画が使うもの。
enum class ResourceState { COMMON, RENDER_TARGET, DEPTH_WRITE, PIXEL_SHADER_READ, NON_PIXEL_SHADER_READ, ALL_SHADER_READ, UNORDERED_ACCESS };

/// @brief 書く束縛が要求する状態。Dispatch の UAV は UNORDERED_ACCESS、描画先の深度面は DEPTH_WRITE、色の面は RENDER_TARGET。
ResourceState WrittenState(bool compute, bool depth)
{
    if (compute) {
        return ResourceState::UNORDERED_ACCESS;
    }
    return depth ? ResourceState::DEPTH_WRITE : ResourceState::RENDER_TARGET;
}

/// @brief 計画の使い方に当たる状態 (DX12 の LegacyStateOf と同じ対応)。シェーダーの読み取りはピクセルとそれ以外の両方。
ResourceState StateOfUse(r::GraphResourceUse use, bool depth)
{
    switch (use) {
    case r::GraphResourceUse::RENDER_TARGET:
        return depth ? ResourceState::DEPTH_WRITE : ResourceState::RENDER_TARGET;
    case r::GraphResourceUse::SHADER_READ:
        return ResourceState::ALL_SHADER_READ;
    case r::GraphResourceUse::UNORDERED_ACCESS:
        return ResourceState::UNORDERED_ACCESS;
    default:
        return ResourceState::COMMON;
    }
}

/// @brief 束縛が求める状態に当たる計画の使い方 (DX12 の UseOfLegacyState と同じ対応)。
r::GraphResourceUse UseOfState(ResourceState state)
{
    switch (state) {
    case ResourceState::RENDER_TARGET:
    case ResourceState::DEPTH_WRITE:
        return r::GraphResourceUse::RENDER_TARGET;
    case ResourceState::UNORDERED_ACCESS:
        return r::GraphResourceUse::UNORDERED_ACCESS;
    default:
        return r::GraphResourceUse::SHADER_READ;
    }
}

/// @brief Enhanced Barriers で領域を引き継ぐ前に出す全体の同期の本数 (DX12 の ALIASING_SYNC_BARRIERS と同じ)。
constexpr size_t ALIASING_SYNC_BARRIERS = 3;

/// @return current のままで required の使い方ができるか (DX12 の SatisfiesState と同じ。両方の読み取りはピクセルの読み取りもそれ以外も満たす)。
bool Satisfies(ResourceState current, ResourceState required)
{
    if (current == required) {
        return true;
    }
    return current == ResourceState::ALL_SHADER_READ
        && (required == ResourceState::PIXEL_SHADER_READ || required == ResourceState::NON_PIXEL_SHADER_READ);
}

/// @brief 束縛とグラフのバリアの記録を DX12StateTracker の規則でたどる模型。面ごとの状態、グラフの保持、溜めたバリアを持つ。
/// @note enhanced が true なら Enhanced Barriers の数え方 (領域の引き継ぎはパスごとに全体の同期 1 本、Discard は遷移のフラグ)、false なら従来のバリアの数え方。
class BarrierModel {
public:
    using Event = tk::ResourceTrackingRenderer::BindingEvent;
    using Key = tk::ResourceTrackingRenderer::BindingKey;
    using Record = tk::ResourceTrackingRenderer::GraphBarrierRecord;

    /// @param[in] enhanced Enhanced Barriers の数え方にするか。
    explicit BarrierModel(bool enhanced) : m_enhanced(enhanced) {}

    /// @brief 記録をたどり、from 件目以降の呼び出しが出すバリアを数える。それ以前の呼び出しは状態を覚えるためだけにたどる。
    /// @note 初めて触る資源は、要求どおりの状態で作られたとみなして数えない (実描画器の初期状態は資源の種類ごとに違うため、少なめの見積もり)。
    /// @note 前提と限界: 偽の描画器が記録するのは描画のテクスチャ・Compute の SRV と UAV・構造化バッファ・描画先だけ。定数バッファと頂点・インデックス・間接引数のバッファは含まない。
    /// @note UAV バリアは Dispatch ごとに 1 回 (書いた資源の数だけ) と数える。Compute のバッチ (BeginComputeBatch) でまとめる分は区別しない。
    TransitionStats Run(const std::vector<Event>& events, size_t from)
    {
        for (size_t index = 0; index < events.size(); ++index) {
            m_counted = index >= from;
            const Event& event = events[index];
            if (event.kind == Event::Kind::GRAPH_BARRIERS) {
                SubmitGraph(event.barriers);
                continue;
            }
            Bind(event);
        }
        return m_stats;
    }

private:
    /// @brief 面 1 つの今の状態と、グラフが保持しているか。
    struct Plane {
        ResourceState state = ResourceState::COMMON; ///< 今の状態。
        bool held = false; ///< グラフが状態を決めているか (束縛で自動の遷移を出さない)。
        bool enhanced = false; ///< Enhanced Barriers のレイアウトで持っているか。
        bool undefined = false; ///< 領域を引き継いだ直後で、中身もレイアウトも未定義か。
        bool passWrites = false; ///< 計画が書く使い方で保持したか (そのパスの中の読み書きの切り替えを認める)。
    };

    /// @brief 溜めたバリア。Flush で tally へ数える。
    struct Pending {
        size_t legacy = 0; ///< 従来のバリアの本数。
        size_t enhanced = 0; ///< Enhanced Barriers の本数 (全体の同期を含む)。
        size_t discards = 0; ///< 従来のバリアのときの DiscardResource の回数。
    };

    /// @brief 束縛 1 回 (描画先の設定・描画・Dispatch) が求める状態へ切り替える (DX12StateTracker::QueueTransition)。
    void Bind(const Event& event)
    {
        const bool compute = event.kind == Event::Kind::DISPATCH;
        for (const auto& key : event.sampled) {
            QueueBind(key, compute ? ResourceState::NON_PIXEL_SHADER_READ : ResourceState::PIXEL_SHADER_READ);
        }
        for (const auto& key : event.written) {
            QueueBind(key, WrittenState(compute, key.sub == tk::ResourceTrackingRenderer::DEPTH_SUB));
        }
        Flush(m_stats.outside);
        // Dispatch のあとは、書いた資源へ UAV バリアを 1 回でまとめて出す (DX12StateTracker::RecordUavBarriers)。
        if (compute && !event.written.empty()) {
            for (const auto& key : event.written) {
                const Plane& plane = m_planes[std::make_pair(key.base, key.sub)];
                (plane.held && plane.enhanced ? m_pending.enhanced : m_pending.legacy) += 1;
                m_uavInPending += 1;
            }
            Flush(m_stats.outside);
        }
        m_stats.targetBinds += (m_counted && event.kind == Event::Kind::SET_TARGET) ? 1 : 0;
        m_stats.draws += (m_counted && event.kind == Event::Kind::DRAW) ? 1 : 0;
        m_stats.dispatches += (m_counted && compute) ? 1 : 0;
    }

    /// @brief 束縛 1 つの遷移。グラフが保持していて計画の状態で使えるなら何もしない。使えなければ申告漏れとして保持を外してから遷移する。
    void QueueBind(const Key& key, ResourceState required)
    {
        const auto id = std::make_pair(key.base, key.sub);
        const auto found = m_planes.find(id);
        if (found == m_planes.end()) {
            m_planes[id] = Plane{required, false, false, false, false};
            return;
        }
        Plane& plane = found->second;
        if (plane.held) {
            if (Satisfies(plane.state, required)) {
                return;
            }
            // パスが書く資源のパスの中の切り替え (DX12StateTracker::SwitchWithinPass)。保持は続ける。
            if (plane.passWrites) {
                const bool depth = key.sub == tk::ResourceTrackingRenderer::DEPTH_SUB;
                (plane.enhanced ? m_pending.enhanced : m_pending.legacy) += 1;
                m_transitionsInPending += 1;
                plane.state = plane.enhanced ? StateOfUse(UseOfState(required), depth) : required;
                return;
            }
            m_stats.undeclaredUses += m_counted ? 1 : 0;
            Release(plane);
        }
        if (Satisfies(plane.state, required)) {
            return;
        }
        plane.state = required;
        ++m_pending.legacy;
        m_transitionsInPending += 1;
    }

    /// @brief 保持を外す。Enhanced のレイアウトで持っていれば COMMON へ戻す Enhanced Barrier を 1 本溜める。
    void Release(Plane& plane)
    {
        if (plane.enhanced) {
            ++m_pending.enhanced;
            m_transitionsInPending += 1;
            plane.state = ResourceState::COMMON;
        }
        plane.held = false;
        plane.enhanced = false;
    }

    /// @brief グラフのバリアの 1 回の受け渡し (DX12Renderer::SubmitGraphBarriers)。
    void SubmitGraph(const std::vector<Record>& records)
    {
        for (size_t index = 0; index < records.size(); ++index) {
            const Record& record = records[index];
            const bool discard = index + 1 < records.size() && records[index + 1].kind == r::GraphBarrierKind::DISCARD
                && records[index + 1].planes == record.planes;
            switch (record.kind) {
            case r::GraphBarrierKind::AS_SYNC:
                (m_enhanced ? m_pending.enhanced : m_pending.legacy) += 1;
                m_uavInPending += 1;
                break;
            case r::GraphBarrierKind::ALIASING:
                Alias(record);
                break;
            case r::GraphBarrierKind::TRANSITION:
                for (const auto& key : record.planes) {
                    Transition(key, record.after, discard);
                }
                break;
            case r::GraphBarrierKind::DISCARD:
                break;
            }
        }
        Flush(m_stats.graph);
    }

    /// @brief 領域の引き継ぎ。従来のバリアは面ごとに aliasing barrier 1 本、Enhanced Barriers は受け渡しごとに全体の同期 1 本。
    void Alias(const Record& record)
    {
        for (const auto& key : record.planes) {
            m_planes[std::make_pair(key.base, key.sub)] = Plane{ResourceState::COMMON, true, m_enhanced, true, false};
            if (!m_enhanced) {
                ++m_pending.legacy;
                m_aliasingInPending += 1;
            }
        }
        // Enhanced Barriers は書き込みの種類 (描画先・深度・UAV) ごとに 1 本、計 3 本の全体の同期 (DX12 の MakeAliasingSync)。
        if (m_enhanced && !m_aliasingSync) {
            m_aliasingSync = true;
            ++m_pending.enhanced;
            m_aliasingInPending += ALIASING_SYNC_BARRIERS;
        }
    }

    /// @brief 計画の使い方への切り替え (DX12StateTracker::QueueGraphTransition)。EXTERNAL はグラフの外へ返す。
    void Transition(const Key& key, r::GraphResourceUse after, bool discard)
    {
        const auto id = std::make_pair(key.base, key.sub);
        const bool depth = key.sub == tk::ResourceTrackingRenderer::DEPTH_SUB;
        const auto found = m_planes.find(id);
        if (after == r::GraphResourceUse::EXTERNAL) {
            if (found != m_planes.end() && found->second.held) {
                Release(found->second);
            }
            return;
        }
        const ResourceState required = StateOfUse(after, depth);
        // 初めて触る資源 (グラフの外から取り込んだもの) は、要求どおりの状態にあるとみなして数えない。
        const bool passWrites = after == r::GraphResourceUse::RENDER_TARGET || after == r::GraphResourceUse::UNORDERED_ACCESS;
        if (found == m_planes.end()) {
            m_planes[id] = Plane{required, true, false, false, passWrites};
            return;
        }
        Plane& plane = found->second;
        // Enhanced Barriers は領域を引き継いだ直後か Enhanced のレイアウトにある面だけ。従来の状態にある面は従来のバリアで切り替える。
        const bool enhanced = m_enhanced && (plane.enhanced || plane.undefined);
        const bool needed = enhanced ? (plane.undefined || plane.state != required) : !Satisfies(plane.state, required);
        if (needed) {
            (enhanced ? m_pending.enhanced : m_pending.legacy) += 1;
            m_transitionsInPending += 1;
            m_pending.discards += (discard && !enhanced) ? 1 : 0;
            m_discardsInPending += discard ? 1 : 0;
        }
        plane = Plane{required, true, enhanced, false, passWrites};
    }

    /// @brief 溜めたバリアを出し、tally へ数える。従来のバリアと Enhanced Barriers はそれぞれ 1 回の呼び出し。
    void Flush(BarrierTally& tally)
    {
        if (m_counted) {
            tally.transitions += m_transitionsInPending;
            tally.aliasing += m_aliasingInPending;
            tally.uav += m_uavInPending;
            tally.discards += m_discardsInPending;
            tally.calls += (m_pending.legacy > 0 ? 1 : 0) + (m_pending.enhanced > 0 ? 1 : 0);
        }
        m_pending = Pending{};
        m_transitionsInPending = 0;
        m_aliasingInPending = 0;
        m_uavInPending = 0;
        m_discardsInPending = 0;
        m_aliasingSync = false;
    }

    std::map<std::pair<const void*, uint32_t>, Plane> m_planes; ///< 面ごとの状態。
    TransitionStats m_stats; ///< 数えた結果。
    Pending m_pending; ///< まだ出していないバリア。
    size_t m_transitionsInPending = 0; ///< 溜めた遷移の本数。
    size_t m_aliasingInPending = 0; ///< 溜めた領域の引き継ぎの本数。
    size_t m_uavInPending = 0; ///< 溜めた UAV バリア (加速構造の同期を含む) の本数。
    size_t m_discardsInPending = 0; ///< 溜めた中身の破棄の回数。
    bool m_aliasingSync = false; ///< この受け渡しで Enhanced の全体の同期をもう溜めたか。
    bool m_enhanced = false; ///< Enhanced Barriers の数え方にするか。
    bool m_counted = false; ///< いまたどっている呼び出しを数えるか (2 フレーム目か)。
};

/// @brief 計画の切り替えのうち、前の使い方を始めたパスと切り替えるパスの間に 1 つ以上パスがあるもの (split barrier にできる候補の上限)。
/// @note 前の使い方が間のパスでも続いている場合を含むので上限。split barrier を使う価値があるかの判断材料。
size_t CountSplitCandidates(const r::RenderGraphExecutionReport& report)
{
    std::vector<int> since(report.lifetimes.size(), -1);
    size_t candidates = 0;
    for (size_t position = 0; position < report.executionOrder.size(); ++position) {
        const size_t passIndex = report.executionOrder[position];
        if (passIndex >= report.passBarriers.size()) {
            continue;
        }
        for (const auto& barrier : report.passBarriers[passIndex]) {
            if (barrier.kind != r::GraphBarrierKind::TRANSITION || barrier.resource >= since.size()) {
                continue;
            }
            const bool fromPlannedUse = barrier.before != r::GraphResourceUse::UNDEFINED && barrier.before != r::GraphResourceUse::EXTERNAL;
            candidates += (fromPlannedUse && since[barrier.resource] >= 0 && static_cast<int>(position) - since[barrier.resource] >= 2) ? 1 : 0;
            since[barrier.resource] = static_cast<int>(position);
        }
    }
    return candidates;
}

/// @brief 1 つのビューを 3 フレーム実行して測った結果。
struct ViewMeasure {
    bool ok = false; ///< 3 フレームとも計画と実行に成功したか。
    uint32_t width = 0; ///< ビューの内部描画解像度 (幅)。
    uint32_t height = 0; ///< ビューの内部描画解像度 (高さ)。
    std::string description; ///< 2 フレーム目の構成テキスト (RenderPipeline::LastPlanDescription)。ヒープの配置とピークを含む。
    std::vector<r::RenderGraphResourceLifetime> lifetimes; ///< グラフが知っている資源の寿命と配置 (AnalyzeLifetimes の結果)。
    std::vector<r::RenderGraphHeapLayout> heaps; ///< 計画のヒープ (種類ごとの大きさ・同時に生きる量の下限)。
    std::vector<InventoryRow> inventory; ///< RenderViewResources が握っている資源の一覧。
    uint64_t committedBytes = 0; ///< このビューの測定中に、ヒープへ置かず通常に確保した資源のバイト数。
    uint64_t plannedHeapBytes = 0; ///< 計画のヒープの大きさの合計 [byte] (共有 + 専用)。ビューごとに別のヒープを持った場合 (T2) の確保量に当たる。
    uint64_t plannedSharedBytes = 0; ///< 計画のうち、ビューをまたいで共有するヒープの大きさの合計 [byte]。
    uint64_t plannedPrivateBytes = 0; ///< 計画のうち、このビュー専用のヒープの大きさの合計 [byte]。
    size_t privateHeapCount = 0; ///< 計画のこのビュー専用のヒープの数。
    size_t sharedItemCount = 0; ///< 共有ヒープへ置く資源の数。最初の使用の前に、毎フレーム aliasing barrier が 1 本ずつ要る。
    uint32_t key = 0; ///< ビューの番号。
    r::ResourceHandle<r::RenderTargetTag> output; ///< ビューの出力先。
    uint64_t liveLowerBytes = 0; ///< 計画のヒープごとの「同時に生きる量の下限」の合計 [byte]。どう詰めてもこれより小さくはならない。
    uint64_t separateBytes = 0; ///< ヒープへ置いた資源を別々に確保したときの合計 [byte]。
    size_t placedCount = 0; ///< 計画がヒープへ置いた資源の数。
    size_t placedAllocations = 0; ///< 偽の描画器が受け取った、ヒープへ置いた資源の確保の数。
    size_t sharedCount = 0; ///< 領域を別の資源と共有する資源の数 (最初の使用の前に aliasing barrier が 1 本要る)。
    size_t extraAllocationsOnThirdFrame = 0; ///< 3 フレーム目 (計画が変わらない) で増えた確保とヒープの数。0 であること。
    TransitionStats transitions; ///< 2 フレーム目のバリアの見積もり (従来のバリア)。
    TransitionStats enhancedTransitions; ///< 2 フレーム目のバリアの見積もり (Enhanced Barriers)。
    size_t splitCandidates = 0; ///< split barrier にできる候補の上限 (CountSplitCandidates)。
    size_t plannedBarriers = 0; ///< 計画のバリアの本数 (passBarriers と exitBarriers の合計)。
};

/// @brief バイト数を MiB で表す。
double Mib(uint64_t bytes)
{
    return static_cast<double>(bytes) / BYTES_PER_MIB;
}

/// @brief 偽の描画器の記録のうち、begin 以降の確保から、ビューが通常に確保した量と置いた資源の数を求めて measure へ入れる。
void SummarizeAllocations(const tk::ResourceTrackingRenderer& device, size_t allocationBegin, ViewMeasure& measure)
{
    for (size_t index = allocationBegin; index < device.m_allocations.size(); ++index) {
        const auto& allocation = device.m_allocations[index];
        measure.committedBytes += allocation.placed ? 0 : AllocationBytes(allocation);
        measure.placedAllocations += allocation.placed ? 1 : 0;
    }
}

/// @brief 計画 (LastReport) から、ヒープの大きさ・下限・別々の合計・共有する資源の数を求めて measure へ入れる。
void SummarizePlan(const r::RenderGraphExecutionReport& report, ViewMeasure& measure)
{
    measure.lifetimes = report.lifetimes;
    measure.heaps = report.heaps;
    measure.splitCandidates = CountSplitCandidates(report);
    measure.plannedBarriers = report.exitBarriers.size();
    for (const auto& barriers : report.passBarriers) {
        measure.plannedBarriers += barriers.size();
    }
    for (const auto& heap : report.heaps) {
        measure.plannedHeapBytes += heap.sizeBytes;
        measure.plannedSharedBytes += heap.shared ? heap.sizeBytes : 0;
        measure.plannedPrivateBytes += heap.shared ? 0 : heap.sizeBytes;
        measure.privateHeapCount += heap.shared ? 0 : 1;
        measure.liveLowerBytes += heap.liveLowerBoundBytes;
    }
    for (const auto& lifetime : report.lifetimes) {
        if (lifetime.heapIndex < 0) {
            continue;
        }
        ++measure.placedCount;
        measure.separateBytes += lifetime.placedBytes;
        measure.sharedCount += lifetime.sharesMemory ? 1 : 0;
        measure.sharedItemCount += report.heaps[lifetime.heapIndex].shared ? 1 : 0;
    }
}

/// @brief ビューが握る資源の一覧を表として出す。
void PrintInventory(const char* quality, const ViewMeasure& measure)
{
    std::printf("[Transient:%s] ## ビューが所有する資源 (グラフが所有する一時資源は含まない) %ux%u\n", quality, measure.width, measure.height);
    std::printf("[Transient:%s] 名前 | 形 | MiB | 持ち越し\n", quality);
    for (const auto& row : measure.inventory) {
        if (row.bytes == 0) {
            continue;
        }
        std::printf("[Transient:%s] %s | %s | %.2f | %s\n", quality, row.label.c_str(), row.shape.c_str(), Mib(row.bytes),
            row.crossFrame ? "はい" : "いいえ");
    }
}

/// @brief グラフが所有する一時資源 (寿命解析の結果) を表として出す。ヒープのどこへ置かれたかも出す。
void PrintGraphResources(const char* quality, const ViewMeasure& measure)
{
    std::printf("[Transient:%s] ## グラフが所有する一時資源 (AnalyzeLifetimes の結果)\n", quality);
    for (const auto& lifetime : measure.lifetimes) {
        if (lifetime.heapIndex < 0) {
            continue;
        }
        const auto& desc = lifetime.desc;
        std::printf("[Transient:%s] %s | first=%d last=%d | heap=%d offset=%llu | %ux%u c%u %s%s | %.2f MiB%s%s\n", quality,
            lifetime.name.c_str(), lifetime.firstPass, lifetime.lastPass, lifetime.heapIndex,
            static_cast<unsigned long long>(lifetime.heapOffset), desc.width, desc.height, desc.colorCount,
            r::RenderGraphPlanner::DescribeFormat(desc.format), desc.withDepth ? " +D" : "", Mib(lifetime.placedBytes),
            lifetime.sharesMemory ? " shared" : "", desc.allowAliasing ? "" : " noalias");
    }
}

/// @brief 2 つのビューの実際の確保量を、実装前・ビューごとに別のヒープを持った場合 (T2)・見積もりと並べて出し、RecordProperty へ残す。
/// @param[in] pool ビューをまたいで共有するヒープの実際の大きさ [byte]。
/// @param[in] aliveHeapBytes 生きているヒープの大きさの合計 [byte] (共有 + 全ビューの専用)。
/// @param[in] aliveHeapCount 生きているヒープの数。
void ReportMemory(const char* quality, const Baseline& baseline, const ViewMeasure& sceneView, const ViewMeasure& gameView,
    uint64_t pool, uint64_t aliveHeapBytes, size_t aliveHeapCount, std::function<void(const std::string&, double)> record)
{
    const auto [owned, crossFrame] = [&] {
        uint64_t total = 0;
        uint64_t persistent = 0;
        for (const auto& row : gameView.inventory) {
            total += row.bytes;
            persistent += row.crossFrame ? row.bytes : 0;
        }
        return std::make_pair(total, persistent);
    }();
    const uint64_t viewOwned = gameView.committedBytes + sceneView.committedBytes;
    const uint64_t actual = viewOwned + aliveHeapBytes;
    const uint64_t separateHeaps = gameView.plannedHeapBytes + sceneView.plannedHeapBytes;
    std::printf("[Transient:%s] ## 実際の確保量 (Game View %ux%u + Scene View %ux%u、64KiB 単位)\n", quality, gameView.width, gameView.height,
        sceneView.width, sceneView.height);
    std::printf("[Transient:%s] Game View 単独: 実装前の確保量 = %.2f MiB (うち今フレーム使わない %.2f MiB) / ヒープの計画 = %.2f MiB (共有 %.2f + 専用 %.2f)\n",
        quality, baseline.ownedMiB, baseline.idleMiB, Mib(gameView.plannedHeapBytes), Mib(gameView.plannedSharedBytes), Mib(gameView.plannedPrivateBytes));
    std::printf("[Transient:%s] Scene View 単独: ヒープの計画 = %.2f MiB (共有 %.2f + 専用 %.2f)\n", quality,
        Mib(sceneView.plannedHeapBytes), Mib(sceneView.plannedSharedBytes), Mib(sceneView.plannedPrivateBytes));
    std::printf("[Transient:%s] 2 ビュー: ビューごとに別のヒープ (T2) = %.2f MiB / 共有ヒープ (T3) = %.2f MiB (共有 %.2f MiB + 専用 %.2f MiB、ヒープ %zu 個) / 試算 = %.2f MiB\n",
        quality, Mib(separateHeaps), Mib(aliveHeapBytes), Mib(pool), Mib(aliveHeapBytes - pool), aliveHeapCount, baseline.estimateMiB);
    std::printf("[Transient:%s] 2 ビュー: ビューが所有する資源 = %.2f MiB (Game View のうちフレームをまたぐもの %.2f MiB、一覧の合計 %.2f MiB) / 合計の確保量 = %.2f MiB (実装前は Game View 1 つだけで %.2f MiB)\n",
        quality, Mib(viewOwned), Mib(crossFrame), Mib(owned), Mib(actual), baseline.ownedMiB);
    std::printf("[Transient:%s] Game View: 同時に生きる量の下限 = %.2f MiB / 別々に確保したときの合計 = %.2f MiB / ヒープへ置いた資源 %zu 件 (確保 %zu 件) / aliasing barrier %zu 本 (共有ヒープの資源 %zu 件) / 3 フレーム目の追加確保 %zu 件\n",
        quality, Mib(gameView.liveLowerBytes), Mib(gameView.separateBytes), gameView.placedCount, gameView.placedAllocations,
        gameView.sharedCount, gameView.sharedItemCount, gameView.extraAllocationsOnThirdFrame);
    record("BaselineOwnedMiB", baseline.ownedMiB);
    record("ActualMiB", Mib(actual));
    record("ViewOwnedMiB", Mib(viewOwned));
    record("SharedHeapMiB", Mib(pool));
    record("AllHeapsMiB", Mib(aliveHeapBytes));
    record("SeparateHeapsT2MiB", Mib(separateHeaps));
    record("PlannedGameHeapMiB", Mib(gameView.plannedHeapBytes));
    record("PlannedSceneHeapMiB", Mib(sceneView.plannedHeapBytes));
    record("LiveLowerBoundMiB", Mib(gameView.liveLowerBytes));
    record("SeparateMiB", Mib(gameView.separateBytes));
    record("EstimateMiB", baseline.estimateMiB);
    record("AliasingBarriersGameView", static_cast<double>(gameView.sharedCount));
    EXPECT_EQ(pool, (std::max)(gameView.plannedSharedBytes, sceneView.plannedSharedBytes)) << "共有ヒープの大きさは、各ビューの必要量の最大";
    EXPECT_EQ(aliveHeapBytes, pool + gameView.plannedPrivateBytes + sceneView.plannedPrivateBytes) << "生きているヒープは、共有の 1 組と各ビューの専用だけ";
    EXPECT_EQ(aliveHeapCount, (pool != 0 ? 1u : 0u) + gameView.privateHeapCount + sceneView.privateHeapCount) << "共有ヒープは 1 組 (種類ごとに 1 つ)";
    EXPECT_LT(aliveHeapBytes, separateHeaps) << "ビューをまたいで共有すると、別々のヒープより小さい";
    for (const ViewMeasure* view : {&gameView, &sceneView}) {
        EXPECT_LE(view->liveLowerBytes, view->plannedHeapBytes) << "詰め方に依らない下限より小さくはならない";
        EXPECT_LE(view->plannedHeapBytes, view->separateBytes) << "詰めた結果が別々の合計を超えない";
        EXPECT_EQ(view->placedCount, view->placedAllocations) << "計画がヒープへ置いた資源は、すべて置いて確保している";
        EXPECT_EQ(view->extraAllocationsOnThirdFrame, 0u) << "計画が変わらないフレームでは、確保もヒープの作成もしない";
    }
    EXPECT_LT(Mib(actual), 2.0 * baseline.ownedMiB) << "実装前の 2 ビューより確保量が減った";
}

/// @brief バリアの数を種類ごとに出し、RecordProperty へ残す。従来のバリアと Enhanced Barriers の 2 通りの数え方を並べる。
void ReportTransitions(const char* quality, const char* viewName, const ViewMeasure& measure,
    std::function<void(const std::string&, double)> record)
{
    const auto print = [&](const char* mode, const char* origin, const BarrierTally& tally) {
        std::printf("[Transient:%s] ## %s の 1 フレーム (2 フレーム目、シーンは空) %s %s: 遷移 %zu / aliasing %zu / UAV %zu / Discard %zu / 呼び出し %zu\n",
            quality, viewName, mode, origin, tally.transitions, tally.aliasing, tally.uav, tally.discards, tally.calls);
        const std::string prefix = std::string("Barriers.") + viewName + "." + mode + "." + origin + ".";
        record(prefix + "Transitions", static_cast<double>(tally.transitions));
        record(prefix + "Aliasing", static_cast<double>(tally.aliasing));
        record(prefix + "Uav", static_cast<double>(tally.uav));
        record(prefix + "Discards", static_cast<double>(tally.discards));
        record(prefix + "Calls", static_cast<double>(tally.calls));
    };
    print("legacy", "graph", measure.transitions.graph);
    print("legacy", "outside", measure.transitions.outside);
    print("enhanced", "graph", measure.enhancedTransitions.graph);
    print("enhanced", "outside", measure.enhancedTransitions.outside);
    const auto& stats = measure.transitions;
    std::printf("[Transient:%s] ## %s の 1 フレーム: 計画のバリア %zu 本 / split barrier の候補 (上限) %zu 本 / 申告漏れ %zu 回 / 描画先の設定 %zu 回 / 描画 %zu 回 / Dispatch %zu 回\n",
        quality, viewName, measure.plannedBarriers, measure.splitCandidates, stats.undeclaredUses, stats.targetBinds, stats.draws,
        stats.dispatches);
    record(std::string("Barriers.") + viewName + ".SplitCandidates", static_cast<double>(measure.splitCandidates));
    record(std::string("Barriers.") + viewName + ".UndeclaredUses", static_cast<double>(stats.undeclaredUses));
}

/// @brief 偽の描画器・資源管理・カメラを 1 組そろえ、ビューを 3 フレーム実行して測る土台。
class TransientMemoryMeasureTest : public ::testing::Test {
protected:
    TransientMemoryMeasureTest() : resources(device)
    {
        device.m_measureAllocations = true;
        device.m_recordBindings = true;
        device.m_supportRenderTargetTextures = true;
    }

    /// @brief ビュー key を width x height で 3 フレーム実行し、確保・計画・遷移を測る。
    ViewMeasure MeasureView(uint32_t key, uint32_t width, uint32_t height, const r::RenderSettings& settings)
    {
        ViewMeasure measure;
        measure.key = key;
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
        rendering.PrepareFrame(settings);
        const auto output = resources.RenderTargets().Create(width, height, r::RenderTargetDesc{1, r::Format::RGBA8, false});
        measure.output = output;
        auto& view = rendering.View(key);
        const size_t allocationBegin = device.m_allocations.size();
        const size_t eventsBegin = device.m_events.size();
        size_t secondFrameBegin = eventsBegin;
        for (int frame = 0; frame < 2; ++frame) {
            secondFrameBegin = frame == 1 ? device.m_events.size() : secondFrameBegin;
            if (!RunFrame(rendering, view, output, settings)) {
                return measure;
            }
        }
        measure.width = view.width;
        measure.height = view.height;
        measure.description = view.pipeline.LastPlanDescription();
        SummarizePlan(view.pipeline.LastReport(), measure);
        ViewInventory inventory(device, resources);
        CollectViewResources(view, inventory);
        measure.inventory = inventory.Rows();
        const std::vector<tk::ResourceTrackingRenderer::BindingEvent> events(
            device.m_events.begin() + static_cast<std::ptrdiff_t>(eventsBegin), device.m_events.end());
        measure.transitions = BarrierModel(false).Run(events, secondFrameBegin - eventsBegin);
        measure.enhancedTransitions = BarrierModel(true).Run(events, secondFrameBegin - eventsBegin);
        // 3 フレーム目: 計画が変わらないので、確保もヒープの作成も起きてはならない。
        const size_t allocationsBefore = device.m_allocations.size() + device.m_heaps.size();
        measure.ok = RunFrame(rendering, view, output, settings);
        measure.extraAllocationsOnThirdFrame = device.m_allocations.size() + device.m_heaps.size() - allocationsBefore;
        SummarizeAllocations(device, allocationBegin, measure);
        return measure;
    }

    /// @brief 製品と同じ順序 (ビューの準備 → 計画 → パスの登録 → 実行) で 1 フレーム進める。
    bool RunFrame(r::RenderResources& rendering, r::RenderViewResources& view,
        r::ResourceHandle<r::RenderTargetTag> output, const r::RenderSettings& settings)
    {
        auto& shared = resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>();
        if (!rendering.PrepareView(view, device, output, settings)) {
            return false;
        }
        resources.Lifetime().AdvanceFrame();
        rendering.PrepareViewResources(view);
        r::RenderViewInputs context{{}, {device, resources, camera, settings, output, ~0u}};
        r::RenderPassOutputs passOutputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = view.nativeWidth;
        context.outputHeight = view.nativeHeight;
        context.chainOutputRT = output;
        context.renderInputs = std::make_shared<r::RenderInputs>();
        context.frameStamp = resources.Lifetime().FrameStamp();
        r::PrepareAdvancedConstants(context, view, {});
        if (!r::PrepareViewRenderPlan(resources, device, settings, view, {shared}).IsValid()) {
            return false;
        }
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        return view.pipeline.Execute(context, passOutputs);
    }

    /// @brief 測定済みのビューを 1 フレーム進め、そのフレームにグラフが出した領域の引き継ぎ (ALIASING) の数を返す。失敗したら -1。
    int StepAndCountActivations(const ViewMeasure& measure, const r::RenderSettings& settings)
    {
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
        const size_t eventsBegin = device.m_events.size();
        if (!RunFrame(rendering, rendering.View(measure.key), measure.output, settings)) {
            return -1;
        }
        int activations = 0;
        for (size_t index = eventsBegin; index < device.m_events.size(); ++index) {
            for (const auto& barrier : device.m_events[index].barriers) {
                activations += barrier.kind == r::GraphBarrierKind::ALIASING ? 1 : 0;
            }
        }
        return activations;
    }

    /// @brief 品質の組 1 つ分の測定を行って出力する。Game View と Scene View を同じ資源管理の上で順に測り、最後にビューの境目を確かめる。
    void MeasureQuality(Quality quality, const Baseline& baseline)
    {
        const auto settings = MakeSettings(quality);
        const char* name = QualityName(quality);
        const auto gameView = MeasureView(1, SCREEN_WIDTH, SCREEN_HEIGHT, settings);
        const auto sceneView = MeasureView(2, SCENE_VIEW_WIDTH, SCENE_VIEW_HEIGHT, settings);
        ASSERT_TRUE(gameView.ok);
        ASSERT_TRUE(sceneView.ok);
        ASSERT_FALSE(gameView.lifetimes.empty());
        ASSERT_GT(gameView.placedCount, 0u) << "計画が一時資源を 1 つもヒープへ置いていない";
        std::printf("[Transient:%s] ## 構成テキスト (Game View)\n%s", name, gameView.description.c_str());
        PrintInventory(name, gameView);
        PrintGraphResources(name, gameView);
        const auto record = [&](const std::string& key, double value) {
            RecordProperty(key + "." + name, std::to_string(value));
        };
        const auto* pool = resources.Lifetime().TryGetOwnedSystem<r::TransientHeapPool>();
        ASSERT_NE(pool, nullptr);
        uint64_t aliveHeapBytes = 0;
        size_t aliveHeapCount = 0;
        for (const auto& heap : device.m_heaps) {
            aliveHeapBytes += heap.alive ? heap.sizeBytes : 0;
            aliveHeapCount += heap.alive ? 1 : 0;
        }
        EXPECT_EQ(pool->MemberCount(), 2u) << "Game View と Scene View の 2 つが共有ヒープを申告している";
        ReportMemory(name, baseline, sceneView, gameView, pool->HeapBytes(), aliveHeapBytes, aliveHeapCount, record);
        // ビューの境目: Game → Scene → Game と 1 フレームずつ回す。確保は増えず、ヒープへ置いた資源は毎フレーム、最初の使用の前に領域を引き継ぐ
        // (共有ヒープは別のビューが同じ領域を使うため。専用ヒープの資源も、計画を毎フレーム同じにするため同じく引き継ぐ)。
        const size_t allocationsBefore = device.m_allocations.size() + device.m_heaps.size();
        EXPECT_EQ(StepAndCountActivations(gameView, settings), static_cast<int>(gameView.placedCount));
        EXPECT_EQ(StepAndCountActivations(sceneView, settings), static_cast<int>(sceneView.placedCount));
        EXPECT_EQ(StepAndCountActivations(gameView, settings), static_cast<int>(gameView.placedCount));
        EXPECT_EQ(device.m_allocations.size() + device.m_heaps.size(), allocationsBefore) << "ビューが交互に描いても、確保もヒープの作成もしない";
        ReportTransitions(name, "GameView", gameView, record);
        ReportTransitions(name, "SceneView", sceneView, record);
        // グラフが状態を決めた資源を、パスが計画と違う使い方で束縛しない (申告と実際の束縛が一致し、状態の追跡が自動の遷移を出さない)。
        for (const ViewMeasure* view : {&gameView, &sceneView}) {
            EXPECT_EQ(view->transitions.undeclaredUses, 0u) << "申告と違う使い方で束縛したグラフの資源がある";
            EXPECT_EQ(view->enhancedTransitions.undeclaredUses, 0u) << "申告と違う使い方で束縛したグラフの資源がある (Enhanced)";
        }
    }

    tk::ResourceTrackingRenderer device; ///< 偽の描画器。確保の要求と束縛の呼び出しを記録する。
    r::ResourceManager resources; ///< 資源管理。
    r::Camera camera; ///< 入力が借りるカメラ。
};

/// @return 2 つの計画で、ヒープへ置いた資源の名前と位置の並びが違うか (一時資源を置き直す再計画か)。
bool PlacementDiffers(const ViewMeasure& before, const ViewMeasure& after)
{
    const auto placement = [](const ViewMeasure& measure) {
        std::vector<std::tuple<std::string, int, uint64_t>> rows;
        for (const auto& lifetime : measure.lifetimes) {
            if (lifetime.heapIndex >= 0) {
                rows.emplace_back(lifetime.name, lifetime.heapIndex, lifetime.heapOffset);
            }
        }
        return rows;
    };
    return placement(before) != placement(after);
}

TEST_F(TransientMemoryMeasureTest, SingleViewReplanRebuildsSharedHeapOnlyWhenItsNeedChanges)
{
    // ビューが 1 つだけのとき、設定を変えて一時資源を置き直しても、共有ヒープの必要量が同じなら共有ヒープは作り直さない。
    // 以前は置き直しのたびに申告を取り下げて申告者が 0 人になり、共有ヒープを返して同じ大きさで作り直していた (作り直しの回数 = 再計画の回数)。
    const auto base = MakeSettings(Quality::HIGH);
    const auto gameView = MeasureView(1, SCREEN_WIDTH, SCREEN_HEIGHT, base);
    ASSERT_TRUE(gameView.ok);
    auto& pool = resources.Lifetime().AcquireOwnedSystem<r::TransientHeapPool>();
    ASSERT_EQ(pool.MemberCount(), 1u) << "ビューは Game View の 1 つだけ";
    auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
    auto& view = rendering.View(gameView.key);
    // Acquire は必要量が変わっていなければ作り直さず、今のヒープと epoch を返すだけ (作り直すと epoch が進む)。
    const auto heapClass = static_cast<uint32_t>(r::ResourceHeapKind::ALL);
    uint64_t epoch = pool.Acquire(resources, heapClass).epoch;
    ViewMeasure previous = gameView;
    size_t needChanges = 0;
    size_t rebuilds = 0;
    size_t sameNeedReplans = 0;
    // 1 フレーム進め、置き直しと共有ヒープの必要量の変化、作り直しを数える。
    const auto step = [&](const r::RenderSettings& settings) {
        rendering.PrepareFrame(settings);
        if (!RunFrame(rendering, view, gameView.output, settings)) {
            return false;
        }
        ViewMeasure current;
        SummarizePlan(view.pipeline.LastReport(), current);
        const bool needChanged = current.plannedSharedBytes != previous.plannedSharedBytes;
        needChanges += needChanged ? 1 : 0;
        sameNeedReplans += !needChanged && PlacementDiffers(previous, current) ? 1 : 0;
        const uint64_t now = pool.Acquire(resources, heapClass).epoch;
        rebuilds += now != epoch ? 1 : 0;
        epoch = now;
        previous = std::move(current);
        return true;
    };
    // 設定を 1 つずつ変えて再計画し、そのたびに元へ戻す。後段の効果ほど、共有ヒープの必要量 (同時に生きる量の最大) を変えにくい。
    const std::vector<std::function<void(r::RenderSettings&)>> changes = {
        [](r::RenderSettings& settings) { settings.postProcess.fxaaEnabled = true; },
        [](r::RenderSettings& settings) { settings.autoExposure.enabled = false; },
        [](r::RenderSettings& settings) { settings.postProcess.bloom.enabled = false; },
        [](r::RenderSettings& settings) { settings.motionBlur.enabled = false; },
        [](r::RenderSettings& settings) { settings.contactShadow.enabled = false; },
        [](r::RenderSettings& settings) { settings.ssr.enabled = false; },
    };
    for (const auto& change : changes) {
        auto changed = base;
        change(changed);
        ASSERT_TRUE(step(changed));
        ASSERT_TRUE(step(base));
    }
    ASSERT_GT(sameNeedReplans, 0u) << "前提: 共有ヒープの必要量が変わらない置き直しを、少なくとも 1 回含む";
    EXPECT_EQ(rebuilds, needChanges) << "共有ヒープを作り直す回数は、必要量が変わった回数と同じ (置き直しの回数ではない)";
    EXPECT_EQ(pool.MemberCount(), 1u) << "置き直しても申告者の数は変わらない";
    std::printf("[Transient:high] ## 1 ビューの再計画: 必要量の変化 %zu 回 / 必要量の変わらない置き直し %zu 回 / 共有ヒープの作り直し %zu 回\n",
        needChanges, sameNeedReplans, rebuilds);
}

TEST_F(TransientMemoryMeasureTest, SingleViewResizeKeepsSharedHeapUntilTheViewIsDestroyed)
{
    // 1 ビューで解像度を変えて戻す。縦と横を入れ替えた解像度は各資源の画素数が同じなので、共有ヒープの必要量も変わらない。
    // 解像度の変更では申告を持ち続けるので、必要量が同じなら共有ヒープは作り直さない (以前は申告を取り下げ、返して同じ大きさで作り直していた)。
    // ビューを破棄すると申告を取り下げ、最後の申告者なので共有ヒープも返す。
    const auto settings = MakeSettings(Quality::HIGH);
    const auto gameView = MeasureView(1, SCREEN_WIDTH, SCREEN_HEIGHT, settings);
    ASSERT_TRUE(gameView.ok);
    auto& pool = resources.Lifetime().AcquireOwnedSystem<r::TransientHeapPool>();
    ASSERT_EQ(pool.MemberCount(), 1u) << "ビューは Game View の 1 つだけ";
    auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
    auto& view = rendering.View(gameView.key);
    // Acquire は必要量が変わっていなければ作り直さず、今のヒープと epoch を返すだけ (作り直すと epoch が進む)。
    const auto heapClass = static_cast<uint32_t>(r::ResourceHeapKind::ALL);
    const uint64_t epoch = pool.Acquire(resources, heapClass).epoch;

    // 解像度を変える (出力先の縦横を入れ替える)。ビューの描画先は作り直すが、共有ヒープはそのまま使う。
    const auto transposed = resources.RenderTargets().Create(SCREEN_HEIGHT, SCREEN_WIDTH, r::RenderTargetDesc{1, r::Format::RGBA8, false});
    ASSERT_TRUE(RunFrame(rendering, view, transposed, settings));
    ASSERT_NE(view.width, gameView.width) << "前提: 解像度の変更 (描画先の作り直し) を通った";
    ViewMeasure resized;
    SummarizePlan(view.pipeline.LastReport(), resized);
    ASSERT_EQ(resized.plannedSharedBytes, gameView.plannedSharedBytes) << "前提: 縦横を入れ替えても共有ヒープの必要量は同じ";
    EXPECT_EQ(pool.MemberCount(), 1u) << "解像度の変更では申告を取り下げない";
    EXPECT_EQ(pool.Acquire(resources, heapClass).epoch, epoch) << "必要量が同じなら、解像度を変えても共有ヒープを作り直さない";

    // 元の解像度へ戻す。
    ASSERT_TRUE(RunFrame(rendering, view, gameView.output, settings));
    ASSERT_EQ(view.width, gameView.width);
    EXPECT_EQ(pool.MemberCount(), 1u);
    EXPECT_EQ(pool.Acquire(resources, heapClass).epoch, epoch) << "解像度を変えて戻しても、必要量が同じなら共有ヒープを作り直さない";

    // ビューを破棄する。共有ヒープを持っているかは、持ち主が持つヒープの合計で確かめる。
    rendering.ReleaseView(gameView.key);
    EXPECT_EQ(pool.MemberCount(), 0u) << "ビューの破棄では申告を取り下げる";
    EXPECT_EQ(pool.HeapBytes(), 0u) << "最後の申告者が去ったので、共有ヒープを返す";
}

/// @brief 計画を使い回すフレーム (構成が同じ) では、パスごとのバリアの並びも作り直さずに使い回し、同じ並びを描画器へ渡す。
TEST_F(TransientMemoryMeasureTest, PlannedBarriersAreReusedWhileThePlanIsSkipped)
{
    // 既定の設定で測る。高品質は TAA の位相 (書く履歴) がフレームごとに変わり、構成が毎フレーム変わる。
    const auto settings = MakeSettings(Quality::DEFAULT);
    auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
    rendering.PrepareFrame(settings);
    const auto output = resources.RenderTargets().Create(SCREEN_WIDTH, SCREEN_HEIGHT, r::RenderTargetDesc{1, r::Format::RGBA8, false});
    auto& view = rendering.View(1);
    // 1 フレームの間に描画器が受け取ったグラフのバリアを、受け取った順に集める。
    const auto runAndCollect = [&] {
        const size_t eventsBegin = device.m_events.size();
        EXPECT_TRUE(RunFrame(rendering, view, output, settings));
        // 実体 (面のアドレス) は前後フレームの履歴の入れ替えで変わるので、種類・前後の使い方・面の数で比べる。
        std::vector<std::tuple<r::GraphBarrierKind, r::GraphResourceUse, r::GraphResourceUse, size_t>> submitted;
        for (size_t index = eventsBegin; index < device.m_events.size(); ++index) {
            for (const auto& barrier : device.m_events[index].barriers) {
                submitted.emplace_back(barrier.kind, barrier.before, barrier.after, barrier.planes.size());
            }
        }
        return submitted;
    };
    static_cast<void>(runAndCollect());
    const auto second = runAndCollect();
    const auto* plannedStorage = view.pipeline.LastReport().passBarriers.data();
    const auto third = runAndCollect();

    ASSERT_FALSE(second.empty());
    EXPECT_EQ(view.pipeline.LastReport().passBarriers.data(), plannedStorage) << "計画を作り直した (並びを使い回していない)";
    EXPECT_EQ(second, third) << "同じ構成のフレームで、描画器へ渡すバリアの並びが変わった";
}

TEST_F(TransientMemoryMeasureTest, MeasureDefaultQuality)
{
    // 既定の描画設定 (Forward) で、1 ビューの実際の確保量・ヒープの配置・遷移の数を測る。
    MeasureQuality(Quality::DEFAULT, BASELINE_DEFAULT);
}

TEST_F(TransientMemoryMeasureTest, MeasureHighQuality)
{
    // 画面空間の効果 (Deferred・TAA・SSR・モーションブラー・体積光・フロクセル霧・接触影・ブルーム) を有効にした設定で同じ測定をする。
    MeasureQuality(Quality::HIGH, BASELINE_HIGH);
}

} // namespace
