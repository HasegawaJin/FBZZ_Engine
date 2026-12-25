/// @file    DX12RenderTargetBinder.hpp
/// @brief   DirectX 12 の描画先の束縛・クリア・ビューポートの記録 (IRenderContext の描画先まわり)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/IRenderContext.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <d3d12.h>
#include <span>
#include "DX12Context.hpp"
#include "DX12RenderTargetState.hpp"
#include "Commands/DX12StateTracker.hpp"

namespace fbzz::renderer {

class DX12RenderTarget;
class ResourceManager;

/// @brief 描画先 (バックバッファ・RT・キューブ面・複数の色面) をコマンドリストへ束縛し、クリアとビューポートを記録する。DX12Renderer の部品の 1 つ。
/// @note 状態は DX12RenderTargetState (束縛中の描画先の記憶) と DX12StateTracker (資源遷移) が持ち、ここはそれを使ってリストへ積む。
/// @note 描画スレッド専用。参照で受け取る部品は DX12Renderer が所有し、この部品より長く生きる。
class DX12RenderTargetBinder final {
public:
    /// @param[in] context デバイス・フレーム同期・コマンドリストの所有元。
    /// @param[in] stateTracker 資源遷移を溜めて発行する追跡表。
    /// @param[in] targetState 束縛中の描画先・ビューポートの記憶。
    DX12RenderTargetBinder(DX12Context& context, DX12StateTracker& stateTracker, DX12RenderTargetState& targetState)
        : m_context(context), m_stateTracker(stateTracker), m_targetState(targetState) {}

    /// @brief 束縛中の描画先の色を 1 色で塗りつぶし、深度を遠端へ戻す。
    /// @param[in] color 塗りつぶす色。
    void Clear(const math::Vector4& color);
    /// @brief 束縛中の描画先の深度を遠端へ戻す。
    void ClearDepth();
    /// @brief 束縛中の描画先の深度を矩形だけ遠端へ戻す。幅か高さが 0 なら全面。
    void ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    /// @brief 描画先を束縛する。無効なハンドルはバックバッファを表す。
    void SetRenderTarget(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources);
    /// @brief 同じ大きさ・形式の独立した色面を複数同時に束縛する (MRT)。
    /// @return 束縛できなければ false。
    [[nodiscard]] bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources);
    /// @brief SetRenderTargetColors が受け付ける組かを、束縛せずに答える。
    /// @param[in] colors 束縛する色面。MRT 上の位置の順。
    /// @param[in] resources colors を解決する管理者。
    /// @return 寸法・形式・資源の条件がそろえば true。フレームを記録中かどうかは含めない。
    /// @note 描画先の作成後に変わらない属性だけを読む。この型の中で、描画スレッド以外からも呼べる唯一の関数。
    [[nodiscard]] static bool CanSetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources);
    /// @brief ビューポートとシザーを同じ矩形で設定する。
    void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    /// @brief キューブマップ描画先の 1 面・1 ミップを束縛する。
    void SetRenderTargetFace(ResourceHandle<RenderTargetTag> rt, uint32_t face, uint32_t mip, ResourceManager& resources);

    /// @see Docs/design/async-compute.md
    /// @brief いま記録すべきコマンドリスト。非同期区間ではコンピュートリストを返す。
    /// @note Submit / SetRenderTarget は常に描画リストを使う。区間の中で描画は呼ばない契約。
    [[nodiscard]] ID3D12GraphicsCommandList* RecordingList() const;
    /// @brief 列を割った後の描画リストへ、描画先のビュー・ビューポート・シザーを張り直す。資源の状態は変えない。
    /// @note Reset で束縛が全部落ちる。呼び出し側が SetRenderTarget を呼び直すとは限らないので、割る前と同じ束縛を残す。
    /// @note 状態を変えないのは、列を割るのがキューの受け渡しの所で、そこでは描画グラフの計画が資源の状態を決めているため。
    void RebindAfterListSplit();

private:
    /// @brief 束縛中の描画先の色・深度をシェーダーで読む状態へ遷移する予約をする。
    void TransitionCurrentTargetForRead();
    /// @brief 通常の RT の色・深度資源に描き込めるよう、束縛前に状態遷移を積む。
    /// @param[in] target 遷移する資源を所有する描画先。
    void QueueDrawTargetWrites(const DX12RenderTarget& target);
    /// @brief 状態遷移済みのバックバッファ、通常の RT、またはキューブ面のビューを束縛する。
    /// @param[in,out] commands RTV と DSV の束縛を記録する描画コマンドリスト。
    /// @param[in] target 描画先の借用参照。nullptr はバックバッファを表す。
    void BindDrawTargetViews(ID3D12GraphicsCommandList& commands, const DX12RenderTarget* target) const;
    /// @brief 描画範囲をピクセル単位で記憶し、ビューポートとシザーに同じ矩形を設定する。
    /// @param[in,out] commands 設定を記録する描画コマンドリスト。
    /// @param[in] x 描画先の左端から矩形の左端までのピクセル数。
    /// @param[in] y 描画先の上端から矩形の上端までのピクセル数。
    /// @param[in] width 矩形の幅を示すピクセル数。
    /// @param[in] height 矩形の高さを示すピクセル数。
    void SetRasterRegion(ID3D12GraphicsCommandList& commands, uint32_t x, uint32_t y, uint32_t width, uint32_t height);

    DX12Context& m_context; ///< デバイス・フレーム同期・コマンドリストの所有元 (DX12Renderer が所有)。
    DX12StateTracker& m_stateTracker; ///< 資源遷移の追跡表 (DX12Renderer が所有)。
    DX12RenderTargetState& m_targetState; ///< 束縛中の描画先・ビューポートの記憶 (DX12Renderer が所有)。
};

} // namespace fbzz::renderer
