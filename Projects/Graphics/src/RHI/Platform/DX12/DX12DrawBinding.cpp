/// @file    DX12DrawBinding.cpp
/// @brief   DirectX 12 の描画命令の束縛 (PSO・定数・bindless 添字・頂点入力) と、読み取り資源の遷移の予約。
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
    // 連続するスロットの資源を 1 つずつ調べて、読める状態への切り替えを予約する。
    // 状態の切り替え (リソースバリア) は、前の用途の作業が終わってから次の用途を始める、という GPU への約束。
    // bindless では添字が変わらなくても、間に挟まった別パスで状態が変わるため、描画のたびに確認が要る。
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
    // ピクセルシェーダーが読むテクスチャ (スロット 0 から) の読み取り遷移と、必要なら添字の収集を行う。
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
    // ピクセルシェーダーが読むテクスチャとバッファの bindless 添字を b14 (添字を渡す定数バッファ) へ集める。遷移は行わない。
    // bindless 添字はディスクリプターヒープ内の位置で、シェーダーはこの番号で資源を直接引く。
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
} // namespace

void DX12DrawRecorder::BindDrawPipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline)
{
    // ルートシグネチャ・ディスクリプターヒープ・PSO を、変わったときだけコマンドリストへ設定する。
    // GPU への設定命令は少ないほど軽いので、直前の設定を覚えておいて重複を省く。
    // 共有コマンドリストへ他所 (ImGui / IblBaker) が記録していたら状態キャッシュを捨てる。
    // ImGui など別の担当が同じコマンドリストへ状態を設定していたら、覚えている設定は信用できないので捨てる。
    m_rootBindings.SyncExternalPipelineGeneration(m_context.GetFrameSync().GetPipelineStateGeneration());

    // ルートシグネチャは、シェーダーへ渡す引数 (定数・テクスチャ) の並びを GPU に教える表。
    ID3D12RootSignature* rootSignature = m_pipelines.GetCache().GetRootSignature();
    const bool signatureChanged = m_rootBindings.NeedsGraphicsRootSignature(rootSignature);
    if (signatureChanged) {
        m_rootBindings.Invalidate();
    }
    // 直接索引するルートシグネチャは、先に CBV/SRV/UAV ヒープを束縛する必要がある。
    if (ID3D12DescriptorHeap* srvHeap = m_context.GetDescriptors().GetResourceSrvHeap();
        m_rootBindings.NeedsDescriptorHeap(srvHeap)) {
        ID3D12DescriptorHeap* heaps[] = {srvHeap};
        commands.SetDescriptorHeaps(1, heaps);
        m_rootBindings.NoteDescriptorHeap(srvHeap);
    }

    // ルートシグネチャは変化したときだけ設定する。SetGraphicsRootSignature は全ルート引数を
    // 無効化する契約のため、毎 Draw 呼ぶと直後の root CBV 差分キャッシュの前提が崩れる。
    if (signatureChanged) {
        // 順序に注意: 無効化はルート引数のキャッシュを捨てると同時に直前値も nullptr へ戻すため、
        // 先に無効化してから「今設定した」ことを記録する。
        commands.SetGraphicsRootSignature(rootSignature);
        m_rootBindings.NoteGraphicsRootSignature(rootSignature);
    }
    if (m_rootBindings.NeedsPipelineState(&pipeline)) {
        // PSO を設定する。OMSetStencilRef は、ステンシルテスト (描画範囲のマスク判定) の基準値を 0 にそろえる。
        commands.SetPipelineState(&pipeline);
        commands.OMSetStencilRef(0);
        m_rootBindings.NotePipelineState(&pipeline);
    }
}

