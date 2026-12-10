/// @file    DX12DrawValidation.cpp
/// @brief   DirectX 12 の描画命令を記録する前の入力検証 (トポロジー・読み取り競合・間接引数・色面の読み取り)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12DrawRecorder.hpp"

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
#include <functional>
#include <string>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

#include "DX12RendererSupport.hpp"

namespace fbzz::renderer {

using dx12_renderer_detail::ContainsBinding;

namespace {
/// @brief 間接描画の補助引数が、間接引数バッファと命令種別に対応しているか確認する。
/// @param[in] call 間接引数のハンドル、バイトオフセット、命令数、インスタンス補正を含む描画要求。
/// @param[in] meshDispatch メッシュシェーダーを起動する場合は true。インスタンス補正はインデックス付き描画専用。
/// @return 指定された補助引数を使えるか、既定値のままであれば true。
bool ValidateDrawIndirectParameters(const DrawCall& call, bool meshDispatch)
{
    // 間接描画 (描画の引数を GPU のバッファから読む方式) の補助指定を検査する。
    // 引数バッファが無いのにオフセットや命令数だけ指定されたら、呼び出し側の誤りとして拒否する。
    const bool hasIndirectArguments = call.indirectArguments.IsValid();
    const bool hasIndirectRange = call.indirectArgumentOffset != 0 || call.indirectCommandCount != 1;
    if (!hasIndirectArguments && hasIndirectRange) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: indirect argument offset/count set without indirectArguments");
        return false;
    }

    // インスタンス補正は、インデックス付き描画の間接命令だけが対応する。
    const bool usesIndexedIndirectCommand = hasIndirectArguments && !meshDispatch;
    if (call.indirectInstanceOffset && !usesIndexedIndirectCommand) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: indirectInstanceOffset requires indexed indirect arguments");
        return false;
    }
    return true;
}
/// @brief 間接命令のレイアウト、書き込み用ディスクリプタ、実行範囲を検証する。
/// @param[in] call 間接命令列の開始バイトと実行する命令数を含む描画要求。
/// @param[in] argumentBuffer GPU が書き込み、ExecuteIndirect が読み取る構造化バッファ。
/// @param[in] expectedStride コマンドシグネチャが要求する一命令のバイト数。0 より大きいこと。
/// @return バッファの指定と実行範囲が有効な場合は true。
bool ValidateIndirectArgumentLayout(const DrawCall& call, const DX12StructuredBuffer& argumentBuffer,
    uint32_t expectedStride)
{
    // 引数バッファが間接命令の 1 件分の大きさ (stride) と一致しているか、UAV の添字を持つかを調べる。
    // 開始位置は先に確かめ、バッファの残りを 1 件の大きさで割った数と命令数を比べる。足し算や掛け算が溢れて検査をすり抜けるのを防ぐため。
    const uint64_t argumentBufferSize = argumentBuffer.GetSize();
    const bool matchesCommandLayout = argumentBuffer.GetStride() == expectedStride
        && argumentBuffer.GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;

    // 開始位置を先に検証する。残りのバイト数を割ってから命令数と比較し、減算や乗算の桁あふれを防ぐ。
    const bool startsWithinBuffer = call.indirectArgumentOffset <= argumentBufferSize;
    const bool fitsCommandCount = startsWithinBuffer
        && call.indirectCommandCount <= (argumentBufferSize - call.indirectArgumentOffset) / expectedStride;
    if (matchesCommandLayout && fitsCommandCount) {
        return true;
    }

    FBZZ_LOG_ERROR("DX12Renderer::Submit: indirect argument buffer stride/UAV/range invalid "
                   "(stride=%u expected=%u offset=%llu count=%u size=%llu)",
                   argumentBuffer.GetStride(), expectedStride,
                   static_cast<unsigned long long>(call.indirectArgumentOffset), call.indirectCommandCount,
                   static_cast<unsigned long long>(argumentBufferSize));
    return false;
}

} // namespace

bool DX12DrawRecorder::ResolvePreparedDraw(const DrawCall& call, PreparedDraw& skinning) const
{
    // スキニング済みの出力 (事前に GPU で計算した変形後の頂点) を使う描画なら、その資源を取り出す。
    // 別のデバイスで作られたものや、無効な行は使えないので false を返す。
    // スキニング済み出力は同じデバイスの有効な行だけを描画に使う。
    if (!call.preparedSkinning) {
        return true;
    }
    const auto& work = prepared_skinning_detail::TicketFactory::Native(*call.preparedSkinning);
    const auto row = call.preparedSkinningRow;
    auto* resource = static_cast<ID3D12Resource*>(work.OutputResource(row));
    if (!resource || work.DeviceIdentity() != m_context.GetDevice()) {
        return false;
    }
    skinning = {&work, resource, row};
    return true;
}

