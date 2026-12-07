/// @file    DX12RendererCompute.cpp
/// @brief   DirectX 12 の描画器の Compute 命令の検証・束縛・記録、非同期コンピュート、加速構造の構築 (IRenderContext)。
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
constexpr uint32_t PIX_COMPUTE_COLOR = 0xff9d78c9u;
/// @brief 同じコマンドリスト内で、先行 Dispatch の UAV 書き込みを後続のアクセスより前に確定する。
void RecordUavBarriers(ID3D12GraphicsCommandList& commands, std::span<ID3D12Resource* const> writtenResources)
{
    std::vector<D3D12_RESOURCE_BARRIER> barriers(writtenResources.size());
    for (size_t index = 0; index < writtenResources.size(); ++index) {
        barriers[index].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barriers[index].UAV.pResource = writtenResources[index];
    }
    commands.ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
}
bool IsStructuredUavSlot(const ComputeCall& call, uint32_t slot)
{
    return slot >= uav::STRUCTURED_FIRST && slot < uav::STRUCTURED_FIRST + call.uavBuffers.size();
}
bool ValidateOptionalComputeDescriptors(const auto& handles, ResourceManager& resources, auto getIndex)
{
    for (const auto handle : handles) {
        if (!handle.IsValid()) {
            continue;
        }
        const auto* resource = resources.Get(handle);
        if (!resource || getIndex(*resource) == INVALID_BINDLESS_INDEX) {
            return false;
        }
    }
    return true;
}

} // namespace

void DX12Renderer::Dispatch(const ComputeCall& call, ResourceManager& resources)
{
    (void)TryDispatch(call, resources);
}

bool DX12Renderer::TryDispatch(const ComputeCall& call, ResourceManager& resources)
{
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return false;
    }
    const bool hasWorkgroups = call.dispatchX > 0 && call.dispatchY > 0 && call.dispatchZ > 0;
    if (!hasWorkgroups) {
        return false;
    }

    // キューの制約がある束縛や、同じスロット・資源への競合を記録前に確認する。
    if (!ValidateComputeSpecialReads(call, resources)) {
        return false;
    }
    if (!ValidateComputeIndirectResources(call, resources)) {
        return false;
    }
    auto* shader = static_cast<DX12Shader*>(resources.Get(call.shader));
    if (!shader) {
        return false;
    }
    if (!shader->IsCompute()) {
        return false;
    }

    ID3D12PipelineState* pipeline = m_pipelines.GetCache().GetOrCreateCompute(*shader);
    if (!pipeline) {
        return false;
    }
    ID3D12GraphicsCommandList* commands = RecordingList();
    if (!commands) {
        return false;
    }
    if (!ValidateComputeDescriptors(call, resources)) {
        return false;
    }

    // 定数とディスクリプタ添字の領域を確保してから、コマンドリストの状態を変える。
    std::array<D3D12_GPU_VIRTUAL_ADDRESS, bindingCount::CONSTANT_BUFFERS> constantAddresses{};
    if (!PrepareComputeConstants(call, resources, constantAddresses)) {
        ++m_rejectedDispatchPreparations;
        return false;
    }
    const auto indicesBlock = m_uploadArena.Allocate(
        sizeof(BindlessIndicesConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!indicesBlock) {
        ++m_rejectedDispatchPreparations;
        return false;
    }

    // 読み書きの状態をそろえ、今回の Dispatch が使う添字を渡す。
    BindComputePipeline(*commands, *pipeline, constantAddresses);
    QueueComputeReads(call, resources);
    const auto writtenResources = QueueComputeWrites(call, resources);
    const auto indices = CollectComputeIndices(call, resources);
    std::memcpy(indicesBlock.cpu, &indices, sizeof(indices));
    commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, indicesBlock.gpu);

    const std::string computeEventName = (m_context.GetFrameSync().IsComputeListOpen() ? "ComputeQueue " : "ComputeDirect ")
        + m_gpuProfiler.GetViewName() + " shader=" + shader->GetPath();
    DX12ScopedPixEvent computeEvent(m_context.GetFrameSync(), commands, computeEventName, PIX_COMPUTE_COLOR);
    // 読み書きに必要な遷移をまとめて記録してから Dispatch する。
    m_stateTracker.FlushBarriers(commands);
    commands->Dispatch(call.dispatchX, call.dispatchY, call.dispatchZ);
    ++m_recordedDispatches;

    // 描画キュー上で書き込む頂点バッファを通知し、後続アクセスと UAV の書き込みを同期する。
    if (auto* output = resources.Get(call.uavVertexBuffer); output && !m_context.GetFrameSync().IsComputeListOpen()) {
        output->NotifyGpuWrite();
    }
    for (const auto handle : call.indirectWriteVertexBuffers) {
        resources.Get(handle)->NotifyGpuWrite();
    }
    SynchronizeComputeWrites(*commands, writtenResources);
    return true;
}

