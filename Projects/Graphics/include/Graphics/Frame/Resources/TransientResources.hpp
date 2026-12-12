/// @file    TransientResources.hpp
/// @brief   レンダーグラフが所有する一時資源 (中間テクスチャ) の実体。計画の置き場所に従ってヒープへ置く。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 1 ビューの描画グラフが 1 つ持つ。計画 (RenderGraphExecutionReport) が変わったときだけ作り直し、毎フレームは確保しない。
/// @note パスは論理名 (RenderResourceRegistry) か PassResources から実体を引く。ビューの資源 (RenderViewResources) には持たせない。
/// @note 跨フレームの履歴 (TAA・露光・フロクセル) は一時資源にしない。それらは呼び出し側が持つ取り込み資源のまま。
/// @note ヒープは 2 種類。共有してよい資源 (RenderGraphHeapLayout::shared) は TransientHeapPool のヒープへ置き、全ビューで 1 組を使い回す。
/// @note       共有しない資源 (allowAliasing = false。非同期コンピュート・グラフの後に読まれるもの) はこのビュー専用のヒープへ置く。
/// @note 描画キューは 1 本で順に実行され、領域の切り替えは aliasing barrier で守るため、処理中のフレームごとに別のヒープは持たない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>
#include <Graphics/Frame/Resources/TransientHeapPool.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceHeap.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer {

/// @brief 1 ビューのグラフが所有する一時資源の実体とヒープ。
class TransientResources {
public:
    TransientResources() = default;
    TransientResources(const TransientResources&) = delete;
    TransientResources& operator=(const TransientResources&) = delete;
    /// @note ビューの資源を `view = {}` で初期値へ戻すときに、パイプラインごと移動される。先に Release してから移動すること。
    TransientResources(TransientResources&&) noexcept = default;
    TransientResources& operator=(TransientResources&&) noexcept = default;

    /// @brief 計画の置き場所を受け取る。配置 (名前・形・位置・ヒープの大きさ) が前回と同じなら何もしない。計画が変わったときに呼ぶ。
    /// @param[in] resources 実体を作る資源管理。
    /// @param[in] report Plan の結果。lifetimes の置き場所 (heapIndex / heapOffset) と heaps を使う。
    /// @note 配置が変わったときは実体を返して置き直す印を付ける。実体は次の Realize が作る。
    /// @note 共有するヒープの必要量は TransientHeapPool へ申告し直す (申告者の番号は持ち続ける)。
    /// @note 番号を持ち続けるのは、1 ビューだけのときに申告者が一瞬 0 人になって、共有ヒープが大きさの変わらない再計画のたびに作り直されるのを防ぐため。
    /// @note 活性化の一覧 (どのパスの前にどの資源を使える状態にするか) は、配置が同じでも毎回作り直す (実行順が変わりうるため)。
    FBZZ_GRAPHICS_API void Reconcile(ResourceManager& resources, const RenderGraphExecutionReport& report);

    /// @brief 実体を揃える。まだ無い実体を作り、共有ヒープが (他のビューの申告で) 作り直されていたら、その上の実体を作り直す。毎フレーム呼ぶ。
    /// @param[in] resources 実体を作る資源管理。
    /// @note 変化が無ければ、共有ヒープの epoch を比べるだけで何もしない。
    FBZZ_GRAPHICS_API void Realize(ResourceManager& resources);

    /// @brief 実体を論理名へ束縛する。登録簿は毎フレーム作り直されるので、計画のあとに毎フレーム呼ぶ。
    FBZZ_GRAPHICS_API void Bind(RenderResourceRegistry& registry) const;

    /// @brief 位置 passIndex のパスの直前に、そのパスが最初に使う資源を使える状態にする (aliasing barrier)。
    /// @param[in] passIndex グラフの宣言順の添字 (RenderGraph::Execute が渡す値)。
    /// @param[in,out] commands 記録先。
    /// @param[in] resources 実体を引く資源管理。
    /// @note 共有ヒープの資源は毎フレーム行う (別のビューが同じ領域を使うため)。専用ヒープの資源は作った直後の 1 フレームだけ。
    FBZZ_GRAPHICS_API void ActivateBeforePass(size_t passIndex, IRenderContext& commands, ResourceManager& resources) const;

    /// @brief このフレームの記録が済んだことを伝える。以後、共有しない資源の活性化は省く。
    void OnFrameRecorded() { m_firstUse = false; }

    /// @brief ビューを破棄するときに呼ぶ。実体とヒープをすべて返し、共有ヒープの申告も取り下げる (最後の申告者なら共有ヒープも返される)。
    /// @param[in,out] resources 実体とヒープの返却先。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);

    /// @brief 解像度を変えるときと、再計画で置き直すときに呼ぶ。実体・専用ヒープ・配置の鍵を返し、共有ヒープの申告 (申告者の番号と必要量) は持ち続ける。
    /// @param[in,out] resources 実体とヒープの返却先。
    /// @note 次の Reconcile が新しい必要量で申告を置き換える。必要量の最大が変わらなければ、共有ヒープは作り直されない。
    /// @note 申告を取り下げると、ビューが 1 つだけのとき申告者が 0 人になり、共有ヒープが返されて同じ大きさで作り直しになる。
    FBZZ_GRAPHICS_API void ReleasePlacement(ResourceManager& resources);