bool DX12DrawRecorder::ValidateDrawTopology(const DrawCall& call, const DX12Shader& shader) const
{
    // 描画の種類 (メッシュシェーダーか通常か、間接か直接か) とプリミティブの形 (三角形リスト・線・ストリップ) が、シェーダーや設定と矛盾していないか確認する。
    const bool meshDispatch = call.meshGroupCountX > 0;
    if (meshDispatch != shader.IsMeshShader()) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: shader stage and meshGroupCountX disagree (shader=%s)",
                       shader.GetPath().c_str());
        return false;
    }

    if (!ValidateDrawIndirectParameters(call, meshDispatch)) {
        return false;
    }

    // メッシュシェーダーの経路ではリスト形式に加え、IA の束縛とワークグループの制限を確認する。
    // リスト形式 (三角形・線を独立した組で並べる形) かを判定する。
    const bool isListTopology = call.topology == PrimitiveTopology::TRIANGLE_LIST
        || call.topology == PrimitiveTopology::LINE_LIST;
    if (meshDispatch) {
        return ValidateMeshDispatch(call, isListTopology);
    }

    // IA の経路では、メッシュ用の Y・Z 指定や間接描画のストリップ指定を拒否する。
    const bool hasAdditionalMeshGroups = call.meshGroupCountY != 0 || call.meshGroupCountZ != 0;
    if (hasAdditionalMeshGroups) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: mesh group Y/Z set without a mesh dispatch");
        return false;
    }
    // 三角形ストリップ (前の頂点を使い回して三角形を連ねる形) は、直接描画のときだけ使える。
    const bool isDirectTriangleStrip = call.topology == PrimitiveTopology::TRIANGLE_STRIP
        && !call.indirectArguments.IsValid();
    if (isListTopology || isDirectTriangleStrip) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: invalid primitive topology for draw");
    return false;
}

bool DX12DrawRecorder::ValidateMeshDispatch(const DrawCall& call, bool isListTopology) const
{
    // メッシュシェーダー描画の条件を検査する。対応 GPU で、リスト形式で、頂点・インデックスバッファを使わず、グループ数が上限内であること。
    const bool hasInputAssemblerBuffers = call.vertexBuffer.IsValid() || call.indexBuffer.IsValid();
    if (!m_context.GetFeatures().SupportsMeshShaders() || !isListTopology || hasInputAssemblerBuffers) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: unsupported mesh shader capability, topology or IA binding");
        return false;
    }
    if (call.indirectArguments.IsValid()) {
        return true;
    }

    // 1 軸あたりのスレッドグループ数が、D3D12 の上限内かを調べる。
    const auto fitsAxis = [](uint32_t groupCount) {
        return groupCount > 0 && groupCount <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    };
    if (!fitsAxis(call.meshGroupCountX) || !fitsAxis(call.meshGroupCountY) || !fitsAxis(call.meshGroupCountZ)) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: direct mesh group counts exceed D3D12 limits");
        return false;
    }
    // X×Y×Z の総数にも上限がある。2 の 22 乗 (約 420 万) グループまで。
    constexpr uint64_t MAX_MESH_GROUPS_PER_DISPATCH = 1u << 22u;
    const uint64_t totalGroups = static_cast<uint64_t>(call.meshGroupCountX) * call.meshGroupCountY * call.meshGroupCountZ;
    if (totalGroups > MAX_MESH_GROUPS_PER_DISPATCH) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: direct mesh group count product exceeds D3D12 limits");
        return false;
    }
    return true;
}

bool DX12DrawRecorder::ValidateDrawReads(const DrawCall& call, ResourceManager& resources,
                                     const PreparedDraw& skinning, bool meshDispatch) const
{
    // raw SRV (型を持たないバイト列として読むバッファ)・メッシュレット・間接参照のバッファが、有効で読める状態かを確認する。
    // raw SRV を指定したスロットだけ照合する。準備済み出力はチケット側が記述子を保持する。
    // 頂点側の raw バッファは t14 以降のレジスタに割り当てる。ログに出すレジスタ番号の計算に使う。
    constexpr uint32_t FIRST_RAW_VERTEX_REGISTER = 14;
    for (uint32_t slot = 0; slot < call.vsRawBuffers.size(); ++slot) {
        const auto rawHandle = call.vsRawBuffers[slot];
        if (!rawHandle.IsValid()) {
            continue;
        }
        if (call.vsBuffers[slot].IsValid()) {
            FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: raw and structured VS buffer conflict at t%u",
                           FIRST_RAW_VERTEX_REGISTER + slot);
            return false;
        }
        if (skinning.UsesRawOutput(rawHandle)) {
            continue;
        }
        const auto* rawBuffer = resources.Get(rawHandle);
        if (!rawBuffer || rawBuffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
            FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: invalid or unreadable raw VS/MS buffer at t%u",
                           FIRST_RAW_VERTEX_REGISTER + slot);
            return false;
        }
    }
    if (call.meshletSelection.IsValid()) {
        const auto* selection = resources.Get(call.meshletSelection);
        if (!meshDispatch || !selection || selection->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
            return false;
        }
    }
    for (const auto handle : call.meshletPages) {
        if (!meshDispatch || !resources.Get(handle)) {
            return false;
        }
    }
    for (const auto handle : call.indirectReadBuffers) {
        const auto* buffer = resources.Get(handle);
        if (!m_context.GetFeatures().SupportsBindless() || !buffer || buffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
            FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: stale or unreadable indirect vertex buffer");
            return false;
        }
    }
    return true;
}