void DX12Renderer::BindComputePipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
    std::span<const D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses)
{
    // 次の Draw は Compute が設定した PSO やヒープを引き継ぐため、グラフィクス側の束縛を設定し直す。
    m_recording.InvalidateRootBindings();

    // 添字で直接参照するヒープは、Compute のルートシグネチャより先に束縛する。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/HLSL_SM_6_6_DynamicResources.html#setting-and-changing-descriptor-heaps-and-root-signatures Setting and Changing Descriptor Heaps and Root Signatures
    ID3D12DescriptorHeap* heaps[] = {m_context.GetDescriptors().GetResourceSrvHeap()};
    commands.SetDescriptorHeaps(1, heaps);
    commands.SetComputeRootSignature(m_pipelines.GetCache().GetComputeRootSignature());
    commands.SetPipelineState(&pipeline);
    for (uint32_t slot = 0; slot < constantAddresses.size(); ++slot) {
        commands.SetComputeRootConstantBufferView(slot, constantAddresses[slot]);
    }
}

bool DX12Renderer::ValidateComputeSpecialReads(const ComputeCall& call, ResourceManager& resources) const
{
    if (!ValidateComputeRayBindings(call, resources)) {
        return false;
    }

    // 直接束縛する raw SRV は、同じスロットのテクスチャ、構造化バッファ、TLAS と重複できない。
    for (uint32_t slot = 0; slot < call.srvRawBuffers.size(); ++slot) {
        const auto handle = call.srvRawBuffers[slot];
        if (!handle.IsValid()) {
            continue;
        }
        const bool slotOccupied = call.srvInputs[slot].IsValid() || call.srvBuffers[slot].IsValid()
            || call.accelerationStructures[slot].IsValid();
        if (slotOccupied) {
            FBZZ_LOG_ERROR("DX12Renderer: conflicting raw buffer dispatch slot %u", slot);
            return false;
        }
        if (!ValidateComputeRawRead(handle, call.uavVertexBuffer, resources)) {
            return false;
        }
    }

    // シェーダーが間接的に参照する資源にも、キューと書き込み競合の制約を適用する。
    for (const auto handle : call.indirectReadBuffers) {
        if (!ValidateComputeRawRead(handle, call.uavVertexBuffer, resources)) {
            return false;
        }
    }
    return true;
}

bool DX12Renderer::ValidateComputeRawRead(ResourceHandle<BufferTag> handle,
    ResourceHandle<BufferTag> vertexOutput, ResourceManager& resources) const
{
    const auto* buffer = resources.Get(handle);
    const bool canReadBuffer = !m_context.GetFrameSync().IsComputeListOpen() && buffer && handle != vertexOutput;
    const bool hasSrv = canReadBuffer && buffer->GetBindlessSrvIndex() != INVALID_BINDLESS_INDEX;
    if (!hasSrv) {
        FBZZ_LOG_ERROR("DX12Renderer: invalid or stale raw buffer dispatch binding");
        return false;
    }
    return true;
}

bool DX12Renderer::ValidateComputeRayBindings(const ComputeCall& call, ResourceManager& resources) const
{
    for (uint32_t slot = 0; slot < call.accelerationStructures.size(); ++slot) {
        const auto handle = call.accelerationStructures[slot];
        if (!handle.IsValid()) {
            continue;
        }
        const auto* structure = resources.Get(handle);
        const bool canQueryRays = !m_context.GetFrameSync().IsComputeListOpen() && m_context.SupportsInlineRaytracing();
        const bool isBuiltTlas = structure && structure->IsBuilt()
            && structure->GetKind() == AccelerationStructureKind::TOP_LEVEL;
        const bool slotAlreadyUsed = call.srvInputs[slot].IsValid() || call.srvBuffers[slot].IsValid()
            || call.srvRawBuffers[slot].IsValid();
        if (!canQueryRays || !isBuiltTlas || structure->GetBindlessIndex() == INVALID_BINDLESS_INDEX
            || slotAlreadyUsed) {
            FBZZ_LOG_ERROR("DX12Renderer: invalid TLAS dispatch binding at slot %u", slot);
            return false;
        }
    }
    return true;
}

