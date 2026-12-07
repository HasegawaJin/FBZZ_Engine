/// @file    DX12RendererDraw.cpp
/// @brief   DirectX 12 の描画器の描画命令の検証・束縛・記録 (IRenderContext::Submit)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include "DX12Renderer.hpp"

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
#include <Graphics/Renderer/Resources/BindlessIndices.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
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
constexpr uint32_t PIX_CUBE_CAPTURE_COLOR = 0xff65b891u;
/// @brief スロット順に SRV の読み取り遷移を積む。走査を統合する経路では同時に添字も記録する。
/// @tparam NativeResource ハンドルに対応する DirectX 12 の資源型。
/// @tparam GATHER_INDICES 遷移と同じ走査で b14 の添字を集める場合は true。
/// @param[in] handles 連続したスロットに束縛する資源のハンドル。
/// @param[in,out] resources ハンドルを解決し、必要に応じて SRV の添字を取得する管理元。
/// @param[in,out] stateTracker 読み取りへの状態遷移を積む追跡表。
/// @param[in] shaderReadState シェーダーステージに応じた SRV 用の状態。
/// @param[in] firstSlot handles の先頭が対応する b14 のピクセル用添字スロット。
/// @param[in,out] indices 描画用の b14。対象資源から取得した添字で対応スロットを更新する。
template<class NativeResource, bool GATHER_INDICES>
void PrepareDrawPixelBindings(const auto& handles, ResourceManager& resources, DX12StateTracker& stateTracker,
    D3D12_RESOURCE_STATES shaderReadState, uint32_t firstSlot, BindlessIndicesConstants& indices)
{
    for (uint32_t index = 0; index < handles.size(); ++index) {
        const auto handle = handles[index];
        if (GATHER_INDICES && !handle.IsValid()) {
            continue;
        }
        auto* resource = resources.Get(handle);
        if (!resource) {
            continue;
        }

        stateTracker.QueueTransition(static_cast<NativeResource*>(resource)->GetResource(), shaderReadState);
        if constexpr (GATHER_INDICES) {
            indices.pixel[firstSlot + index] = resource->GetBindlessIndex();
        }
    }
}
template<bool GATHER_INDICES>
void PrepareDrawPixelReads(const DrawCall& call, ResourceManager& resources, DX12StateTracker& stateTracker,
                           D3D12_RESOURCE_STATES shaderReadState, BindlessIndicesConstants& indices)
{
    PrepareDrawPixelBindings<DX12Texture, GATHER_INDICES>(call.textures, resources, stateTracker,
        shaderReadState, /*firstSlot=*/0, indices);

    // シェーダーが添字を別途受け取るテクスチャは、読み取りに必要な状態だけを準備する。
    for (const auto handle : call.indirectReadTextures) {
        if (auto* texture = resources.Get(handle)) {
            stateTracker.QueueTransition(static_cast<DX12Texture*>(texture)->GetResource(), shaderReadState);
        }
    }

    // ライト一覧などの構造化バッファは、直前に Compute の UAV として使われたことがある。
    PrepareDrawPixelBindings<DX12StructuredBuffer, GATHER_INDICES>(call.psBuffers, resources, stateTracker,
        shaderReadState, kPsBufferBaseSlot, indices);
    PrepareDrawPixelBindings<DX12StructuredBuffer, GATHER_INDICES>(call.auxiliaryPsBuffers, resources, stateTracker,
        shaderReadState, kAuxiliaryPsBufferBaseSlot, indices);
}
void CollectDrawPixelIndices(const DrawCall& call, ResourceManager& resources, BindlessIndicesConstants& indices)
{
    for (uint32_t slot = 0; slot < call.textures.size(); ++slot) {
        if (auto* texture = resources.Get(call.textures[slot])) {
            indices.pixel[slot] = texture->GetBindlessIndex();
        }
    }
    for (uint32_t index = 0; index < call.psBuffers.size(); ++index) {
        if (auto* buffer = resources.Get(call.psBuffers[index])) {
            indices.pixel[kPsBufferBaseSlot + index] = buffer->GetBindlessIndex();
        }
    }
    for (uint32_t index = 0; index < call.auxiliaryPsBuffers.size(); ++index) {
        if (auto* buffer = resources.Get(call.auxiliaryPsBuffers[index])) {
            indices.pixel[kAuxiliaryPsBufferBaseSlot + index] = buffer->GetBindlessIndex();
        }
    }
}
/// @brief 間接描画の補助引数が、間接引数バッファと命令種別に対応しているか確認する。
/// @param[in] call 間接引数のハンドル、バイトオフセット、命令数、インスタンス補正を含む描画要求。
/// @param[in] meshDispatch メッシュシェーダーを起動する場合は true。インスタンス補正はインデックス付き描画専用。
/// @return 指定された補助引数を使えるか、既定値のままであれば true。
bool ValidateDrawIndirectParameters(const DrawCall& call, bool meshDispatch)
{
    const bool hasIndirectArguments = call.indirectArguments.IsValid();
    const bool hasIndirectRange = call.indirectArgumentOffset != 0 || call.indirectCommandCount != 1;
    if (!hasIndirectArguments && hasIndirectRange) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: indirect argument offset/count set without indirectArguments");
        return false;
    }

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