    /// @brief 描画先の実体を返す。無ければ無効なハンドル。
    /// @param[in] id 資源の ID。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> FindTarget(GraphTargetId id) const;
    /// @brief グラフの後も中身が保たれる描画先 (専用ヒープの資源) を返す。共有ヒープの資源・無い資源は無効なハンドル。
    /// @note グラフの後に読む側 (デバッグ表示) は、共有ヒープの資源を読んではならない。次のビューが同じ領域を使う。
    /// @param[in] id 資源の ID。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> FindPersistentTarget(GraphTargetId id) const;
    /// @brief テクスチャの実体を返す。無ければ無効なハンドル。
    /// @param[in] id 資源の ID。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> FindTexture(GraphTextureId id) const;
    /// @brief 持っている実体の数。
    [[nodiscard]] size_t Count() const { return m_items.size(); }

private:
    /// @brief 一時資源 1 つ。配置の鍵 (どの形をどこへ置くか) と実体のハンドル。
    struct Item {
        std::string name; ///< 論理名。
        RenderGraphResourceDesc desc; ///< 形。
        int heapIndex = -1; ///< 置いたヒープの添字 (m_heaps)。
        uint64_t offset = 0; ///< ヒープ先頭からの位置 [byte]。
        uint64_t placedBytes = 0; ///< 置いた大きさ [byte]。
        bool sharesMemory = false; ///< 領域を同じビューの別の資源と共有するか。
        bool sharedHeap = false; ///< 置き先がビューをまたぐ共有ヒープか。
        bool created = false; ///< 実体を作ったか (作れなかった資源を毎フレーム作り直さないための印)。
        ResourceHandle<RenderTargetTag> target; ///< RenderTarget 種別の実体。
        ResourceHandle<TextureTag> texture; ///< Texture 種別の実体。
    };

    /// @brief ヒープの計画が前回と同じかを比べるための鍵。
    struct HeapKey {
        uint32_t heapClass = 0; ///< ヒープの種類。
        bool shared = false; ///< 共有ヒープか。
        uint64_t sizeBytes = 0; ///< 計画の大きさ [byte]。
        bool operator==(const HeapKey&) const = default;
    };

    /// @brief 配置が前回と同じかを比べるための鍵。
    struct LayoutKey {
        std::string name; ///< 論理名。
        uint32_t kind = 0; ///< 種別。
        uint32_t width = 0; ///< 幅。
        uint32_t height = 0; ///< 高さ。
        uint32_t format = 0; ///< 画素形式。
        uint32_t colorCount = 0; ///< 色の面の数。
        uint32_t flags = 0; ///< 深度・ステンシル・反転 Z の有無。
        int heapIndex = -1; ///< ヒープの添字。
        uint64_t offset = 0; ///< 位置。
        bool operator==(const LayoutKey&) const = default;
    };

    [[nodiscard]] static std::vector<LayoutKey> MakeKeys(const RenderGraphExecutionReport& report);
    [[nodiscard]] static std::vector<HeapKey> MakeHeapKeys(const RenderGraphExecutionReport& report);
    /// @brief ヒープ 1 つの持ち方。共有ヒープは借りたもの、専用ヒープは自分で作ったもの。
    struct HeapSlot {
        uint32_t heapClass = 0; ///< ヒープの種類。
        bool shared = false; ///< 共有ヒープか。
        uint64_t sizeBytes = 0; ///< 計画の大きさ [byte]。
        std::unique_ptr<IResourceHeap> owned; ///< 専用ヒープの本体。共有ヒープでは空。実体より後に手放す。
        IResourceHeap* heap = nullptr; ///< 置き先。共有ヒープは借りたもの、専用ヒープは owned。作れなかったら nullptr。
        uint64_t epoch = 0; ///< 共有ヒープを借りた時点の epoch。
        bool leased = false; ///< 共有ヒープを借りたか。
    };

    void PlanItems(ResourceManager& resources, const RenderGraphExecutionReport& report);
    /// @brief 共有ヒープの必要量を申告し直す。要らなくなったら申告を取り下げる。
    /// @param[in,out] resources 申告先 (TransientHeapPool) の持ち主。
    /// @param[in] needs 種類ごとの必要量。空なら共有ヒープを使わない。
    void RequestSharedHeaps(ResourceManager& resources, std::vector<TransientHeapPool::Need> needs);
    void ReleaseItemsOn(ResourceManager& resources, size_t heapIndex);
    void CreateItem(ResourceManager& resources, Item& item);
    void BuildActivations(const RenderGraphExecutionReport& report);

    std::vector<HeapSlot> m_heaps; ///< 計画のヒープ (report.heaps と同じ並び)。
    uint64_t m_member = 0; ///< TransientHeapPool での申告者の番号。0 は申告していない。
    std::vector<Item> m_items; ///< 実体。
    std::vector<LayoutKey> m_keys; ///< 今の配置の鍵。
    std::vector<HeapKey> m_heapKeys; ///< 今のヒープの計画 (鍵の一部)。
    std::vector<std::vector<uint32_t>> m_activations; ///< パスの宣言順の添字 → そのパスの直前に活性化する m_items の添字。
    uint64_t m_owner = 0; ///< 作った資源管理の識別子。別の管理へ移ったら作り直す。
    bool m_firstUse = true; ///< 作った直後で、まだ 1 フレームも記録していないか。
};

} // namespace fbzz::renderer