bool DX12Renderer::ValidateComputeIndirectResources(const ComputeCall& call, ResourceManager& resources) const
{
    const auto& writeBuffers = call.indirectWriteVertexBuffers;
    for (auto current = writeBuffers.begin(); current != writeBuffers.end(); ++current) {
        const auto handle = *current;
        const auto* buffer = static_cast<const DX12Buffer*>(resources.Get(handle));
        const bool canWriteOnThisQueue = !m_context.GetFrameSync().IsComputeListOpen() && m_context.SupportsBindless();
        // ディスクリプタは遅延発行される。使用できるキュー・バッファを確かめてから引く。
        const bool hasWritableDescriptor = canWriteOnThisQueue && buffer && buffer->IsGpuWritable()
            && buffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
        const auto& indirectReads = call.indirectReadBuffers;
        const auto& boundRawReads = call.srvRawBuffers;
        const bool alreadyBound = handle == call.uavVertexBuffer
            || ContainsBinding(indirectReads, handle)
            || ContainsBinding(boundRawReads, handle);
        const bool duplicateWrite = ContainsBinding(std::span(writeBuffers.begin(), current), handle);
        if (!hasWritableDescriptor || alreadyBound || duplicateWrite) {
            FBZZ_LOG_ERROR("DX12Renderer: invalid, aliased or duplicate indirect vertex UAV");
            return false;
        }
    }
    for (const auto handle : call.indirectReadTextures) {
        const auto* texture = resources.Get(handle);
        if (m_context.GetFrameSync().IsComputeListOpen() || !texture || texture->GetBindlessIndex() == INVALID_BINDLESS_INDEX
            || ContainsBinding(call.uavOutputs, handle)) {
            FBZZ_LOG_ERROR("DX12Renderer: invalid, stale or writable indirect texture dispatch binding");
            return false;
        }
    }
    return true;
}

bool DX12Renderer::ValidateComputeDescriptors(const ComputeCall& call, ResourceManager& resources) const
{
    // 明示したハンドルの解放やディスクリプタ不足は、Dispatch を記録する前に拒否する。
    const auto srvIndex = [](const auto& resource) { return resource.GetBindlessIndex(); };
    if (!ValidateOptionalComputeDescriptors(call.srvInputs, resources, srvIndex)
        || !ValidateOptionalComputeDescriptors(call.srvBuffers, resources, srvIndex)) {
        return false;
    }
    const auto uavIndex = [](const auto& resource) { return resource.GetBindlessUavIndex(); };
    if (!ValidateOptionalComputeDescriptors(call.uavOutputs, resources, uavIndex)
        || !ValidateOptionalComputeDescriptors(call.uavBuffers, resources, uavIndex)) {
        return false;
    }
    if (!call.uavVertexBuffer.IsValid()) {
        return true;
    }
    const auto* vertexBuffer = static_cast<const DX12Buffer*>(resources.Get(call.uavVertexBuffer));
    return vertexBuffer && vertexBuffer->IsGpuWritable()
        && vertexBuffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}

bool DX12Renderer::PrepareComputeConstants(const ComputeCall& call, ResourceManager& resources,
                                           std::span<D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses) const
{
    for (uint32_t slot = 0; slot < call.constantBuffers.size(); ++slot) {
        constantAddresses[slot] = ResolveConstantAddress(call.constantBuffers[slot], resources);
        if (!constantAddresses[slot]) {
            return false;
        }
    }
    return true;
}