struct DX12Renderer::PreparedDraw {
    const prepared_skinning_detail::NativeWork* work = nullptr; ///< チケットが保持する変形結果への借用参照。
    ID3D12Resource* resource = nullptr; ///< 選択した行の変形済み頂点を格納する GPU 資源。
    uint32_t row = 0; ///< チケット内の変形済み出力の行番号。

    /// @brief 頂点・メッシュ段の raw SRV に同じ変形結果を使うか調べる。
    /// @param[in] handle 描画が raw SRV として指定した頂点バッファ。
    bool UsesRawOutput(ResourceHandle<BufferTag> handle) const
    {
        return work && row < work->writes.size() && handle == work->writes[row].output;
    }
};

void DX12Renderer::Submit(const DrawCall& call, ResourceManager& resources)
{
    (void)TrySubmitDraw(call, resources);
}

bool DX12Renderer::TrySubmitDraw(const DrawCall& call, ResourceManager& resources)
{
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return false;
    }

    PreparedDraw skinning;
    if (!ResolvePreparedDraw(call, skinning)) {
        return false;
    }

    auto* shader = static_cast<DX12Shader*>(resources.Get(call.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(call.pipelineState));
    if (!shader || !state) {
        if (!m_reportedMissingDrawResource) {
            FBZZ_LOG_WARN("DX12Renderer::Submit: 描画リソース不足 "
                          "(shader=%u:%u valid=%d, pso=%u:%u valid=%d)",
                          call.shader.id, call.shader.gen, shader != nullptr,
                          call.pipelineState.id, call.pipelineState.gen, state != nullptr);
            m_reportedMissingDrawResource = true;
        }
        return false;
    }

    // 描画命令を変える条件と、リソースの競合を記録前に確認する。
    const bool meshDispatch = call.meshGroupCountX > 0;
    if (!ValidateDrawTopology(call, *shader)) {
        return false;
    }
    if (!ValidateDrawReads(call, resources, skinning, meshDispatch)) {
        return false;
    }
    ID3D12CommandSignature* indirectSignature = nullptr;
    if (call.indirectArguments.IsValid()) {
        indirectSignature = ResolveIndirectSignature(call, meshDispatch);
        if (!ValidateIndirectDraw(call, resources, meshDispatch, indirectSignature)) {
            return false;
        }
    }
    if (m_recording.IsRenderTargetLost(&resources)) {
        m_recording.ReportLostRenderTarget("Submit");
        return false;
    }
    const auto* currentTarget = m_recording.ResolveRenderTarget(&resources);
    if (!ValidateDrawColorReads(call, resources)) {
        return false;
    }

    // 描画先の形式に合う PSO と、要求されたコマンドを記録できるリストを選ぶ。
    auto* pipeline = m_pipelines.ResolveDraw(call, *shader, *state, currentTarget, m_recording.GetColorAttachmentCount());
    if (!pipeline) {
        return false;
    }
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: graphics command list is unavailable");
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList6> meshCommands;
    const bool needsDirectMeshList = meshDispatch && !indirectSignature;
    if (needsDirectMeshList && FAILED(commands->QueryInterface(IID_PPV_ARGS(&meshCommands)))) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: Mesh Shader command list interface is unavailable");
        return false;
    }

    // メインビュー外の Probe・Sky キャプチャも、PIX から面とシェーダーを追えるようにする。
    const auto boundTarget = m_recording.GetRenderTargetHandle();
    const std::string cubeEventName = m_recording.HasCubeFace()
        ? "CubeCapture target=" + std::to_string(boundTarget.id)
            + ":" + std::to_string(boundTarget.gen)
            + " face=" + std::to_string(m_recording.GetCubeFace())
            + " mip=" + std::to_string(m_recording.GetCubeMip()) + " shader=" + shader->GetPath()
        : std::string{};
    DX12ScopedPixEvent cubeEvent(m_context.GetFrameSync(), cubeEventName.empty() ? nullptr : commands,
                                 cubeEventName, PIX_CUBE_CAPTURE_COLOR);

    // 定数・添字・頂点入力がそろった要求から、GPU が実行する描画命令を記録する。
    if (!PrepareDrawBindings(*commands, *pipeline, call, resources, skinning, *shader, meshDispatch)) {
        ++m_rejectedDrawPreparations;
        return false;
    }

    const bool recorded = RecordDraw(*commands, meshCommands.Get(), indirectSignature, call, resources, skinning,
                                     currentTarget == nullptr);
    if (recorded) {
        ++m_recordedDraws;
    }
    return recorded;
}

