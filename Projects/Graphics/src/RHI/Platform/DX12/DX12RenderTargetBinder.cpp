/// @file    DX12RenderTargetBinder.cpp
/// @brief   DirectX 12 の描画器の描画先の束縛・クリア・ビューポートと、記録先コマンドリストの選択 (IRenderContext)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12RenderTargetBinder.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include "Resources/DX12AccelerationStructure.hpp"
#include "Resources/DX12Buffer.hpp"
#include "Resources/DX12ConstantBuffer.hpp"
#include "Commands/DX12UploadArenaSizing.hpp"
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12PipelineTargetKey.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12Texture.hpp"
#include "Baking/DX12IblBaker.hpp"
#include "Baking/DX12HdriBaker.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12StructuredBuffer.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <optional>
#include <span>

namespace fbzz::renderer {

namespace {
bool IsValidColorOnlyAttachment(const DX12RenderTarget* target, uint32_t colorIndex,
                                uint32_t width, uint32_t height, DXGI_FORMAT format)
{
    // 「色だけ」の描画先として束縛できるか調べる。
    // 複数の色面を同時に描き込む (MRT) には、全部が同じ大きさ・同じ形式で、深度やキューブマップを持たないことが必要。
    if (!target || target->IsCubemap() || target->HasDepth() || colorIndex >= target->GetColorCount()) {
        return false;
    }
    return target->GetWidth() == width && target->GetHeight() == height && target->GetColorFormat() == format;
}

/// @brief 検証済みの色面の組。1 回の MRT の束縛に使う。
struct ResolvedColorSet {
    std::array<ID3D12Resource*, DX12RenderTarget::MAX_COLOR> resources{}; ///< 色面の資源。MRT 上の位置の順で、所有しない。
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> views{}; ///< 色面の RTV。resources と同じ添字。
    uint32_t width = 0; ///< 全面に共通の幅 (ピクセル)。
    uint32_t height = 0; ///< 全面に共通の高さ (ピクセル)。
};

/// @brief 色面の組を検証し、束縛に使う資源を集める。
/// @param[in] colors 束縛する色面。MRT 上の位置の順。
/// @param[in] resources colors を解決する管理者。
/// @return 束縛できる組の資源。1 つでも条件に合わなければ空。
/// @note 描画先の作成後に変わらない属性だけを読むので、生産側と描画スレッドのどちらで呼んでも同じ答えになる。
std::optional<ResolvedColorSet> ResolveColorSet(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    if (colors.empty() || colors.size() > DX12RenderTarget::MAX_COLOR) {
        return std::nullopt;
    }
    // 先頭の面を基準に、寸法・形式・資源の重複を調べる。
    const auto* firstTarget = static_cast<const DX12RenderTarget*>(resources.Get(colors.front().target));
    if (!firstTarget) {
        return std::nullopt;
    }
    ResolvedColorSet resolved;
    resolved.width = firstTarget->GetWidth();
    resolved.height = firstTarget->GetHeight();
    const auto format = firstTarget->GetColorFormat();
    for (size_t index = 0; index < colors.size(); ++index) {
        const auto& attachment = colors[index];
        const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(attachment.target));
        if (!IsValidColorOnlyAttachment(target, attachment.colorIndex, resolved.width, resolved.height, format)) {
            return std::nullopt;
        }
        resolved.resources[index] = target->GetColorResource(attachment.colorIndex);
        resolved.views[index] = target->GetRtv(attachment.colorIndex);
        // 同じ資源が 2 度並んでいないかを確認する。同じ資源への同時書き込みは未定義の結果になるため。
        const auto previousColors = std::span{resolved.resources}.first(index);
        const bool alreadyAttached = std::find(previousColors.begin(), previousColors.end(), resolved.resources[index])
            != previousColors.end();
        if (!resolved.resources[index] || !resolved.views[index].ptr || alreadyAttached) {
            return std::nullopt;
        }
    }
    return resolved;
}

} // namespace