void DX12Renderer::QueueComputeReads(const ComputeCall& call, ResourceManager& resources)
{
    // SRV の状態遷移。bindless ではディスクリプタを張らないが、遷移は従来どおり要る
    // (添字が同じでも間に挟まった別パスで状態は変わりうる)。
    for (uint32_t slot = 0; slot < kBindlessPixelSlotCount; ++slot) {
        if (auto* textureBase = resources.Get(call.srvInputs[slot])) {
            m_stateTracker.QueueTransition(
                static_cast<DX12Texture*>(textureBase)->GetResource(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (auto* bufferBase = resources.Get(call.srvBuffers[slot])) {
            m_stateTracker.QueueTransition(
                static_cast<DX12StructuredBuffer*>(bufferBase)->GetResource(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    }
    const auto transitionRawRead = [&](ResourceHandle<BufferTag> handle) {
        if (auto* bufferBase = resources.Get(handle)) {
            auto* buffer = static_cast<DX12Buffer*>(bufferBase);
            // UPLOAD snapshot は GENERIC_READ を維持する。GPU 変形の DEFAULT 実体だけ遷移させる。
            if (buffer->IsGpuWritable()) {
                m_stateTracker.QueueTransition(buffer->GetSrvResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        }
    };
    for (const auto handle : call.srvRawBuffers) {
        if (handle.IsValid()) {
            transitionRawRead(handle);
        }
    }
    for (const auto handle : call.indirectReadBuffers) {
        transitionRawRead(handle);
    }
    for (const auto handle : call.indirectReadTextures) {
        m_stateTracker.QueueTransition(static_cast<DX12Texture*>(resources.Get(handle))->GetResource(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
}

std::vector<ID3D12Resource*> DX12Renderer::QueueComputeWrites(const ComputeCall& call, ResourceManager& resources)
{
    // UAV の状態遷移と、Dispatch 後の UAV バリア対象の収集。
    std::vector<ID3D12Resource*> writtenResources;
    writtenResources.reserve(call.uavOutputs.size() + call.uavBuffers.size()
                             + 1 + call.indirectWriteVertexBuffers.size());
    const auto queueWrite = [&](ID3D12Resource* resource) {
        m_stateTracker.QueueTransition(resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        writtenResources.push_back(resource);
    };
    for (uint32_t slot = 0; slot < kBindlessUavSlotCount; ++slot) {
        if (auto* textureBase = resources.Get(call.uavOutputs[slot])) {
            auto* texture = static_cast<DX12Texture*>(textureBase);
            queueWrite(texture->GetResource());
        }
        if (IsStructuredUavSlot(call, slot)) {
            if (auto* bufferBase = resources.Get(call.uavBuffers[StructuredUavIndex(slot)])) {
                auto* buffer = static_cast<DX12StructuredBuffer*>(bufferBase);
                queueWrite(buffer->GetResource());
            }
        }
        // u4: GPU 書き込み可能な頂点バッファ (コンピュートスキニングの出力)。直前フレームでは
        // 頂点バッファとして読まれているので、書き込む前に UNORDERED_ACCESS へ戻す遷移が要る。
        if (slot == uav::SKINNED_VERTICES) {
            if (auto* bufferBase = resources.Get(call.uavVertexBuffer)) {
                auto* buffer = static_cast<DX12Buffer*>(bufferBase);
                if (buffer->IsGpuWritable()) {
                    queueWrite(buffer->GetResource());
                }
            }
        }
    }

    for (const auto handle : call.indirectWriteVertexBuffers) {
        auto* buffer = static_cast<DX12Buffer*>(resources.Get(handle));
        queueWrite(buffer->GetResource());
    }
    return writtenResources;
}

BindlessIndicesConstants DX12Renderer::CollectComputeIndices(const ComputeCall& call, ResourceManager& resources)
{
    // Texture と StructuredBuffer の既存の優先順を保つ。raw SRV と TLAS の重複は検証済み。
    BindlessIndicesConstants indices;
    indices.Reset();
    for (uint32_t slot = 0; slot < kBindlessPixelSlotCount; ++slot) {
        if (auto* textureBase = resources.Get(call.srvInputs[slot])) {
            indices.pixel[slot] = textureBase->GetBindlessIndex();
        }
        if (auto* bufferBase = resources.Get(call.srvBuffers[slot])) {
            indices.pixel[slot] = bufferBase->GetBindlessIndex();
        }
        if (auto* bufferBase = resources.Get(call.srvRawBuffers[slot])) {
            indices.pixel[slot] = bufferBase->GetBindlessSrvIndex();
        }
        if (auto* structure = resources.Get(call.accelerationStructures[slot])) {
            indices.pixel[slot] = structure->GetBindlessIndex();
        }
    }
    for (uint32_t slot = 0; slot < kBindlessUavSlotCount; ++slot) {
        if (auto* textureBase = resources.Get(call.uavOutputs[slot])) {
            indices.uav[slot] = textureBase->GetBindlessUavIndex();
        }
        if (IsStructuredUavSlot(call, slot)) {
            if (auto* bufferBase = resources.Get(call.uavBuffers[StructuredUavIndex(slot)])) {
                indices.uav[slot] = bufferBase->GetBindlessUavIndex();
            }
        }
        if (slot == uav::SKINNED_VERTICES) {
            if (auto* bufferBase = resources.Get(call.uavVertexBuffer)) {
                indices.uav[slot] = bufferBase->GetBindlessUavIndex();
            }
        }
    }
    return indices;
}

void DX12Renderer::SynchronizeComputeWrites(ID3D12GraphicsCommandList& commands,
                                            std::span<ID3D12Resource* const> writtenResources)
{
    if (writtenResources.empty()) {
        return;
    }
    if (!m_computeBatchActive) {
        RecordUavBarriers(commands, writtenResources);
        return;
    }

    // バッチ内の Dispatch は独立しているため、資源ごとに末尾で一度だけ同期する。
    for (auto* resource : writtenResources) {
        auto& pending = m_computeBatchWrittenResources;
        if (std::find(pending.begin(), pending.end(), resource) == pending.end()) {
            pending.push_back(resource);
        }
    }
}

bool DX12Renderer::BuildAccelerationStructure(
    ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources)
{
    auto* structure = static_cast<DX12AccelerationStructure*>(resources.Get(handle));
    if (!m_context.GetFrameSync().IsFrameOpen() || m_context.GetFrameSync().IsComputeListOpen() || m_computeBatchActive
        || !m_context.SupportsInlineRaytracing() || !structure || structure->IsBuilt()) {
        FBZZ_LOG_ERROR("DX12Renderer: acceleration structure build rejected");
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> commands;
    FBZZ_HR_CHECK(m_context.GetFrameSync().GetCommandList()->QueryInterface(IID_PPV_ARGS(&commands)));
    const std::string buildName = std::string(structure->GetKind() == AccelerationStructureKind::BOTTOM_LEVEL
        ? "AS Prepare BLAS " : "AS Prepare TLAS ")
        + std::to_string(handle.id) + ":" + std::to_string(handle.gen);
    DX12ScopedPixEvent buildEvent(m_context.GetFrameSync(), m_context.GetFrameSync().GetCommandList(), buildName, 0xffe8ad58u);
    if (!structure->Build(*commands.Get(), m_uploadArena, resources)) {
        FBZZ_LOG_ERROR("DX12Renderer: acceleration structure inputs are unavailable");
        return false;
    }
    return true;
}

void DX12Renderer::BeginComputeBatch()
{
    // ネストは契約外。既存バッチを安全に閉じてから新しい収集を開始する。
    if (m_computeBatchActive) {
        EndComputeBatch();
    }
    m_computeBatchWrittenResources.clear();
    m_computeBatchActive = true;
}

void DX12Renderer::EndComputeBatch()
{
    if (!m_computeBatchActive) {
        return;
    }

    if (m_context.GetFrameSync().IsFrameOpen() && !m_computeBatchWrittenResources.empty()) {
        // Dispatch を積んだリストへ、パス全体の書き込みを確定する UAV バリアを積む。
        if (auto* commands = RecordingList()) {
            RecordUavBarriers(*commands, m_computeBatchWrittenResources);
        }
    }

    m_computeBatchWrittenResources.clear();
    m_computeBatchActive = false;
}

bool DX12Renderer::BeginAsyncCompute(ResourceManager& resources)
{
    if (m_context.GetFrameSync().IsComputeListOpen()) {
        return true;
    }
    if (!m_context.GetFrameSync().IsFrameOpen() || !m_context.GetFrameSync().SupportsAsyncCompute()) {
        return false;
    }

    // コンピュートキューは PIXEL_SHADER_RESOURCE / RENDER_TARGET / DEPTH_* を扱えない。
    // 区間へ渡す前に、描画キュー側で追跡中のリソースをまとめて COMMON へ落とす。
    /// @see Docs/design/async-compute.md §3
    m_stateTracker.QueueTransitionAllToCommon();
    m_stateTracker.FlushBarriers(m_context.GetFrameSync().GetCommandList());

    // ここで描画の列を割る。直前までの描画が GPU へ投入され、その完了をコンピュートが待つ。
    const uint64_t waitValue = m_context.GetFrameSync().SplitGraphicsList();
    if (waitValue == 0) {
        return false;
    }

    // 列を割ると Reset で全パイプライン状態が落ちる。束縛の記憶を捨て、描画先を張り直す。
    m_recording.InvalidateRootBindings();
    RestoreGraphicsTargetState(resources);

    return m_context.GetFrameSync().BeginComputeList(waitValue) != nullptr;
}

void DX12Renderer::EndAsyncCompute()
{
    if (!m_context.GetFrameSync().IsComputeListOpen()) {
        return;
    }
    m_context.GetFrameSync().EndComputeList();
    // コンピュート側で束縛したルートシグネチャ・ヒープは描画リストには載っていない。
    // 区間の前後で記憶が食い違わないよう、ここでも捨てる。
    m_recording.InvalidateRootBindings();
}

} // namespace fbzz::renderer