bool DX12Renderer::PrepareDrawBindings(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
    const DrawCall& call, ResourceManager& resources, const PreparedDraw& skinning,
    const DX12Shader& shader, bool meshDispatch)
{
    BindDrawPipeline(commands, pipeline);
    if (!BindDrawConstants(commands, call, resources)) {
        return false;
    }
    if (!BindDrawResources(commands, call, resources, skinning, meshDispatch)) {
        // 添字を束縛できなくても、そこまでに積んだ遷移を同じコマンドリストで確定する。
        m_stateTracker.FlushBarriers(&commands);
        return false;
    }

    // 頂点・メッシュシェーダーが参照する資源の遷移を、描画命令より先に記録する。
    QueueDrawVertexReads(call, resources, skinning);
    m_stateTracker.FlushBarriers(&commands);
    if (meshDispatch) {
        return true;
    }

    // 通常描画は入力アセンブラーで頂点とインデックスを読む。
    if (!BindDrawInputAssembler(commands, call, resources, skinning)) {
        return false;
    }
    WarnDrawVertexStride(call, resources, shader, skinning);
    return true;
}

bool DX12Renderer::ResolvePreparedDraw(const DrawCall& call, PreparedDraw& skinning) const
{
    // スキニング済み出力は同じデバイスの有効な行だけを描画に使う。
    if (!call.preparedSkinning) {
        return true;
    }
    const auto& work = prepared_skinning_detail::TicketFactory::Native(*call.preparedSkinning);
    const auto row = call.preparedSkinningRow;
    const auto* resource = static_cast<const ID3D12Resource*>(work.OutputResource(row));
    if (!resource || work.DeviceIdentity() != m_context.GetDevice()) {
        return false;
    }
    skinning = {&work, const_cast<ID3D12Resource*>(resource), row};
    return true;
}

bool DX12Renderer::RecordDraw(ID3D12GraphicsCommandList& commands, ID3D12GraphicsCommandList6* meshCommands,
                              ID3D12CommandSignature* indirectSignature, const DrawCall& call,
                              ResourceManager& resources, const PreparedDraw& skinning, bool usesBackBuffer)
{
    // 間接描画と通常描画で共用する b15 の初期値をそろえる。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/IndirectDrawing.md State leakage.
    commands.SetGraphicsRoot32BitConstant(kIndirectInstanceOffsetRootParam, 0, 0);
    if (skinning.work && !call.preparedSkinning->IsWriteCurrent(skinning.row)) {
        return false;
    }
    if (usesBackBuffer) {
        m_context.GetFrameSync().MarkBackBufferWritten();
    }

    // GPU 引数、直接 Mesh dispatch、通常の IA 描画の順に記録経路を選ぶ。
    if (indirectSignature) {
        auto* argumentBuffer = static_cast<DX12StructuredBuffer*>(resources.Get(call.indirectArguments));
        // 引数の解決を挟むため、間接命令を積む直前にも変形済み出力の版を照合する。
        if (skinning.work && !call.preparedSkinning->IsWriteCurrent(skinning.row)) {
            return false;
        }
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-executeindirect ExecuteIndirect argument buffer state and range.
        commands.ExecuteIndirect(indirectSignature, call.indirectCommandCount, argumentBuffer->GetResource(),
                                  call.indirectArgumentOffset, nullptr, 0);
        return true;
    }
    if (meshCommands) {
        meshCommands->DispatchMesh(call.meshGroupCountX, call.meshGroupCountY, call.meshGroupCountZ);
        return true;
    }

    const uint32_t instanceCount = call.instanceCount == 0 ? 1 : call.instanceCount;
    if (call.indexCount > 0) {
        commands.DrawIndexedInstanced(call.indexCount, instanceCount, call.startIndex,
                                       static_cast<INT>(call.baseVertex), 0);
        return true;
    }
    if (call.vertexCount > 0) {
        commands.DrawInstanced(call.vertexCount, instanceCount, 0, 0);
        return true;
    }
    return false;
}