void DX12RenderTargetBinder::Clear(const math::Vector4& color)
{
    // いま束縛している描画先の色を 1 色で塗りつぶす (クリア)。深度も遠端へ戻す。
    // フレームの最初や、パスの最初に前回の内容を消すために呼ぶ。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    // 束縛している描画先がリサイズなどで解放されていたら、解放済みメモリへ描かないようにクリアを捨てる。
    if (m_targetState.IsRenderTargetLost()) {
        m_targetState.ReportLostRenderTarget("Clear");
        return;
    }
    // ClearRenderTargetView に渡す色 (RGBA の 4 要素)。
    const float clearColor[] = {color.x, color.y, color.z, color.w};
    // 色面を個別に指定して束縛している (MRT) 場合は、それぞれの RTV を塗る。深度面は無い。
    // ClearRenderTargetView は GPU 側で描き込み先 (RTV) を指定色で埋める命令。
    if (m_targetState.GetColorAttachmentCount() != 0) {
        for (uint32_t index = 0; index < m_targetState.GetColorAttachmentCount(); ++index) {
            const auto* target = m_targetState.ResolveColorAttachment(index);
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(
                target->GetRtv(m_targetState.GetColorAttachments()[index].colorIndex), clearColor, 0, nullptr);
        }
        return;
    }
    // 専用の描画先を束縛しているときの処理。
    if (DX12RenderTarget* const target = m_targetState.ResolveRenderTarget()) {
        // キューブマップは、選んでいる面の RTV と、同じミップの深度を塗る。
        if (target->IsCubemap() && m_targetState.GetCubeRtv().ptr) {
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(m_targetState.GetCubeRtv(), clearColor, 0, nullptr);
            m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(target->GetDsv(m_targetState.GetCubeMip()),
                D3D12_CLEAR_FLAG_DEPTH, FarDepth(target->IsReversedZ()), 0, 0, nullptr);
            return;
        }
        // 通常の描画先は、色面を 1 枚ずつ塗る。
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(
                target->GetRtv(index), clearColor, 0, nullptr);
        }
        // IRenderer::Clear は深度も最遠値へ戻す契約。RenderSystem は Clear(色) しか呼ばないので、
        // 残すと前の値のまま深度比較が全滅する。
        if (target->HasDepth()) {
            m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
                target->GetDsv(), target->GetDepthClearFlags(), FarDepth(target->IsReversedZ()), 0, 0, nullptr);
        }
    // 描画先を指定していないときは、画面のバックバッファが対象。
    } else {
        // バックバッファに描いたことを記録する。表示するかどうか (Present するか) の判断に使う。
        m_context.GetFrameSync().MarkBackBufferWritten();
        m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(m_context.GetSwapChain().GetCurrentRtv(), clearColor, 0, nullptr);
        // バックバッファも DX11 と同じく色クリア時に深度を 1.0 へ戻す。
        m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
            m_context.GetSwapChain().GetDsv(), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }
}

void DX12RenderTargetBinder::ClearDepth()
{
    // 深度バッファだけを遠端の値でクリアする。全体を消す。
    ClearDepthRegion(0, 0, 0, 0);
}

