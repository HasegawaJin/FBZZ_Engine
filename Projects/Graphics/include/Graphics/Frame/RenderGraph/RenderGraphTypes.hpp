/// @file    RenderGraphTypes.hpp
/// @brief   宣言・計画・実行の 3 クラスが共有する、グラフの値型 (資源の宣言・パス・実行計画の結果)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note RenderGraph の入れ子型 (RenderGraphResourceDesc など) はこれらの別名で、既存の書き方のまま使える。
#pragma once

#include <Graphics/Api.hpp>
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
    /// @note false の資源と AS は transient でも alias 対象にしない。
    bool allowAliasing = true; ///< 寿命が重ならず、形式が等しい一時資源との共有を許可するかどうか。
};

/// @brief グラフへ登録した 1 つのパス。
struct RenderGraphPass {
    std::string name; ///< 診断に使う登録名。
    std::vector<RenderResourceAccess> accesses; ///< このパスが読み書きする論理資源と用途。
    RenderGraphExecuteFn execute; ///< 実行順が確定した後に呼ぶパス本体。
    bool allowCulling = true; ///< 最終出力に寄与しないパスを除外できるかどうか。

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
    int aliasGroup = -1; ///< 物理資源を共有できる論理資源のグループ番号。共有対象外は -1。
    RenderGraphResourceDesc desc; ///< 対象となる論理資源の宣言。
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
    std::vector<RenderGraphResourceLifetime> lifetimes; ///< 実行計画から求めた論理資源の寿命と共有可否。
    std::vector<RenderGraphPassProfile> profiles; ///< パスごとの CPU と GPU の計測結果。
};

} // namespace fbzz::renderer