bool DX12Renderer::ValidateDrawTopology(const DrawCall& call, const DX12Shader& shader) const
{
    const bool meshDispatch = call.meshGroupCountX > 0;
    if (meshDispatch != shader.IsMeshShader()) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: shader stage and meshGroupCountX disagree (shader=%s)",
                       shader.GetPath().c_str());
        return false;
    }

    if (!ValidateDrawIndirectParameters(call, meshDispatch)) {
        return false;
    }

    // メッシュシェーダーの経路ではリスト形式に加え、IA の束縛とワークグループの制限を確認する。
    const bool isListTopology = call.topology == PrimitiveTopology::TRIANGLE_LIST
        || call.topology == PrimitiveTopology::LINE_LIST;
    if (meshDispatch) {
        return ValidateMeshDispatch(call, isListTopology);
    }

    // IA の経路では、メッシュ用の Y・Z 指定や間接描画のストリップ指定を拒否する。
    const bool hasAdditionalMeshGroups = call.meshGroupCountY != 0 || call.meshGroupCountZ != 0;
    if (hasAdditionalMeshGroups) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: mesh group Y/Z set without a mesh dispatch");
        return false;
    }
    const bool isDirectTriangleStrip = call.topology == PrimitiveTopology::TRIANGLE_STRIP
        && !call.indirectArguments.IsValid();
    if (isListTopology || isDirectTriangleStrip) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Renderer::Submit: invalid primitive topology for draw");
    return false;
}

bool DX12Renderer::ValidateMeshDispatch(const DrawCall& call, bool isListTopology) const
{
    const bool hasInputAssemblerBuffers = call.vertexBuffer.IsValid() || call.indexBuffer.IsValid();
    if (!m_context.SupportsMeshShaders() || !isListTopology || hasInputAssemblerBuffers) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: unsupported mesh shader capability, topology or IA binding");
        return false;
    }
    if (call.indirectArguments.IsValid()) {
        return true;
    }

    const auto fitsAxis = [](uint32_t groupCount) {
        return groupCount > 0 && groupCount <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    };
    if (!fitsAxis(call.meshGroupCountX) || !fitsAxis(call.meshGroupCountY) || !fitsAxis(call.meshGroupCountZ)) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: direct mesh group counts exceed D3D12 limits");
        return false;
    }
    constexpr uint64_t MAX_MESH_GROUPS_PER_DISPATCH = 1u << 22u;
    const uint64_t totalGroups = static_cast<uint64_t>(call.meshGroupCountX) * call.meshGroupCountY * call.meshGroupCountZ;
    if (totalGroups > MAX_MESH_GROUPS_PER_DISPATCH) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: direct mesh group count product exceeds D3D12 limits");
        return false;
    }
    return true;
}

bool DX12Renderer::ValidateDrawReads(const DrawCall& call, ResourceManager& resources,
                                     const PreparedDraw& skinning, bool meshDispatch) const
{
    // raw SRV を指定したスロットだけ照合する。準備済み出力はチケット側が記述子を保持する。
    constexpr uint32_t FIRST_RAW_VERTEX_REGISTER = 14;
    for (uint32_t slot = 0; slot < call.vsRawBuffers.size(); ++slot) {
        const auto rawHandle = call.vsRawBuffers[slot];
        if (!rawHandle.IsValid()) {
            continue;
        }
        if (call.vsBuffers[slot].IsValid()) {
            FBZZ_LOG_ERROR("DX12Renderer::Submit: raw and structured VS buffer conflict at t%u",
                           FIRST_RAW_VERTEX_REGISTER + slot);
            return false;
        }
        if (skinning.UsesRawOutput(rawHandle)) {
            continue;
        }
        const auto* rawBuffer = resources.Get(rawHandle);
        if (!rawBuffer || rawBuffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
            FBZZ_LOG_ERROR("DX12Renderer::Submit: invalid or unreadable raw VS/MS buffer at t%u",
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
        if (!m_context.SupportsBindless() || !buffer || buffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
            FBZZ_LOG_ERROR("DX12Renderer::Submit: stale or unreadable indirect vertex buffer");
            return false;
        }
    }
    return true;
}

ID3D12CommandSignature* DX12Renderer::ResolveIndirectSignature(const DrawCall& call, bool meshDispatch) const
{
    if (meshDispatch) {
        return m_context.GetDispatchMeshCommandSignature();
    }
    if (call.indirectInstanceOffset) {
        return m_pipelines.GetCache().GetIndexedInstanceOffsetCommandSignature();
    }
    return m_context.GetDrawIndexedCommandSignature();
}

bool DX12Renderer::ValidateIndirectDraw(const DrawCall& call, ResourceManager& resources, bool meshDispatch,
                                        const ID3D12CommandSignature* signature) const
{
    // GPU への間接命令に必要なキュー側の対応と、引数バッファの基本指定を確認する。
    const bool hasRequiredCapability = meshDispatch ? m_context.SupportsMeshShaders() : call.indexBuffer.IsValid();
    const bool hasAlignedOffset = call.indirectArgumentOffset % alignof(uint32_t) == 0;
    const bool hasExecutableRange = call.indirectCommandCount != 0 && hasAlignedOffset;
    const bool canExecuteSignature = signature && hasRequiredCapability;
    if (!hasExecutableRange || !canExecuteSignature) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: invalid indirect command count/alignment/capability/binding");
        return false;
    }
    const auto* argumentBuffer = static_cast<const DX12StructuredBuffer*>(resources.Get(call.indirectArguments));
    if (!argumentBuffer) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: stale indirect argument buffer handle");
        return false;
    }

    // インスタンス補正付きのインデックス描画は、標準の引数にルート定数一つを含む。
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
    const auto arguments = call.indirectArguments;
    const bool alsoReadsArgumentsAsSrv = call.instanceBuffer == arguments
        || ContainsBinding(call.vsBuffers, arguments)
        || ContainsBinding(call.psBuffers, arguments)
        || ContainsBinding(call.auxiliaryPsBuffers, arguments);
    if (alsoReadsArgumentsAsSrv) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: indirect argument buffer cannot be shader-readable in the same draw");
        return false;
    }
    if (meshDispatch) {
        return true;
    }

    const auto* indexBuffer = static_cast<const DX12Buffer*>(resources.Get(call.indexBuffer));
    if (indexBuffer && indexBuffer->GetKind() == DX12Buffer::Kind::Index) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Renderer::Submit: DRAW_INDEXED indirect draw requires a valid index buffer");
    return false;
}

