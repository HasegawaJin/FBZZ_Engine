/// @file    GraphBarrier.hpp
/// @brief   描画グラフが計画で決めるバリアの、API に依らない形 (資源の使い方と、同期・アクセス・レイアウトの範囲)。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 計画 (RenderGraphPlanner) が使い方の切り替えを並べ、描画器が API のバリアへ変換する (DX12 は Enhanced Barriers か従来の ResourceBarrier)。
/// @see Docs/design/render-graph.md
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <cstddef>
#include <cstdint>

namespace fbzz::renderer {

/// @brief グラフの資源の使い方。バリアの前と後をこの値で表す。
enum class GraphResourceUse : uint8_t {
    UNDEFINED, ///< 中身を持たない。ヒープの同じ領域を別の資源が使った直後で、前の中身は捨ててよい。
    EXTERNAL, ///< グラフの外が決める状態。グラフの入口の前と出口の後。描画器が自分で追っている状態に読み替える。
    RENDER_TARGET, ///< 描画先として書く。色の面は描画先、深度の面は深度の書き込み。
    SHADER_READ, ///< シェーダー (頂点・ピクセル・コンピュート・レイ) が読む。
    UNORDERED_ACCESS, ///< シェーダーが UAV として読み書きする。
};

/// @brief 資源の面。描画先の色と深度は、同期の段階もレイアウトも違うので、計画は面ごとに使い方を追う。
/// @note 描画先の色の面が複数 (MRT) あっても、まとめて 1 つの COLOR として扱う (どのパスも色の面をそろえて使う)。
enum class GraphResourcePlane : uint8_t {
    COLOR, ///< 描画先の色の面 (全部)、またはテクスチャ。
    DEPTH, ///< 描画先の深度の面。
};

/// @brief 面の種類の数 (COLOR と DEPTH)。面ごとの表の大きさに使う。
inline constexpr size_t GRAPH_RESOURCE_PLANE_COUNT = 2;

/// @brief パスを実行する GPU のキュー。
/// @note 描画キュー (GRAPHICS) が «本線» で、ほかのキューのパスは本線から受け渡されて走り、本線へ結果を返す。
/// @note コンピュートキューは描画先・深度の書き込み・ピクセルシェーダーの読み取りを扱えない。受け渡す面の切り替えは本線の側で済ませる。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-layout-compatibility D3D12 Enhanced Barriers: Command Queue Layout Compatibility
enum class GraphQueue : uint8_t {
    GRAPHICS, ///< 描画キュー (D3D12 の DIRECT)。描画も計算もできる。
    ASYNC_COMPUTE, ///< 非同期コンピュートキュー (D3D12 の COMPUTE)。計算だけを、描画キューの仕事と並べて走らせる。
};

/// @brief バリアの前に終わるのを待つ、またはバリアの後で待たせる GPU の処理段階。
enum class GraphSync : uint8_t {
    RENDER_TARGET, ///< 描画先への出力。
    DEPTH_STENCIL, ///< 深度テストと深度の書き込み。
    ALL_SHADING, ///< すべてのシェーダー段階 (頂点・ピクセル・コンピュート・レイ)。
    ALL, ///< すべての処理。グラフの外へ返すとき。
};

/// @brief バリアの前後で資源へ行うアクセス。キャッシュの書き戻しと無効化の範囲を決める。
enum class GraphAccess : uint8_t {
    NO_ACCESS, ///< アクセスしない (前の中身を捨てる)。
    COMMON, ///< レイアウトが許すどのアクセスでもよい。グラフの外へ返すとき。
    RENDER_TARGET, ///< 描画先への書き込み。
    DEPTH_STENCIL_WRITE, ///< 深度の書き込み。
    SHADER_RESOURCE, ///< シェーダーからの読み取り。
    UNORDERED_ACCESS, ///< UAV の読み書き。
};

/// @brief テクスチャのメモリ上の並べ方 (圧縮の有無など)。使い方ごとに GPU が都合のよい形へ並べ替える。
enum class GraphLayout : uint8_t {
    UNDEFINED, ///< 中身を持たない。
    COMMON, ///< どのキューでもどの使い方へでも移れる共通の形。グラフの外とはこの形で受け渡す。
    RENDER_TARGET, ///< 描画先。
    DEPTH_STENCIL_WRITE, ///< 深度の書き込み。
    SHADER_RESOURCE, ///< シェーダーからの読み取り。
    UNORDERED_ACCESS, ///< UAV。
};

/// @brief 使い方 1 つの、同期・アクセス・レイアウトの範囲。
struct GraphBarrierScope {
    GraphSync sync = GraphSync::ALL; ///< 待つ (待たせる) 処理段階。
    GraphAccess access = GraphAccess::NO_ACCESS; ///< 行うアクセス。
    GraphLayout layout = GraphLayout::UNDEFINED; ///< テクスチャの並べ方。