ID3D12CommandSignature* DX12DrawRecorder::ResolveIndirectSignature(const DrawCall& call, bool meshDispatch) const
{
    // 間接描画の種類に合うコマンドシグネチャを返す。メッシュ用・インスタンス補正付き・通常のインデックス描画の 3 通り。
    if (meshDispatch) {
        return m_context.GetDispatchMeshCommandSignature();
    }
    if (call.indirectInstanceOffset) {
        return m_pipelines.GetCache().GetIndexedInstanceOffsetCommandSignature();
    }
    return m_context.GetDrawIndexedCommandSignature();
}

bool DX12DrawRecorder::ValidateIndirectDraw(const DrawCall& call, ResourceManager& resources, bool meshDispatch,
                                        const ID3D12CommandSignature* signature) const
{
    // 間接描画の引数バッファと設定を検査する。1 件の大きさ・範囲・アライメント・他の用途との重複を確認する。
    // GPU への間接命令に必要なキュー側の対応と、引数バッファの基本指定を確認する。
    // メッシュシェーダーなら対応 GPU であること、通常ならインデックスバッファがあることが必要。
    const bool hasRequiredCapability = meshDispatch ? m_context.GetFeatures().SupportsMeshShaders() : call.indexBuffer.IsValid();
    const bool hasAlignedOffset = call.indirectArgumentOffset % alignof(uint32_t) == 0;
    const bool hasExecutableRange = call.indirectCommandCount != 0 && hasAlignedOffset;
    const bool canExecuteSignature = signature && hasRequiredCapability;
    if (!hasExecutableRange || !canExecuteSignature) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: invalid indirect command count/alignment/capability/binding");
        return false;
    }
    const auto* argumentBuffer = static_cast<const DX12StructuredBuffer*>(resources.Get(call.indirectArguments));
    if (!argumentBuffer) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: stale indirect argument buffer handle");
        return false;
    }

    // インスタンス補正付きのインデックス描画は、標準の引数にルート定数一つを含む。
    // 間接命令 1 件のバイト数。通常は DrawIndexed の引数構造体、メッシュは DispatchMesh の引数。
    uint32_t argumentStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    if (meshDispatch) {
        argumentStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
    } else if (call.indirectInstanceOffset) {
        argumentStride += sizeof(uint32_t);
    }
    if (!ValidateIndirectArgumentLayout(call, *argumentBuffer, argumentStride)) {
        return false;
    }

    // 引数バッファを同じ描画の SRV にも束縛すると、間接引数用の状態と競合する。
    // 引数バッファを同じ描画でシェーダーが読むと、間接引数の状態と読み取りの状態が衝突するので禁止する。
    const auto arguments = call.indirectArguments;
    const bool alsoReadsArgumentsAsSrv = call.instanceBuffer == arguments
        || ContainsBinding(call.vsBuffers, arguments)
        || ContainsBinding(call.psBuffers, arguments)
        || ContainsBinding(call.auxiliaryPsBuffers, arguments);
    if (alsoReadsArgumentsAsSrv) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: indirect argument buffer cannot be shader-readable in the same draw");
        return false;
    }
    if (meshDispatch) {
        return true;
    }

    const auto* indexBuffer = static_cast<const DX12Buffer*>(resources.Get(call.indexBuffer));
    if (indexBuffer && indexBuffer->GetKind() == DX12Buffer::Kind::Index) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: DRAW_INDEXED indirect draw requires a valid index buffer");
    return false;
}

bool DX12DrawRecorder::ValidateDrawColorReads(const DrawCall& call, ResourceManager& resources) const
{
    // 複数の描き込み先 (MRT) に設定した色面を、同じ描画のシェーダーが読んでいないか確認する。
    // 同じ資源を読みながら書くと結果が不定になる。
    if (m_targetState.GetColorAttachmentCount() == 0) {
        return true;
    }

    // テクスチャが、いま束縛中の描き込み先のどれかと同じ資源かを調べるラムダ。
    const auto overlapsOutput = [&](ResourceHandle<TextureTag> handle) {
        const auto* textureBase = resources.Get(handle);
        if (!textureBase) {
            return false;
        }
        const auto* input = static_cast<const DX12Texture*>(textureBase)->GetResource();
        for (uint32_t index = 0; index < m_targetState.GetColorAttachmentCount(); ++index) {
            if (input == m_targetState.ResolveColorAttachment(index, &resources)->GetColorResource(
                m_targetState.GetColorAttachments()[index].colorIndex)) {
                return true;
            }
        }
        return false;
    };
    if (std::any_of(call.textures.begin(), call.textures.end(), overlapsOutput)
        || std::any_of(call.indirectReadTextures.begin(), call.indirectReadTextures.end(), overlapsOutput)) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: color attachment cannot be shader-readable in the same draw");
        return false;
    }
    return true;
}


} // namespace fbzz::renderer