bool DX12Renderer::ValidateDrawColorReads(const DrawCall& call, ResourceManager& resources) const
{
    if (m_recording.GetColorAttachmentCount() == 0) {
        return true;
    }

    const auto overlapsOutput = [&](ResourceHandle<TextureTag> handle) {
        const auto* textureBase = resources.Get(handle);
        if (!textureBase) {
            return false;
        }
        const auto* input = static_cast<const DX12Texture*>(textureBase)->GetResource();
        for (uint32_t index = 0; index < m_recording.GetColorAttachmentCount(); ++index) {
            if (input == m_recording.ResolveColorAttachment(index, &resources)->GetColorResource(
                m_recording.GetColorAttachments()[index].colorIndex)) {
                return true;
            }
        }
        return false;
    };
    if (std::any_of(call.textures.begin(), call.textures.end(), overlapsOutput)
        || std::any_of(call.indirectReadTextures.begin(), call.indirectReadTextures.end(), overlapsOutput)) {
        FBZZ_LOG_ERROR("DX12Renderer::Submit: color attachment cannot be shader-readable in the same draw");
        return false;
    }
    return true;
}

void DX12Renderer::BindDrawPipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline)
{
    // 共有コマンドリストへ他所 (ImGui / IblBaker) が記録していたら状態キャッシュを捨てる。
    m_recording.SyncExternalPipelineGeneration(m_context.GetFrameSync().GetPipelineStateGeneration());

    ID3D12RootSignature* rootSignature = m_pipelines.GetCache().GetRootSignature();
    const bool signatureChanged = m_recording.NeedsGraphicsRootSignature(rootSignature);
    if (signatureChanged) {
        m_recording.InvalidateRootBindings();
    }
    // 直接索引するルートシグネチャは、先に CBV/SRV/UAV ヒープを束縛する必要がある。
    if (ID3D12DescriptorHeap* srvHeap = m_context.GetDescriptors().GetResourceSrvHeap();
        m_recording.NeedsDescriptorHeap(srvHeap))
    {
        ID3D12DescriptorHeap* heaps[] = {srvHeap};
        commands.SetDescriptorHeaps(1, heaps);
        m_recording.NoteDescriptorHeap(srvHeap);
    }

    // ルートシグネチャは変化したときだけ設定する。SetGraphicsRootSignature は全ルート引数を
    // 無効化する契約のため、毎 Draw 呼ぶと直後の root CBV 差分キャッシュの前提が崩れる。
    if (signatureChanged) {
        // 順序に注意: 無効化はルート引数のキャッシュを捨てると同時に直前値も nullptr へ戻すため、
        // 先に無効化してから「今設定した」ことを記録する。
        commands.SetGraphicsRootSignature(rootSignature);
        m_recording.NoteGraphicsRootSignature(rootSignature);
    }
    if (m_recording.NeedsPipelineState(&pipeline)) {
        commands.SetPipelineState(&pipeline);
        commands.OMSetStencilRef(0);
        m_recording.NotePipelineState(&pipeline);
    }
}