bool DX12DrawRecorder::BindDrawResources(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                     ResourceManager& resources, const PreparedDraw& skinning, bool meshDispatch)
{
    // 描画が読む資源の状態遷移を予約し、bindless 添字をまとめてシェーダーへ渡す。
    // 同じ添字でも Compute の書き込みで資源状態は変わるため、Draw ごとに遷移を確認する。
    // Mesh Shader が読むテクスチャは、ピクセル段とメッシュ段の両方で読める状態にする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states D3D12 shader-resource states.
    // テクスチャを読む状態。メッシュシェーダーが読むときは、ピクセルとそれ以外の両方の段で読める状態にする。
    const D3D12_RESOURCE_STATES graphicsShaderResourceState = meshDispatch
        ? D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE
        : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    // b14 に渡す添字の束。使わないスロットは無効値で初期化する。
    BindlessIndicesConstants indices;
    indices.Reset();
    // 診断モードのときだけ、この区間の所要時間を測る。
    std::chrono::steady_clock::time_point diagnosticBegin;
    if (m_diagnostics.bindingDiagnostics) {
        diagnosticBegin = std::chrono::steady_clock::now();
        if (m_diagnostics.bindingDraws == 0) {
            m_diagnostics.bindingResourceOwner = resources.GetInstanceId();
            m_diagnostics.bindingResourceFrame = resources.Lifetime().FrameStamp();
        } else if (m_diagnostics.bindingResourceOwner != resources.GetInstanceId() || m_diagnostics.bindingResourceFrame != resources.Lifetime().FrameStamp()) {
            m_diagnostics.bindingResourceCoherent = false;
        }
        ++m_diagnostics.bindingDraws;
    }

    // 遷移と添字取得をまとめる設定でも、間接参照は状態だけを追跡する。
    // 遷移の予約と添字の収集を 1 回の走査にまとめる設定なら一緒に行う。そうでなければ別々に走査する。
    if (m_diagnostics.bindingFusionEnabled) {
        PrepareDrawPixelReads<true>(call, resources, m_stateTracker, graphicsShaderResourceState, indices);
    } else {
        PrepareDrawPixelReads<false>(call, resources, m_stateTracker, graphicsShaderResourceState, indices);
        CollectDrawPixelIndices(call, resources, indices);
    }
    // 頂点シェーダー側の添字も集める。
    CollectDrawVertexIndices(call, resources, skinning, indices);
    // 集めた添字をアップロードメモリへ書き、シェーダーへ渡す。
    const bool bound = BindDrawBindingIndices(commands, indices);

    if (m_diagnostics.bindingDiagnostics) {
        m_diagnostics.bindingSectionMs += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - diagnosticBegin).count();
    }
    return bound;
}