    /// @brief 全項目が等しいかを比較する。
    constexpr bool operator==(const GraphBarrierScope&) const = default;
};

/// @brief 使い方と面から、同期・アクセス・レイアウトの範囲を求める。
/// @param[in] use 使い方。
/// @param[in] plane 面。描画先の深度だけが色と違う範囲になる。
/// @return 範囲。UNDEFINED は前のすべての処理を待つが書き戻すアクセスを持たない形 (前の持ち主の中身は捨てる)。EXTERNAL はグラフの外へ返すときの共通の形 (全段階・共通アクセス・COMMON レイアウト)。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#compatibility-with-legacy-d3d12_resource_states D3D12 Enhanced Barriers: Compatibility with legacy D3D12_RESOURCE_STATES
[[nodiscard]] constexpr GraphBarrierScope ScopeOfUse(GraphResourceUse use, GraphResourcePlane plane)
{
    switch (use) {
    case GraphResourceUse::UNDEFINED:
        return {GraphSync::ALL, GraphAccess::NO_ACCESS, GraphLayout::UNDEFINED};
    case GraphResourceUse::EXTERNAL:
        return {GraphSync::ALL, GraphAccess::COMMON, GraphLayout::COMMON};
    case GraphResourceUse::RENDER_TARGET:
        if (plane == GraphResourcePlane::DEPTH) {
            return {GraphSync::DEPTH_STENCIL, GraphAccess::DEPTH_STENCIL_WRITE, GraphLayout::DEPTH_STENCIL_WRITE};
        }
        return {GraphSync::RENDER_TARGET, GraphAccess::RENDER_TARGET, GraphLayout::RENDER_TARGET};
    case GraphResourceUse::SHADER_READ:
        return {GraphSync::ALL_SHADING, GraphAccess::SHADER_RESOURCE, GraphLayout::SHADER_RESOURCE};
    case GraphResourceUse::UNORDERED_ACCESS:
        return {GraphSync::ALL_SHADING, GraphAccess::UNORDERED_ACCESS, GraphLayout::UNORDERED_ACCESS};
    }
    return {};
}

/// @brief 計画が並べるバリアの種類。
enum class GraphBarrierKind : uint8_t {
    TRANSITION, ///< before から after への使い方の切り替え。
    ALIASING, ///< ヒープの同じ領域を使っていた別の資源から、この資源へ切り替える。直後に UNDEFINED からの TRANSITION が続く。
    DISCARD, ///< 切り替えた描画先・深度の中身を捨てて初期化する。直前の TRANSITION で描画先になっていること。
    AS_SYNC, ///< 加速構造の構築の完了を、後の読み (レイの追跡・TLAS の構築) に待たせる。資源を指さない。
    QUEUE_BEGIN, ///< 描画キューのここまでの仕事を投入してフェンスを進め、queue がその完了を待ってから、以降を queue に記録する。資源を指さない。
    QUEUE_END, ///< queue の記録を閉じて投入し、queue のフェンスを進める。以降の記録は描画キューへ戻る。描画キューはまだ待たない。資源を指さない。
    QUEUE_WAIT, ///< 描画キューが、queue の最後に進めたフェンスを待つ。ここまでの描画は先に投入し、待たずに走らせる。資源を指さない。
};

/// @brief 実行のときに描画器へ渡すバリア 1 本。計画のバリアの資源を、今フレームの実体のハンドルへ引いたもの。
/// @note target と texture のどちらか 1 つだけが有効。AS_SYNC と QUEUE_* はどちらも無効。
/// @note 1 本は資源の面 1 つを指す。描画先の色と深度を両方切り替えるときは、面ごとに 1 本ずつ並ぶ。
/// @note QUEUE_* の前後で記録先のキューが変わる。描画器は並びを先頭から順に、そのときの記録先のキューへ出す。
struct GraphBarrierCommand {
    GraphBarrierKind kind = GraphBarrierKind::TRANSITION; ///< 種類。
    GraphResourceUse before = GraphResourceUse::EXTERNAL; ///< 計画が見込む前の使い方。描画器は実際に追っている状態を優先する。
    GraphResourceUse after = GraphResourceUse::EXTERNAL; ///< 切り替えた後の使い方。
    ResourceHandle<RenderTargetTag> target; ///< 描画先。
    ResourceHandle<TextureTag> texture; ///< テクスチャ。
    GraphResourcePlane plane = GraphResourcePlane::COLOR; ///< 対象の面。描画先は色の全面か深度の面、テクスチャは COLOR。
    GraphQueue queue = GraphQueue::GRAPHICS; ///< QUEUE_* では受け渡す相手のキュー。TRANSITION では切り替えた後の使い方で面を触るキュー (コンピュートキューだけが読む面は、ピクセルシェーダーの読み取りを含まない状態にする)。
};

} // namespace fbzz::renderer