bool DX12Renderer::BindDrawResources(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                     ResourceManager& resources, const PreparedDraw& skinning, bool meshDispatch)
{
    // 同じ添字でも Compute の書き込みで資源状態は変わるため、Draw ごとに遷移を確認する。
    // Mesh Shader が読むテクスチャは、ピクセル段とメッシュ段の両方で読める状態にする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states D3D12 shader-resource states.
    const D3D12_RESOURCE_STATES graphicsShaderResourceState = meshDispatch
        ? D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE
        : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    BindlessIndicesConstants indices;
    indices.Reset();
    std::chrono::steady_clock::time_point diagnosticBegin;
    if (m_bindingDiagnostics) {
        diagnosticBegin = std::chrono::steady_clock::now();
        if (m_bindingDraws == 0) {
            m_bindingResourceOwner = resources.GetInstanceId();
            m_bindingResourceFrame = resources.Lifetime().FrameStamp();
        } else if (m_bindingResourceOwner != resources.GetInstanceId() || m_bindingResourceFrame != resources.Lifetime().FrameStamp()) {
            m_bindingResourceCoherent = false;
        }
        ++m_bindingDraws;
    }

    // 遷移と添字取得をまとめる設定でも、間接参照は状態だけを追跡する。
    if (m_bindingFusionEnabled) {
        PrepareDrawPixelReads<true>(call, resources, m_stateTracker, graphicsShaderResourceState, indices);
    } else {
        PrepareDrawPixelReads<false>(call, resources, m_stateTracker, graphicsShaderResourceState, indices);
        CollectDrawPixelIndices(call, resources, indices);
    }
    CollectDrawVertexIndices(call, resources, skinning, indices);
    const bool bound = BindDrawBindingIndices(commands, indices);

    if (m_bindingDiagnostics) {
        m_bindingSectionMs += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - diagnosticBegin).count();
    }
    return bound;
}

void DX12Renderer::CollectDrawVertexIndices(const DrawCall& call, ResourceManager& resources,
                                             const PreparedDraw& skinning, BindlessIndicesConstants& indices)
{
    if (auto* instanceBase = resources.Get(call.instanceBuffer)) {
        indices.vertex[vsSlot::INSTANCE] = instanceBase->GetBindlessIndex();
    }
    if (auto* selection = resources.Get(call.meshletSelection)) {
        indices.vertex[vsSlot::MESHLET_SELECTION] = selection->GetBindlessIndex();
    }
    for (uint32_t i = 0; i < call.vsBuffers.size(); ++i) {
        if (auto* bufferBase = resources.Get(call.vsBuffers[i])) {
            indices.vertex[vsSlot::BUFFER0 + i] = bufferBase->GetBindlessIndex();
        }
        if (skinning.UsesRawOutput(call.vsRawBuffers[i])) {
            indices.vertex[vsSlot::BUFFER0 + i] = skinning.work->OutputSrv(skinning.row);
        }
        else if (auto* bufferBase = resources.Get(call.vsRawBuffers[i])) {
            indices.vertex[vsSlot::BUFFER0 + i] = bufferBase->GetBindlessSrvIndex();
        }
    }
}