void DX12DrawRecorder::CollectDrawVertexIndices(const DrawCall& call, ResourceManager& resources,
                                             const PreparedDraw& skinning, BindlessIndicesConstants& indices)
{
    // 頂点・メッシュシェーダーが読む資源 (インスタンス・メッシュレット・バッファ) の bindless 添字を集める。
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

bool DX12DrawRecorder::BindDrawBindingIndices(ID3D12GraphicsCommandList& commands,
                                             const BindlessIndicesConstants& indices)
{
    // 添字の束を GPU が読める定数バッファとして設定する。
    // 全部無効なら、あらかじめ作ってある共通の「全無効」バッファを使い回して、メモリ確保を省く。
    if (m_rootBindings.GetInvalidBindlessAddress() != 0 && indices.IsEmpty()) {
        commands.SetGraphicsRootConstantBufferView(kBindlessIndicesRootParam, m_rootBindings.GetInvalidBindlessAddress());
        if (m_diagnostics.bindingDiagnostics) {
            ++m_diagnostics.emptyBindingReuses;
        }
        return true;
    }

    // アップロードアリーナから定数バッファ分のメモリを確保し、添字を書き込む。確保できなければ描画を断る。
    const auto block = m_uploadArena.Allocate(
        sizeof(BindlessIndicesConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (block) {
        if (m_diagnostics.bindingDiagnostics) {
            ++m_diagnostics.bindingUploads;
        }
        std::memcpy(block.cpu, &indices, sizeof(indices));
        commands.SetGraphicsRootConstantBufferView(kBindlessIndicesRootParam, block.gpu);
        return true;
    }

    if (m_diagnostics.bindingDiagnostics) {
        ++m_diagnostics.bindingFailures;
    }
    return false;
}

void DX12DrawRecorder::QueueDrawVertexReads(const DrawCall& call, ResourceManager& resources,
                                        const PreparedDraw& skinning)
{
    // 頂点・メッシュシェーダーが読む資源を、NON_PIXEL_SHADER_RESOURCE (ピクセル以外のシェーダーで読む) 状態へ切り替える予約をする。
    // 間接描画の引数バッファは INDIRECT_ARGUMENT 状態にする。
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

bool DX12DrawRecorder::BindDrawInputAssembler(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                          ResourceManager& resources, const PreparedDraw& skinning)
{
    // 入力アセンブラー (IA) の設定。プリミティブの形、頂点バッファ、インデックスバッファをコマンドリストへ設定する。
    // プリミティブの形 (三角形リスト・線・ストリップ) を GPU に伝える。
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
        // 頂点バッファとして読める状態にする。シェーダーが raw SRV としても読むなら、その状態も足す。
        auto vertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        if (readsVerticesAsRaw) {
            vertexState |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        m_stateTracker.Transition(&commands, skinning.resource, vertexState);
        // 頂点バッファビュー (GPU アドレス・サイズ・頂点 1 個のバイト数) を作って IA に設定する。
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
        // 通常の頂点バッファのビューを IA に設定する。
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
        // インデックスバッファのビューを IA に設定する。
        commands.IASetIndexBuffer(&view);
    }
    return true;
}

bool DX12DrawRecorder::BindDrawConstants(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                     ResourceManager& resources)
{
    // 定数バッファ b0〜b13 の GPU アドレスをルート引数へ設定する。
    // b0〜b13 を差分で束縛する (未指定スロットは null CBV で埋める契約は従来どおり)。
    // 毎 Draw 全スロット設定すると最大 28 回のルート設定が出るため、直前の GPU VA を
    // スロットごとに記憶し変化分だけ設定する。
    for (uint32_t slot = 0; slot < call.constantBuffers.size(); ++slot) {
        const auto address = dx12_renderer_detail::ResolveConstantAddress(m_rootBindings, call.constantBuffers[slot], resources);
        if (address == 0) {
            if (m_diagnostics.bindingDiagnostics && m_diagnostics.rejectedDrawPreparations == 0) {
                const auto handle = call.constantBuffers[slot];
                const auto* shader = resources.Get(call.shader);
                FBZZ_LOG_WARN("DX12 Upload: draw constant b%u unavailable (handle=%u:%u shader=%s)",
                    slot, handle.id, handle.gen, shader ? shader->GetPath().c_str() : "");
            }
            return false;
        }
        if (!m_rootBindings.NeedsRootCbv(slot, address)) {
            continue;
        }
        commands.SetGraphicsRootConstantBufferView(slot, address);
        m_rootBindings.NoteRootCbv(slot, address);
    }
    // 全スロットの設定が済んだことを記録する。
    m_rootBindings.NoteRootCbvsComplete();
    return true;
}

void DX12DrawRecorder::WarnDrawVertexStride(const DrawCall& call, ResourceManager& resources,
                                        const DX12Shader& shader, const PreparedDraw& skinning)
{
    // 頂点バッファの 1 頂点の大きさ (stride) が、シェーダーの入力が要求する大きさより小さいと、読み出しが頂点境界をまたいで形が壊れる。
    // そのときだけ、シェーダーごとに 1 回警告する。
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
        FBZZ_LOG_WARN("[DX12] vertex stride mismatch! shader=%s vb=%uB reflected=%uB "
                      "(input layout offsets cross the vertex boundary and the geometry will be corrupted)",
                      shader.GetPath().c_str(), actualStride, reflectedStride);
    }
}


} // namespace fbzz::renderer
