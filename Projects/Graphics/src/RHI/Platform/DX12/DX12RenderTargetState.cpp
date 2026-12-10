/// @file    DX12RenderTargetState.cpp
/// @brief   束縛中の描画先をハンドルから引き直し、解放済みの描画先を検出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12RenderTargetState.hpp"

#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "Resources/DX12RenderTarget.hpp"

namespace fbzz::renderer {

DX12RenderTarget* DX12RenderTargetState::ResolveRenderTarget(ResourceManager* resources) const
{
    // いま描画先として束縛しているレンダーターゲット (描画結果を書き込むテクスチャ) を、保存してあるハンドルから実体へ引き直す。
    // ポインターを直接持たず「ハンドル + 所有者の ID」で持つのは、描画先が途中で解放されても
    // 解放済みのメモリを触らないで済むようにするため。見つからなければ nullptr を返す。
    // 何も束縛していない。
    if (!m_renderTargetHandle.IsValid()) {
        return nullptr;
    }
    // 所有者 (ResourceManager) を決める。引数で渡されればそれを使い、無ければ ID から探す。
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_renderTargetOwner);
    // 所有者が消えている、または別の ResourceManager に入れ替わっているなら、ハンドルはもう信用できない。
    if (!owner || owner->GetInstanceId() != m_renderTargetOwner) {
        return nullptr;
    }
    auto* base = owner->Get(m_renderTargetHandle);
    return base ? static_cast<DX12RenderTarget*>(base) : nullptr;
}

DX12RenderTarget* DX12RenderTargetState::ResolveColorAttachment(uint32_t index, ResourceManager* resources) const
{
    // 複数のカラー出力 (MRT) のうち index 番目の描画先を実体へ引き直す。
    // 範囲外・解放済み・キューブマップ・色の番号が範囲外のものは nullptr (使えない) として扱う。
    // 束縛している数より後ろの番号は存在しない。
    if (index >= m_colorAttachmentCount) {
        return nullptr;
    }
    // 所有者 (ResourceManager) を決める。引数で渡されればそれを使い、無ければ ID から探す。
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_renderTargetOwner);
    // 所有者が消えている、または別の ResourceManager に入れ替わっているなら、ハンドルはもう信用できない。
    if (!owner || owner->GetInstanceId() != m_renderTargetOwner) {
        return nullptr;
    }
    // index 番目のカラー出力の記録 (どの描画先の何番目の色か) を取り出して、実体を引く。
    const auto& attachment = m_colorAttachments[index];
    auto* base = owner->Get(attachment.target);
    auto* target = base ? static_cast<DX12RenderTarget*>(base) : nullptr;
    // キューブマップはここでは 2D の色出力として扱えないので除外する。
    return target && !target->IsCubemap() && attachment.colorIndex < target->GetColorCount() ? target : nullptr;
}

bool DX12RenderTargetState::IsRenderTargetLost(ResourceManager* resources) const
{
    // 束縛中の描画先が 1 つでも解放済みになっていないかを調べる。
    // 解放済みの描画先へ描くと GPU エラーになるので、描画を始める前に確認するために使う。
    // 複数カラー出力 (MRT) を 1 つずつ確認する。
    for (uint32_t index = 0; index < m_colorAttachmentCount; ++index) {
        if (!ResolveColorAttachment(index, resources)) {
            return true;
        }
    }
    // 単独の描画先 (深度など) についても、束縛しているのに引けなければ失われたとみなす。
    return m_renderTargetHandle.IsValid() && ResolveRenderTarget(resources) == nullptr;
}

void DX12RenderTargetState::ReportLostRenderTarget(const char* where)
{
    // 描画先が解放済みだったことをログに出す。毎フレーム同じ警告が出続けないよう、1 回だけ報告する。
    if (m_reportedLostRenderTarget) {
        return;
    }
    m_reportedLostRenderTarget = true;
    FBZZ_LOG_WARN("DX12Renderer::%s: bound render target was released (handle=%u:%u). "
                  "Draws are dropped until SetRenderTarget is called again",
                  where, m_renderTargetHandle.id, m_renderTargetHandle.gen);
}

} // namespace fbzz::renderer
