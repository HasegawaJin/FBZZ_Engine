/// @file    RenderGraphTypes.hpp
/// @brief   宣言・計画・実行の 3 クラスが共有する、グラフの値型 (資源の宣言・パス・実行計画の結果)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note RenderGraph の入れ子型 (RenderGraphResourceDesc など) はこれらの別名で、既存の書き方のまま使える。
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fbzz::renderer {

/// @brief パス本体。実行順が確定した後に呼ばれる。
using RenderGraphExecuteFn = std::function<void()>;

/// @brief 論理資源の種別。
enum class RenderGraphResourceKind {
    Unknown,
    RenderTarget,
    Texture,
    Buffer,
    AccelerationStructure
};

/// @note 依存を満たす実行順が複数あるとき、どれを選ぶかの方針。
/// @note どちらを選んでも «依存として申告された制約» は必ず守られる。違うのは、制約が
/// @note 何も言っていない部分をどう埋めるか。
/// @note 設定側の RenderGraphSchedulePolicy (RenderSettings) とは別の型で、RenderPipeline が対応づける。
enum class RenderGraphScheduleMode {
    /// @note 実行可能なパスのうち常に登録順が最小のものを出す。既定。
    /// @note 申告が正しい限り実行順は登録順に一致するので、既存のパイプラインは動かない。
    RegistrationOrder,
    /// @note 生きているリソースの本数をなるべく低く保つ。同時に生存する中間 RT が減るので
    /// @note エイリアスが効きやすくなる代わりに、実行順が登録順から離れる。
    /// @note 申告漏れのあるパス (読むと言っていないリソースを束縛するパス) は即座に壊れる。
    MinimizeLifetimes
};

/// @note リソースの «形»。エイリアシングはこれが一致するかどうかだけで判断する。
/// @note colorCount と withDepth まで持つのは、寸法と形式だけでは深度専用 RT (colorCount=0)
/// @note       とカラーマスクが «同型» と誤判定されていたため。実体の作られ方に効く項目が
/// @note       抜けていると、貸し回した先で別物になる。
struct RenderGraphResourceDesc {
    RenderGraphResourceKind kind = RenderGraphResourceKind::Unknown; ///< 資源の種別。生成と共有の可否を決める。
    uint32_t width = 0; ///< テクスチャまたは描画ターゲットの横幅 [px]。
    uint32_t height = 0; ///< テクスチャまたは描画ターゲットの縦幅 [px]。
    Format   format = Format::RGBA16F; ///< テクスチャや描画先を生成する形式。
    /// @note RenderTarget の同時出力カラー数。0 = 深度専用。Texture / Buffer では 1。
    uint32_t colorCount = 1; ///< RenderTarget の同時カラー出力数。0 は深度専用。
    /// @note 深度バッファを持つか。RenderTarget 以外では false。
    bool withDepth = false; ///< 描画ターゲットに深度面を持たせるかどうか。
    bool external = false; ///< グラフの外から供給される資源かどうか。
    bool transient = true; ///< グラフ内のパス間だけに必要な一時資源かどうか。
    /// @note Buffer / AS の総バイト数。Texture / RenderTarget では 0。
    uint64_t byteSize = 0; ///< Buffer または加速構造の容量 [byte]。
    /// @note Buffer の頂点・要素幅 [byte]。raw / index Buffer と AS では 0。
    uint32_t stride = 0; ///< Buffer の要素幅 [byte]。raw Buffer、インデックス、加速構造は 0。
    /// @note false の資源は他の資源ともビューとも領域を共有せず、このビュー専用のヒープに専用の位置で置く。中身はグラフの後も保たれる。
    /// @note 使い道: グラフの後 (デバッグ表示) に読まれる資源。AS は常に置かない。別のキューで使う資源は、計画がキューの重なりを寿命に入れるので共有してよい。
    bool allowAliasing = true; ///< 寿命が重ならない一時資源との領域の共有 (ビューをまたぐ共有を含む) を許可するかどうか。
    bool withStencil = false; ///< RenderTarget の深度面にステンシルも持たせるか。
    bool reversedZ = false; ///< RenderTarget の深度を near = 1、far = 0 で扱うか。
    /// @note true の資源は、計画が配置を決めて、グラフが実体 (ヒープ上の placed resource) を作る。false は呼び出し側が実体を持つ (インポート)。
    bool owned = true; ///< グラフが実体を確保して持つか。
};

/// @brief 資源 1 つをヒープへ置くときの大きさ・位置の単位・置ける場所の種類。確保の実体を知るデバイスへ問い合わせた結果。
struct RenderGraphAllocationInfo {
    uint64_t sizeBytes = 0; ///< 置くのに要る大きさ [byte]。alignment の倍数。描画先は色と深度の各面を並べた合計。
    uint64_t alignment = 0; ///< ヒープ上の位置を揃える単位 [byte]。D3D12 は 64 KiB (MSAA は 4 MiB)。
    uint32_t heapClass = 0; ///< 同じヒープへ置ける種類の番号。Resource Heap Tier 2 は全部 0、Tier 1 は描画先・テクスチャ・バッファで分かれる。
};

/// @brief 資源の形から確保の大きさを求める関数。デバイスへの問い合わせ、または GPU を使わない見積もり。
using RenderGraphAllocationFn = std::function<RenderGraphAllocationInfo(const RenderGraphResourceDesc&)>;

/// @brief グラフへ登録した 1 つのパス。
struct RenderGraphPass {
    std::string name; ///< 診断に使う登録名。
    std::vector<RenderResourceAccess> accesses; ///< このパスが読み書きする論理資源と用途。
    RenderGraphExecuteFn execute; ///< 実行順が確定した後に呼ぶパス本体。
    bool allowCulling = true; ///< 最終出力に寄与しないパスを除外できるかどうか。
    GraphQueue queue = GraphQueue::GRAPHICS; ///< パスが望むキュー (PassBuilder::UseQueue の申告)。実際に使うキューは計画が能力から決める (RenderGraphExecutionReport::passQueues)。

    /// @brief 読む資源名 (Read と ReadWrite) を申告順に返す。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> Reads() const;

    /// @brief 書く資源名 (Write と ReadWrite) を申告順に返す。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> Writes() const;
};

/// @brief 実行計画から求めた論理資源 1 つの寿命。
struct RenderGraphResourceLifetime {
    std::string name; ///< 診断に使う登録名。
    int firstPass = -1; ///< 資源を最初に使うパスの実行順内の位置。未使用は -1。
    int lastPass = -1; ///< 資源を最後に使うパスの実行順内の位置。
    int heapIndex = -1; ///< 置き先のヒープの番号 (RenderGraphExecutionReport::heaps の添字)。ヒープへ置かない (外部・永続・インポート・加速構造) は -1。
    uint64_t heapOffset = 0; ///< ヒープの先頭からの位置 [byte]。heapIndex が -1 のときは使わない。
    uint64_t placedBytes = 0; ///< ヒープ上で占める大きさ [byte]。
    uint64_t placedAlignment = 0; ///< heapOffset を揃えた単位 [byte]。
    bool sharesMemory = false; ///< ヒープ上の領域が、寿命の重ならない別の資源と重なっているか (ビューをまたぐ重なりは含まない)。true の資源は、最初の使用の前に領域の切り替え (aliasing barrier と初期化) が要る。
    bool firstTouchReads = false; ///< 最初に触るパスがこの資源を読みもするか (書き手より先に読むと、前に領域を使った資源のごみを読む)。デバッグ検査用。
    RenderGraphResourceDesc desc; ///< 対象となる論理資源の宣言。
};

/// @brief 同じ種類の資源を置く 1 つのヒープの計画。
struct RenderGraphHeapLayout {
    uint32_t heapClass = 0; ///< このヒープへ置ける種類の番号 (RenderGraphAllocationInfo::heapClass)。
    bool shared = false; ///< true: 同じキューで順に描く全ビューで 1 つを使い回すヒープ (大きさはビューごとの必要量の最大になる)。false: このビュー専用。
    uint64_t sizeBytes = 0; ///< ヒープの大きさ [byte]。置いた資源の末尾の最大値。
    uint64_t liveLowerBoundBytes = 0; ///< どのパスでも同時に生きている資源の合計の最大値。どんな置き方でもこれより小さくはできない。
    uint32_t resourceCount = 0; ///< このヒープへ置く資源の数。
};

/// @brief 計画が決めたバリア 1 本。資源は寿命の一覧 (RenderGraphExecutionReport::lifetimes) の添字で指す。
/// @note 1 本は資源の面 1 つを指す (描画先の色と深度は別々に切り替える)。テクスチャと AS_SYNC・QUEUE_* の面は COLOR。
/// @note 実行のときに資源の実体のハンドルへ引いて GraphBarrierCommand にし、描画器へ渡す (RenderPipeline)。
struct RenderGraphBarrier {
    static constexpr uint32_t NO_RESOURCE = UINT32_MAX; ///< 資源を指さない (AS_SYNC)。
    GraphBarrierKind kind = GraphBarrierKind::TRANSITION; ///< 種類。
    uint32_t resource = NO_RESOURCE; ///< lifetimes の添字。
    GraphResourceUse before = GraphResourceUse::EXTERNAL; ///< 前の使い方。
    GraphResourceUse after = GraphResourceUse::EXTERNAL; ///< 後の使い方。
    GraphResourcePlane plane = GraphResourcePlane::COLOR; ///< 対象の面。
    GraphQueue queue = GraphQueue::GRAPHICS; ///< QUEUE_* では受け渡す相手のキュー。TRANSITION では切り替えた後の使い方で面を触るキュー (GraphBarrierCommand::queue)。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RenderGraphBarrier&) const = default;
};

/// @brief 描画キュー以外のキューで続けて走るパスの組 (区間) と、描画キューがその完了を待つ位置。位置はどれも実行順の中の位置。
/// @note 区間の前で描画キューがフェンスを進め、区間のキューがそれを待ってから走る (QUEUE_BEGIN)。区間の後で区間のキューがフェンスを進める (QUEUE_END)。
/// @note 描画キューは、区間と依存のあるパスの直前まで待たない (QUEUE_WAIT)。その間の描画キューのパスは区間と重なって走る。
struct RenderGraphQueueRun {
    GraphQueue queue = GraphQueue::ASYNC_COMPUTE; ///< 区間を走らせるキュー。
    size_t firstPass = 0; ///< 区間の最初のパスの位置。
    size_t lastPass = 0; ///< 区間の最後のパスの位置。
    size_t waitPass = 0; ///< 描画キューが区間の完了を待つパスの位置。グラフの最後まで依存が無ければ実行順の数 (最後のパスの後で待つ)。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RenderGraphQueueRun&) const = default;
};

/// @brief パス 1 つの計測結果。
struct RenderGraphPassProfile {
    std::string name; ///< 診断に使う登録名。
    double cpuMilliseconds = 0.0; ///< CPU でパス本体を記録するのに要した時間 [ms]。
    /// @note -1.0 = 未計測 (GPU フックが未設定 or まだ latency 待ち)
    double gpuMilliseconds = -1.0; ///< GPU 上のパス実行時間 [ms]。未計測または結果待ちは -1。
};

/// @brief 計画 (RenderGraphPlanner) と実行 (RenderGraphExecutor) の結果。
struct RenderGraphExecutionReport {
    std::vector<size_t> executionOrder; ///< 登録したパスの添字を実行順に並べた列。
    std::vector<size_t> culledPasses; ///< 出力への依存がなく除外した登録パスの添字列。
    std::vector<GraphQueue> passQueues; ///< 登録したパスの添字 → 実行するキュー。望んだキューが使えなければ GRAPHICS。
    std::vector<RenderGraphQueueRun> queueRuns; ///< 描画キュー以外で走る区間を実行順に並べたもの。すべて GRAPHICS なら空。
    std::vector<RenderGraphResourceLifetime> lifetimes; ///< 実行計画から求めた論理資源の寿命とヒープ上の配置。
    std::vector<RenderGraphHeapLayout> heaps; ///< ヒープの種類ごとの大きさ。lifetimes の heapIndex が指す。
    std::vector<std::vector<RenderGraphBarrier>> passBarriers; ///< 登録したパスの添字 → そのパスの直前に出すバリアの並び。除外したパスは空。
    std::vector<RenderGraphBarrier> exitBarriers; ///< 最後のパスの後に出すバリア。グラフの外とやり取りする資源を外の状態へ返す。
    std::vector<RenderGraphPassProfile> profiles; ///< パスごとの CPU と GPU の計測結果。
};

} // namespace fbzz::renderer