/// @see https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-cleardepthstencilview D3D12 ClearDepthStencilView の矩形指定。
void DX12RenderTargetBinder::ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    // 深度バッファの一部の矩形だけをクリアする。矩形が空 (幅か高さが 0) なら全体を消す。
    // シャドウマップのアトラス (複数の影を 1 枚にまとめた画像) の一区画だけを消したいときなどに使う。
    // 色面だけの束縛には深度面が無いので何もしない。
    if (m_targetState.GetColorAttachmentCount() != 0) {
        return;
    }
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    if (m_targetState.IsRenderTargetLost()) {
        m_targetState.ReportLostRenderTarget("ClearDepth");
        return;
    }

    // ターゲット専用の深度面を選ぶ。既定の描画先なら画面が更新されたことも記録する。
    // ターゲット専用の深度面を選ぶ。既定の描画先なら画面が更新されたことも記録する。
    DX12RenderTarget* const target = m_targetState.ResolveRenderTarget();
    if (target && !target->HasDepth()) {
        return;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depthView{};
    if (target) {
        const uint32_t depthMip = target->IsCubemap() ? m_targetState.GetCubeMip() : 0;
        depthView = target->GetDsv(depthMip);
    } else {
        m_context.GetFrameSync().MarkBackBufferWritten();
        depthView = m_context.GetSwapChain().GetDsv();
    }

    // 矩形が空の指定は D3D12 へ矩形数 0 として渡し、深度面全体を遠端の値で消去する。
    // 深度の「遠端」の値。通常は 1.0、リバース Z (近い方を 1、遠い方を 0 にして精度を稼ぐ方式) では 0。
    const float farDepth = FarDepth(target && target->IsReversedZ());
    const D3D12_RECT region{static_cast<LONG>(x), static_cast<LONG>(y),
                            static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    // 矩形が指定されていれば、その範囲だけを遠端の値で消す。ClearDepthStencilView は深度ビューを指定の値で埋める GPU 命令。
    const bool partial = width != 0 && height != 0;
    m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
        depthView, target ? target->GetDepthClearFlags() : D3D12_CLEAR_FLAG_DEPTH, farDepth, 0,
        partial ? 1u : 0u, partial ? &region : nullptr);
}