bool DX12Renderer::BindDrawBindingIndices(ID3D12GraphicsCommandList& commands,
                                             const BindlessIndicesConstants& indices)
{
    if (m_recording.GetInvalidBindlessAddress() != 0 && indices.IsEmpty()) {
        commands.SetGraphicsRootConstantBufferView(kBindlessIndicesRootParam, m_recording.GetInvalidBindlessAddress());
        if (m_bindingDiagnostics) {
            ++m_emptyBindingReuses;
        }
        return true;
    }

    const auto block = m_uploadArena.Allocate(
        sizeof(BindlessIndicesConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (block) {
        if (m_bindingDiagnostics) {
            ++m_bindingUploads;
        }
        std::memcpy(block.cpu, &indices, sizeof(indices));
        commands.SetGraphicsRootConstantBufferView(kBindlessIndicesRootParam, block.gpu);
        return true;
    }

    if (m_bindingDiagnostics) {
        ++m_bindingFailures;
    }
    return false;
}

void DX12Renderer::QueueDrawVertexReads(const DrawCall& call, ResourceManager& resources,
                                        const PreparedDraw& skinning)
{
    // 状態遷移は bindless でも必ず要る。添字が同じでも、間に挟まった別パス
    // (Compute の UAV 書き込み等) でリソースの状態は変わっている。
    if (auto* instanceBase = resources.Get(call.instanceBuffer)) {
        m_stateTracker.QueueTransition(
            static_cast<DX12StructuredBuffer*>(instanceBase)->GetResource(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    for (const auto& handle : call.vsBuffers) {
        if (auto* bufferBase = resources.Get(handle)) {
            m_stateTracker.QueueTransition(
                static_cast<DX12StructuredBuffer*>(bufferBase)->GetResource(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    }
    for (const auto handle : call.vsRawBuffers) {
        if (skinning.UsesRawOutput(handle)) {
            m_stateTracker.QueueTransition(skinning.resource,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_context.GetFrameSync().RetainPreparedSkinning(call.preparedSkinning);
            continue;
        }
        if (auto* bufferBase = resources.Get(handle)) {
            auto* buffer = static_cast<DX12Buffer*>(bufferBase);
            // アップロードヒープのスナップショットは GENERIC_READ のまま読める。GPU が書いた DEFAULT ヒープの資源は SRV へ明示的に遷移させる。
            if (buffer->IsGpuWritable()) {
                m_stateTracker.QueueTransition(buffer->GetSrvResource(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        }
    }
    for (const auto handle : call.indirectReadBuffers) {
        auto* buffer = static_cast<DX12Buffer*>(resources.Get(handle));
        if (buffer->IsGpuWritable()) {
            m_stateTracker.QueueTransition(buffer->GetSrvResource(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    }
    if (auto* selection = resources.Get(call.meshletSelection)) {
        m_stateTracker.QueueTransition(static_cast<DX12StructuredBuffer*>(selection)->GetResource(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    for (const auto handle : call.meshletPages) {
        m_stateTracker.QueueTransition(static_cast<DX12StructuredBuffer*>(resources.Get(handle))->GetResource(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    if (auto* argumentBase = resources.Get(call.indirectArguments)) {
        m_stateTracker.QueueTransition(
            static_cast<DX12StructuredBuffer*>(argumentBase)->GetResource(),
            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }
}

bool DX12Renderer::BindDrawInputAssembler(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                          ResourceManager& resources, const PreparedDraw& skinning)
{
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    if (call.topology == PrimitiveTopology::LINE_LIST) {
        topology = D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    }
    if (call.topology == PrimitiveTopology::TRIANGLE_STRIP) {
        topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    }
    commands.IASetPrimitiveTopology(topology);

    // スキニング済みの場合はチケットの頂点を使う。通常の描画は DrawCall の頂点バッファを使う。
    if (skinning.work) {
        const bool readsVerticesAsRaw = std::any_of(call.vsRawBuffers.begin(), call.vsRawBuffers.end(),
            [&](ResourceHandle<BufferTag> handle) { return skinning.UsesRawOutput(handle); });
        auto vertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        if (readsVerticesAsRaw) {
            vertexState |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        m_stateTracker.Transition(&commands, skinning.resource, vertexState);
        const D3D12_VERTEX_BUFFER_VIEW view{
            skinning.work->OutputAddress(skinning.row), skinning.work->OutputBytes(skinning.row), sizeof(Vertex)};
        if (view.BufferLocation == 0) {
            return false;
        }
        m_context.GetFrameSync().RetainPreparedSkinning(call.preparedSkinning);
        commands.IASetVertexBuffers(0, 1, &view);
    } else if (auto* vertexBase = resources.Get(call.vertexBuffer)) {
        auto* vertexBuffer = static_cast<DX12Buffer*>(vertexBase);
        // Compute が書いた頂点を IA が読める状態へ移す。
        if (vertexBuffer->IsGpuWritable()) {
            m_stateTracker.Transition(&commands, vertexBuffer->GetResource(),
                                      D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        }
        const auto view = vertexBuffer->GetVertexView(m_uploadArena);
        if (view.BufferLocation == 0) {
            return false;
        }
        commands.IASetVertexBuffers(0, 1, &view);
    }

    if (auto* indexBase = resources.Get(call.indexBuffer)) {
        const auto view = static_cast<DX12Buffer*>(indexBase)->GetIndexView(m_uploadArena);
        if (view.BufferLocation == 0) {
            return false;
        }
        commands.IASetIndexBuffer(&view);
    }
    return true;
}

bool DX12Renderer::BindDrawConstants(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                     ResourceManager& resources)
{
    // b0〜b13 を差分で束縛する (未指定スロットは null CBV で埋める契約は従来どおり)。
    // 毎 Draw 全スロット設定すると最大 28 回のルート設定が出るため、直前の GPU VA を
    // スロットごとに記憶し変化分だけ設定する。
    for (uint32_t slot = 0; slot < call.constantBuffers.size(); ++slot) {
        const auto address = ResolveConstantAddress(call.constantBuffers[slot], resources);
        if (address == 0) {
            if (m_bindingDiagnostics && m_rejectedDrawPreparations == 0) {
                const auto handle = call.constantBuffers[slot];
                const auto* shader = resources.Get(call.shader);
                FBZZ_LOG_WARN("DX12 Upload: draw constant b%u unavailable (handle=%u:%u shader=%s)",
                    slot, handle.id, handle.gen, shader ? shader->GetPath().c_str() : "");
            }
            return false;
        }
        if (!m_recording.NeedsRootCbv(slot, address)) {
            continue;
        }
        commands.SetGraphicsRootConstantBufferView(slot, address);
        m_recording.NoteRootCbv(slot, address);
    }
    m_recording.NoteRootCbvsComplete();
    return true;
}

D3D12_GPU_VIRTUAL_ADDRESS DX12Renderer::ResolveConstantAddress(ResourceHandle<ConstantBufferTag> handle,
                                                              ResourceManager& resources) const
{
    if (!handle.IsValid()) {
        return m_recording.GetNullConstantAddress();
    }
    auto* buffer = resources.Get(handle);
    if (!buffer) {
        return 0;
    }
    return static_cast<DX12ConstantBuffer*>(buffer)->PrepareForSubmit();
}

void DX12Renderer::WarnDrawVertexStride(const DrawCall& call, ResourceManager& resources,
                                        const DX12Shader& shader, const PreparedDraw& skinning)
{
    // レイアウトが要求するサイズが実頂点を超えた場合だけ警告する。
    // POSITION のみ読むシェーダーなど、実頂点の一部を読む場合は成立する。
    uint32_t actualStride = 0;
    if (skinning.work) {
        actualStride = sizeof(Vertex);
    } else if (const auto* vertex = resources.Get(call.vertexBuffer)) {
        actualStride = static_cast<const DX12Buffer*>(vertex)->GetStride();
    }
    const uint32_t reflectedStride = shader.GetReflectedStride();
    if (actualStride == 0 || reflectedStride <= actualStride) {
        return;
    }
    if (m_strideWarned.insert(&shader).second) {
        FBZZ_LOG_WARN("[DX12] 頂点ストライド不一致! shader=%s vb=%uB reflected=%uB "
                      "(入力レイアウトのオフセットが頂点境界をまたぎジオメトリが壊れます)",
                      shader.GetPath().c_str(), actualStride, reflectedStride);
    }
}

bool DX12Renderer::RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target,
                                      ResourceManager& resources)
{
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return false;
    }
    auto* previewTarget = static_cast<DX12RenderTarget*>(resources.Get(target));
    auto* previewShader = static_cast<DX12Shader*>(resources.Get(call.shader));
    auto* previewState = static_cast<DX12PipelineState*>(resources.Get(call.pipelineState));
    if (!previewTarget || !previewShader || !previewState) {
        return false;
    }
    if (!m_pipelines.GetCache().GetOrCreate(*previewShader, previewState->GetDesc(), call.topology,
                               previewTarget->GetColorFormat(), previewTarget->GetColorCount(),
                               previewTarget->IsReversedZ(), previewTarget->HasStencil())) {
        return false;
    }
    const auto previous = m_recording.GetRenderTargetHandle();
    const auto previousOwner = m_recording.GetRenderTargetOwner();
    const auto previousColors = m_recording.GetColorAttachments();
    const auto previousColorCount = m_recording.GetColorAttachmentCount();
    const auto viewport = m_recording.GetViewport();
    const auto scissor = m_recording.GetScissor();
    const bool cube = m_recording.HasCubeFace();
    const uint32_t face = m_recording.GetCubeFace();
    const uint32_t mip = m_recording.GetCubeMip();

    SetRenderTarget(target, resources);
    const bool submitted = TrySubmitDraw(call, resources);
    // キューブ RT は通常添付の RTV を持たない。プレビューを外してから面として戻す。
    auto* previousResources = ResourceLifetime::FindOwner(previousOwner);
    if (!previousResources) {
        SetRenderTarget({}, resources);
    } else if (previousColorCount != 0) {
        if (!SetRenderTargetColors(std::span{previousColors.data(), previousColorCount}, *previousResources)) {
            SetRenderTarget({}, *previousResources);
        }
    } else if (cube) {
        SetRenderTarget({}, *previousResources);
        SetRenderTargetFace(previous, face, mip, *previousResources);
    } else {
        SetRenderTarget(previous, *previousResources);
    }
    m_recording.RestoreRasterRegion(viewport, scissor);
    m_recording.ApplyRasterRegion(*m_context.GetFrameSync().GetCommandList());
    return submitted;
}

} // namespace fbzz::renderer