void DX12RenderTargetBinder::TransitionCurrentTargetForRead()
{
    // いま束縛している描画先の色・深度を「シェーダーで読む」状態へ切り替える予約をする。
    // 描き終えた絵を次のパスでテクスチャとして読む前に呼ぶ。バリアは QueueTransition で溜め、後でまとめて発行される。
    if (m_targetState.GetColorAttachmentCount() != 0) {
        for (uint32_t index = 0; index < m_targetState.GetColorAttachmentCount(); ++index) {
            if (auto* target = m_targetState.ResolveColorAttachment(index)) {
                m_stateTracker.QueueTransition(target->GetColorResource(m_targetState.GetColorAttachments()[index].colorIndex),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        return;
    }
    if (auto* target = m_targetState.ResolveRenderTarget()) {
        if (target->IsCubemap()) {
            m_stateTracker.QueueTransition(target->GetCubeResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        else {
            for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
                m_stateTracker.QueueTransition(target->GetColorResource(index), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        if (target->HasDepth()) {
            m_stateTracker.QueueTransition(target->GetDepthResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
}

ID3D12GraphicsCommandList* DX12RenderTargetBinder::RecordingList() const
{
    // いま命令を記録すべきコマンドリストを返す。コンピュート区間なら非同期コンピュート用、そうでなければ描画用。フレーム外は nullptr。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return nullptr;
    }
    if (m_context.GetFrameSync().IsComputeListOpen()) {
        return m_context.GetFrameSync().GetComputeList();
    }
    return m_context.GetFrameSync().GetCommandList();
}

void DX12RenderTargetBinder::RebindAfterListSplit()
{
    // 描画の列を割った (リストを閉じて投入し、Reset で開き直した) 直後に、落ちた束縛 (描画先のビュー・ビューポート・シザー) を張り直す。
    // 資源の状態は変えない。列を割るのはキューの受け渡しの所で、そこでは描画グラフの計画が状態を決めている (ここで描画先へ戻すと、別のキューへ渡した資源を切り替えてしまう)。
    // 次のパスは自分の描画先を束縛し直すが、束縛しないまま描く呼び出し側のために、割る前と同じ束縛を残す。
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        return;
    }
    if (m_targetState.IsRenderTargetLost()) {
        m_targetState.ReportLostRenderTarget("RebindAfterListSplit");
        return;
    }
    // 独立した色面を束縛していた場合は、面ごとに RTV を解決して並べ直す。
    if (m_targetState.GetColorAttachmentCount() != 0) {
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
        for (uint32_t index = 0; index < m_targetState.GetColorAttachmentCount(); ++index) {
            const auto* target = m_targetState.ResolveColorAttachment(index);
            rtvs[index] = target->GetRtv(m_targetState.GetColorAttachments()[index].colorIndex);
        }
        // 出力マージャー (描画結果を書き込む最終段) の描き込み先を、この RTV の並びに設定する。深度は使わない。
        commands->OMSetRenderTargets(m_targetState.GetColorAttachmentCount(), rtvs.data(), FALSE, nullptr);
        // 覚えているビューポートとシザー矩形を、コマンドリストへ再設定する。リストの Reset で消えているため。
        m_targetState.ApplyRasterRegion(*commands);
        return;
    }
    BindDrawTargetViews(*commands, m_targetState.ResolveRenderTarget());
    m_targetState.ApplyRasterRegion(*commands);
}

void DX12RenderTargetBinder::QueueDrawTargetWrites(const DX12RenderTarget& target)
{
    // 描画先の色面を「描き込み先」(RENDER_TARGET)、深度を「深度書き込み」(DEPTH_WRITE) の状態へ切り替える予約をする。
    for (uint32_t index = 0; index < target.GetColorCount(); ++index) {
        m_stateTracker.QueueTransition(target.GetColorResource(index), D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (target.HasDepth()) {
        m_stateTracker.QueueTransition(target.GetDepthResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
}

void DX12RenderTargetBinder::BindDrawTargetViews(ID3D12GraphicsCommandList& commands, const DX12RenderTarget* target) const
{
    // 描画先のビュー (RTV: 色の描き込み先、DSV: 深度の描き込み先) を、コマンドリストへ設定する。
    // キューブの面を選択中ならその面、描画先が無ければバックバッファ、それ以外なら描画先の全色面を設定する。
    if (m_targetState.HasCubeFace()) {
        // キャプチャ中はキューブ全体の代わりに、選択中の面と mip の RTV / DSV を戻す。
        // キャプチャ中はキューブ全体の代わりに、選択中の面と mip の RTV / DSV を戻す。
        const auto cubeRtv = m_targetState.GetCubeRtv();
        const auto dsv = target ? target->GetDsv(m_targetState.GetCubeMip()) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        commands.OMSetRenderTargets(1, &cubeRtv, FALSE, dsv.ptr ? &dsv : nullptr);
        return;
    }
    if (!target) {
        // バックバッファの RTV と深度の DSV を設定する。
        const auto rtv = m_context.GetSwapChain().GetCurrentRtv();
        const auto dsv = m_context.GetSwapChain().GetDsv();
        commands.OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        return;
    }

    // 描画先の色面の RTV を並べて、まとめて設定する。深度が無ければ DSV は渡さない。
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
    for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
        rtvs[index] = target->GetRtv(index);
    }
    const auto dsv = target->GetDsv();
    commands.OMSetRenderTargets(target->GetColorCount(), rtvs.data(), FALSE,
                                target->HasDepth() ? &dsv : nullptr);
}

void DX12RenderTargetBinder::SetRenderTarget(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources)
{
    // 描画先を切り替える。無効なハンドルならバックバッファ (画面) に戻す。
    // 前の描画先は読み取り状態へ、新しい描画先は書き込み状態へ、バリアでまとめて切り替える。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    // リサイズ等で旧 RT が解放されていることがあるため、読み取りへの遷移前にハンドルから引き直す。
    TransitionCurrentTargetForRead();
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));

    // 無効なハンドルはバックバッファを選ぶ。独立した色面やキューブ面の指定を解除する。
    m_targetState.SelectRenderTarget(target ? handle : ResourceHandle<RenderTargetTag>{},
                                   target ? resources.GetInstanceId() : 0);
    if (target) {
        QueueDrawTargetWrites(*target);
    }

    // 旧 RT の読み取り遷移と新 RT の書き込み遷移をまとめて記録してから、描画先を束縛する。
    m_stateTracker.FlushBarriers(commands);
    BindDrawTargetViews(*commands, target);
    // ビューポートとシザーを描画先の大きさに合わせる。
    const auto width = target ? target->GetWidth() : m_context.GetSwapChain().GetWidth();
    const auto height = target ? target->GetHeight() : m_context.GetSwapChain().GetHeight();
    SetRasterRegion(*commands, 0, 0, width, height);
}

bool DX12RenderTargetBinder::CanSetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    return ResolveColorSet(colors, resources).has_value();
}

bool DX12RenderTargetBinder::SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    // 複数のテクスチャを、別々の色面として同時に描き込む (MRT: マルチレンダーターゲット)。
    // 描画用のコマンドを記録中でなければ設定できない。
    const bool graphicsRecording = m_context.GetFrameSync().IsFrameOpen() && !m_context.GetFrameSync().IsComputeListOpen();
    if (!graphicsRecording) {
        return false;
    }
    auto* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        return false;
    }
    // 全面を検証してから遷移と束縛を変更し、入力不正で既存の出力状態を失わない。
    const auto resolved = ResolveColorSet(colors, resources);
    if (!resolved) {
        return false;
    }

    // 直前の描画先は、この後テクスチャとして読まれるかもしれないので、読み取り状態へ切り替える予約をする。
    TransitionCurrentTargetForRead();
    for (size_t index = 0; index < colors.size(); ++index) {
        m_stateTracker.QueueTransition(resolved->resources[index], D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    m_stateTracker.FlushBarriers(commands);
    // 記録状態へ、個別の色面の束縛を記憶させる (後でクリアや復帰で使う)。
    m_targetState.SelectColorAttachments(colors, resources.GetInstanceId());
    commands->OMSetRenderTargets(m_targetState.GetColorAttachmentCount(), resolved->views.data(), FALSE, nullptr);
    SetRasterRegion(*commands, 0, 0, resolved->width, resolved->height);
    return true;
}

void DX12RenderTargetBinder::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    // ビューポート (描く範囲) を設定する。大きさ 0 は無効。
    if (!m_context.GetFrameSync().IsFrameOpen() || width == 0u || height == 0u) {
        return;
    }
    auto* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        return;
    }

    // シャドウアトラスのタイルに絞るときは、ビューポートとシザーを一緒に更新する。
    SetRasterRegion(*commands, x, y, width, height);
}

void DX12RenderTargetBinder::SetRasterRegion(ID3D12GraphicsCommandList& commands, uint32_t x, uint32_t y,
                                   uint32_t width, uint32_t height)
{
    // ビューポートとシザー矩形を 1 つの範囲として、記憶とコマンドリストの両方に設定する。
    // 記憶しておくのは、コマンドリストの分割後などに同じ設定を戻せるようにするため。
    m_targetState.SetRasterRegion(x, y, width, height);
    m_targetState.ApplyRasterRegion(commands);
}

void DX12RenderTargetBinder::SetRenderTargetFace(
    ResourceHandle<RenderTargetTag> handle, uint32_t face, uint32_t mip, ResourceManager& resources)
{
    // キューブマップの描画先の、指定した面 (0〜5) とミップへ描画先を切り替える。
    // 反射用の環境マップや IBL の生成で、6 面を 1 面ずつ描くときに使う。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));
    // キューブマップでない・面が 0〜5 の範囲外・ミップが範囲外のときは何もしない。
    if (!target || !target->IsCubemap() || face >= 6 || mip >= target->GetMipCount()) {
        return;
    }
    // 編集対象の面と mip を記憶し、同じ mip の深度面と組にして束縛する。
    TransitionCurrentTargetForRead();
    m_targetState.SelectCubeFace(handle, resources.GetInstanceId(), target->GetFaceRtv(face, mip), face, mip);
    m_stateTracker.QueueTransition(target->GetCubeResource(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_stateTracker.QueueTransition(target->GetDepthResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    auto* commands = m_context.GetFrameSync().GetCommandList();
    m_stateTracker.FlushBarriers(commands);
    const auto dsv = target->GetDsv(mip);
    const auto cubeRtv = m_targetState.GetCubeRtv();
    commands->OMSetRenderTargets(1, &cubeRtv, FALSE, &dsv);

    // ミップが 1 段下がるごとに大きさは半分になる (右シフト)。最小は 1 ピクセル。
    const uint32_t mipSize = (std::max)(1u, target->GetWidth() >> mip);
    SetRasterRegion(*commands, 0, 0, mipSize, mipSize);
}

} // namespace fbzz::renderer
