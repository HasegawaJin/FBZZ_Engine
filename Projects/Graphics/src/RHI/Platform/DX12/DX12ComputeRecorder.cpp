/// @file    DX12ComputeRecorder.cpp
/// @brief   DirectX 12 の描画器の Compute 命令の検証・束縛・記録、非同期コンピュート、加速構造の構築 (IRenderContext)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12ComputeRecorder.hpp"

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
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

#include "DX12RendererSupport.hpp"

namespace fbzz::renderer {

using dx12_renderer_detail::ContainsBinding;

namespace {
/// PIX のキャプチャでコンピュート区間を見分けるためのイベント色 (ARGB)。
constexpr uint32_t PIX_COMPUTE_COLOR = 0xff9d78c9u;
bool IsStructuredUavSlot(const ComputeCall& call, uint32_t slot)
{
    // このスロット番号が、構造化バッファ用の UAV スロットの範囲内かを返す。
    return slot >= uav::STRUCTURED_FIRST && slot < uav::STRUCTURED_FIRST + call.uavBuffers.size();
}
bool ValidateOptionalComputeDescriptors(const auto& handles, ResourceManager& resources, auto getIndex)
{
    // 指定されたハンドルのうち、有効なものだけを検査する。資源がすでに解放済み、または bindless のディスクリプターを持っていない場合は false。
    // 指定されていないスロット (無効なハンドル) は使わないので飛ばす。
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

DX12ComputeRecorder::DX12ComputeRecorder(DX12Context& context, DX12UploadArena& uploadArena, DX12PipelineResolver& pipelines,
    DX12StateTracker& stateTracker, DX12RootBindingCache& rootBindings, DX12RenderTargetBinder& targets,
    DX12GpuProfiler& gpuProfiler, DX12FrameDiagnostics& diagnostics)
    : m_context(context), m_uploadArena(uploadArena), m_pipelines(pipelines), m_stateTracker(stateTracker),
      m_rootBindings(rootBindings), m_targets(targets), m_gpuProfiler(gpuProfiler), m_diagnostics(diagnostics)
{
}

void DX12ComputeRecorder::ResetFrame()
{
    // 前フレームのバッチは、リストの Reset で意味を失っている。次のフレームへ持ち越さない。
    m_computeBatchActive = false;
    m_computeBatchWrittenResources.clear();
}

bool DX12ComputeRecorder::TryDispatch(const ComputeCall& call, ResourceManager& resources)
{
    // コンピュートシェーダー (GPU 上で汎用の計算をするプログラム) を 1 回実行する命令を記録する。
    // 手順は、(1) 入力の検証 (2) PSO・コマンドリストの用意 (3) 定数とディスクリプター添字のメモリ確保
    // (4) 資源の状態遷移 (5) Dispatch の記録 (6) 書き込み結果の同期。途中で失敗したら、GPU の状態を変える前に false を返す。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return false;
    }
    // Dispatch はスレッドグループ (GPU がまとめて動かす小さな単位) の数を X・Y・Z で指定する。どれかが 0 なら何も実行しない。
    const bool hasWorkgroups = call.dispatchX > 0 && call.dispatchY > 0 && call.dispatchZ > 0;
    if (!hasWorkgroups) {
        return false;
    }

    // キューの制約がある束縛や、同じスロット・資源への競合を記録前に確認する。
    // コマンドリストの状態を変える前に、入力の組み合わせの矛盾を調べる。後から失敗すると、記録済みの命令を取り消せないため。
    if (!ValidateComputeSpecialReads(call, resources)) {
        return false;
    }
    if (!ValidateComputeIndirectResources(call, resources)) {
        return false;
    }
    // シェーダーを引き、コンピュート用であることを確認する。
    auto* shader = static_cast<DX12Shader*>(resources.Get(call.shader));
    if (!shader) {
        return false;
    }
    if (!shader->IsCompute()) {
        return false;
    }

    // コンピュート用の PSO を取得する (無ければ作る)。PSO は、シェーダーなど GPU の実行設定をひとまとめにしたもの。
    ID3D12PipelineState* pipeline = m_pipelines.GetCache().GetOrCreateCompute(*shader);
    if (!pipeline) {
        return false;
    }
    // 命令の記録先を取得する。非同期コンピュートの区間ならコンピュート用リスト、そうでなければ描画用リスト。
    ID3D12GraphicsCommandList* commands = m_targets.RecordingList();
    if (!commands) {
        return false;
    }
    if (!ValidateComputeDescriptors(call, resources)) {
        return false;
    }

    // 定数とディスクリプタ添字の領域を確保してから、コマンドリストの状態を変える。
    // 定数バッファ (シェーダーへ渡す設定値) の GPU アドレスを集める。
    // ルート CBV はバッファの GPU アドレスをそのままシェーダーへ渡す方式で、ディスクリプターのコピーが要らない。
    std::array<D3D12_GPU_VIRTUAL_ADDRESS, bindingCount::CONSTANT_BUFFERS> constantAddresses{};
    if (!PrepareComputeConstants(call, resources, constantAddresses)) {
        ++m_diagnostics.rejectedDispatchPreparations;
        return false;
    }
    // bindless の添字 (どのテクスチャ・バッファを使うかの番号) 一式を置くメモリを、アップロードアリーナから確保する。
    // 定数バッファとして GPU から読めるよう、256 バイト境界に合わせる。
    const auto indicesBlock = m_uploadArena.Allocate(
        sizeof(BindlessIndicesConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!indicesBlock) {
        ++m_diagnostics.rejectedDispatchPreparations;
        return false;
    }

    // 読み書きの状態をそろえ、今回の Dispatch が使う添字を渡す。
    // PSO・ルートシグネチャ・ディスクリプターヒープ・定数バッファを、コマンドリストへ設定する。
    BindComputePipeline(*commands, *pipeline, constantAddresses);
    // 読み取る資源を、コンピュートシェーダーが読める状態へ切り替えるバリアを予約する。
    QueueComputeReads(call, resources);
    // 書き込む資源を UAV 状態へ切り替えるバリアを予約し、書き込む資源の一覧を受け取る。
    const auto writtenResources = QueueComputeWrites(call, resources);
    // 今回使う資源の bindless 添字を集めて、確保したメモリへ書き、ルート CBV としてシェーダーへ渡す。
    const auto indices = CollectComputeIndices(call, resources);
    std::memcpy(indicesBlock.cpu, &indices, sizeof(indices));
    commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, indicesBlock.gpu);

    // PIX のキャプチャで、この Dispatch がどのシェーダーのものか分かるよう、イベント名を付ける。
    const std::string computeEventName = (m_context.GetFrameSync().IsComputeListOpen() ? "ComputeQueue " : "ComputeDirect ")
        + m_gpuProfiler.GetViewName() + " shader=" + shader->GetPath();
    DX12ScopedPixEvent computeEvent(m_context.GetFrameSync(), commands, computeEventName, PIX_COMPUTE_COLOR);
    // 読み書きに必要な遷移をまとめて記録してから Dispatch する。
    m_stateTracker.FlushBarriers(commands);
    // Dispatch 命令を記録する。X×Y×Z 個のスレッドグループがシェーダーを実行する。
    commands->Dispatch(call.dispatchX, call.dispatchY, call.dispatchZ);
    ++m_diagnostics.recordedDispatches;

    // 描画キュー上で書き込む頂点バッファを通知し、後続アクセスと UAV の書き込みを同期する。
    // 頂点バッファへ GPU が書き込んだことをバッファ側へ知らせる。以降の描画で、古い内容のキャッシュを使わないようにするため。
    if (auto* output = resources.Get(call.uavVertexBuffer); output && !m_context.GetFrameSync().IsComputeListOpen()) {
        output->NotifyGpuWrite();
    }
    for (const auto handle : call.indirectWriteVertexBuffers) {
        resources.Get(handle)->NotifyGpuWrite();
    }
    // 書き込みの完了を後続のアクセスに保証する UAV バリアを記録する (バッチ中なら最後にまとめる)。
    SynchronizeComputeWrites(*commands, writtenResources);
    return true;
}

void DX12ComputeRecorder::BindComputePipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
    std::span<const D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses)
{
    // コンピュートの実行に必要な状態をコマンドリストへ設定する。
    // 次の Draw は Compute が設定した PSO やヒープを引き継ぐため、グラフィクス側の束縛を設定し直す。
    // コンピュートが PSO やヒープを書き換えるので、描画側の「設定済み」の記憶を無効にする。
    m_rootBindings.Invalidate();

    // 添字で直接参照するヒープは、Compute のルートシグネチャより先に束縛する。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/HLSL_SM_6_6_DynamicResources.html#setting-and-changing-descriptor-heaps-and-root-signatures Setting and Changing Descriptor Heaps and Root Signatures
    // bindless のヒープ (全テクスチャ・バッファのディスクリプターが並ぶ大きな表) を設定する。シェーダーは添字でここから直接資源を引く。
    ID3D12DescriptorHeap* heaps[] = {m_context.GetDescriptors().GetResourceSrvHeap()};
    commands.SetDescriptorHeaps(1, heaps);
    // ルートシグネチャ (シェーダーに渡す引数の並びの表) をコンピュート用に設定する。
    commands.SetComputeRootSignature(m_pipelines.GetCache().GetComputeRootSignature());
    // これから実行するコンピュートシェーダーの PSO を設定する。
    commands.SetPipelineState(&pipeline);
    // 定数バッファのスロットごとに、GPU アドレスをルート引数へ設定する。
    for (uint32_t slot = 0; slot < constantAddresses.size(); ++slot) {
        commands.SetComputeRootConstantBufferView(slot, constantAddresses[slot]);
    }
}

bool DX12ComputeRecorder::ValidateComputeSpecialReads(const ComputeCall& call, ResourceManager& resources) const
{
    // 特別な読み取り (生のバッファ・レイトレーシング用の構造) の組み合わせを検査する。
    if (!ValidateComputeRayBindings(call, resources)) {
        return false;
    }

    // 直接束縛する raw SRV は、同じスロットのテクスチャ、構造化バッファ、TLAS と重複できない。
    // 生バッファ (型を持たないバイト列として読むバッファ) のスロットを検査する。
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

bool DX12ComputeRecorder::ValidateComputeRawRead(ResourceHandle<BufferTag> handle,
    ResourceHandle<BufferTag> vertexOutput, ResourceManager& resources) const
{
    // 生バッファが読める状態かを調べる。コンピュートキューでは使えない・SRV が無い・書き込み先と同じ、のどれかなら失敗。
    const auto* buffer = resources.Get(handle);
    const bool canReadBuffer = !m_context.GetFrameSync().IsComputeListOpen() && buffer && handle != vertexOutput;
    const bool hasSrv = canReadBuffer && buffer->GetBindlessSrvIndex() != INVALID_BINDLESS_INDEX;
    if (!hasSrv) {
        FBZZ_LOG_ERROR("DX12Renderer: invalid or stale raw buffer dispatch binding");
        return false;
    }
    return true;
}

bool DX12ComputeRecorder::ValidateComputeRayBindings(const ComputeCall& call, ResourceManager& resources) const
{
    // 加速構造 (レイトレーシング用) の指定を検査する。ビルド済みの TLAS (最上位の構造) で、他の入力とスロットが重ならず、インラインレイトレーシングが使える環境でなければならない。
    for (uint32_t slot = 0; slot < call.accelerationStructures.size(); ++slot) {
        const auto handle = call.accelerationStructures[slot];
        if (!handle.IsValid()) {
            continue;
        }
        const auto* structure = resources.Get(handle);
        const bool canQueryRays = !m_context.GetFrameSync().IsComputeListOpen() && m_context.GetFeatures().SupportsInlineRaytracing();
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

bool DX12ComputeRecorder::ValidateComputeIndirectResources(const ComputeCall& call, ResourceManager& resources) const
{
    // シェーダーが「間接的に」参照する資源 (添字で別途渡すもの) を検査する。
    // 同じバッファを同時に読み書きしたり、同じバッファへ二重に書くと結果が不定になるため。
    const auto& writeBuffers = call.indirectWriteVertexBuffers;
    for (auto current = writeBuffers.begin(); current != writeBuffers.end(); ++current) {
        const auto handle = *current;
        const auto* buffer = static_cast<const DX12Buffer*>(resources.Get(handle));
        // コンピュートキューでは使えない設定なので、描画キュー上かつ bindless 対応のときだけ許す。
        const bool canWriteOnThisQueue = !m_context.GetFrameSync().IsComputeListOpen() && m_context.GetFeatures().SupportsBindless();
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

bool DX12ComputeRecorder::ValidateComputeDescriptors(const ComputeCall& call, ResourceManager& resources) const
{
    // Dispatch を記録する前に、使うハンドルがすべて有効なディスクリプターを持っているか確認する。
    // 明示したハンドルの解放やディスクリプタ不足は、Dispatch を記録する前に拒否する。
    // 読み取り (SRV) の添字を取り出す関数。
    const auto srvIndex = [](const auto& resource) { return resource.GetBindlessIndex(); };
    if (!ValidateOptionalComputeDescriptors(call.srvInputs, resources, srvIndex)
        || !ValidateOptionalComputeDescriptors(call.srvBuffers, resources, srvIndex)) {
        return false;
    }
    // 書き込み (UAV) の添字を取り出す関数。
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

bool DX12ComputeRecorder::PrepareComputeConstants(const ComputeCall& call, ResourceManager& resources,
                                           std::span<D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses) const
{
    // 各スロットの定数バッファの GPU アドレスを解決する。1 つでも解決できなければ false。
    for (uint32_t slot = 0; slot < call.constantBuffers.size(); ++slot) {
        constantAddresses[slot] = dx12_renderer_detail::ResolveConstantAddress(m_rootBindings, call.constantBuffers[slot], resources);
        if (!constantAddresses[slot]) {
            return false;
        }
    }
    return true;
}

void DX12ComputeRecorder::QueueComputeReads(const ComputeCall& call, ResourceManager& resources)
{
    // コンピュートが読む資源を、NON_PIXEL_SHADER_RESOURCE (ピクセルシェーダー以外で読む) 状態へ切り替える予約をする。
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
    // 生バッファの読み取り用の遷移をまとめたラムダ。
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

std::vector<ID3D12Resource*> DX12ComputeRecorder::QueueComputeWrites(const ComputeCall& call, ResourceManager& resources)
{
    // コンピュートが書き込む資源を UNORDERED_ACCESS (UAV で読み書きできる) 状態へ切り替える予約をして、書き込む資源の一覧を返す。
    // 一覧は、実行後に UAV バリアを入れる対象になる。
    // UAV の状態遷移と、Dispatch 後の UAV バリア対象の収集。
    std::vector<ID3D12Resource*> writtenResources;
    writtenResources.reserve(call.uavOutputs.size() + call.uavBuffers.size()
                             + 1 + call.indirectWriteVertexBuffers.size());
    // 資源の遷移を予約し、バリア対象の一覧へ加えるラムダ。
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

BindlessIndicesConstants DX12ComputeRecorder::CollectComputeIndices(const ComputeCall& call, ResourceManager& resources)
{
    // シェーダーが資源を引くための bindless 添字を、スロットごとに集める。
    // 添字とは、ディスクリプターヒープの何番目にその資源の説明書があるか、の番号。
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

void DX12ComputeRecorder::SynchronizeComputeWrites(ID3D12GraphicsCommandList& commands,
                                            std::span<ID3D12Resource* const> writtenResources)
{
    // コンピュートが書いた資源に UAV バリアを入れる。バッチ中は資源を記録だけして、最後に 1 回にまとめる。
    if (writtenResources.empty()) {
        return;
    }
    // UAV (順不同アクセスビュー) はシェーダーが読み書きできる資源のビュー。複数の Dispatch が同じ資源へ書くとき、
    // 前の書き込みが終わる前に次が読み始めないよう、GPU に「書き込みの完了を待て」と伝えるのが UAV バリア。状態の追跡がまとめて 1 回で出す。
    if (!m_computeBatchActive) {
        m_stateTracker.RecordUavBarriers(&commands, writtenResources);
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

bool DX12ComputeRecorder::BuildAccelerationStructure(
    ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources)
{
    // 加速構造 (レイトレーシングが光線との交差を高速に調べるためのデータ構造) を GPU 上で構築する命令を記録する。
    // フレーム記録中の描画リストでのみ、1 回だけ構築できる。
    auto* structure = static_cast<DX12AccelerationStructure*>(resources.Get(handle));
    if (!m_context.GetFrameSync().IsFrameOpen() || m_context.GetFrameSync().IsComputeListOpen() || m_computeBatchActive
        || !m_context.GetFeatures().SupportsInlineRaytracing() || !structure || structure->IsBuilt()) {
        FBZZ_LOG_ERROR("DX12Renderer: acceleration structure build rejected");
        return false;
    }
    // 加速構造の構築命令を持つ新しいインターフェース (CommandList4) を、既存のリストから取得する。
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

void DX12ComputeRecorder::BeginComputeBatch()
{
    // 複数の Dispatch をひとまとめ (バッチ) にする。バッチ中は UAV バリアを各 Dispatch の直後ではなく、最後に 1 回だけ入れる。
    // バッチ内の Dispatch が互いに独立しているときに、GPU の待ちを減らせる。
    // ネストは契約外。既存バッチを安全に閉じてから新しい収集を開始する。
    if (m_computeBatchActive) {
        EndComputeBatch();
    }
    m_computeBatchWrittenResources.clear();
    m_computeBatchActive = true;
}

void DX12ComputeRecorder::EndComputeBatch()
{
    // バッチを終え、溜めた書き込み資源に UAV バリアを記録する。
    if (!m_computeBatchActive) {
        return;
    }

    if (m_context.GetFrameSync().IsFrameOpen() && !m_computeBatchWrittenResources.empty()) {
        // Dispatch を積んだリストへ、パス全体の書き込みを確定する UAV バリアを積む。
        if (auto* commands = m_targets.RecordingList()) {
            m_stateTracker.RecordUavBarriers(commands, m_computeBatchWrittenResources);
        }
    }

    m_computeBatchWrittenResources.clear();
    m_computeBatchActive = false;
}

bool DX12ComputeRecorder::BeginAsyncCompute()
{
    // 非同期コンピュートの区間を始める。描画キューと別のコンピュートキューで、描画と並行して計算を動かす。
    // 使えない環境では false を返し、呼び出し側は描画キューのまま記録を続ける (区間のバリアも描画キューで出す。描画キューはどの状態も扱える)。
    // 区間へ渡す資源の状態は、呼ぶ前に描画グラフの計画のバリアが描画キューの側で揃えてある (コンピュートキューが扱える使い方へ切り替え済み)。
    if (m_context.GetFrameSync().IsComputeListOpen()) {
        return true;
    }
    if (!m_context.GetFrameSync().IsFrameOpen() || !m_context.GetFrameSync().SupportsAsyncCompute()) {
        return false;
    }
    // 束縛のたびに溜めたバリアが残っていれば、割る前の描画リストへ出し切る。
    m_stateTracker.FlushBarriers(m_context.GetFrameSync().GetCommandList());

    // ここで描画の列を割る。直前までの描画を GPU へ投入し、その完了を表すフェンス値を得る。コンピュートはその値まで待ってから始める。
    const uint64_t waitValue = m_context.GetFrameSync().SplitGraphicsList();
    if (waitValue == 0) {
        return false;
    }
    // 列を割ると Reset で全パイプライン状態が落ちる。束縛の記憶を捨て、描画先のビューを張り直す。
    m_rootBindings.Invalidate();
    m_targets.RebindAfterListSplit();

    // コンピュート用リストを開く。以降のバリアと Dispatch はコンピュートリストへ記録される。
    return m_context.GetFrameSync().BeginComputeList(waitValue) != nullptr;
}

void DX12ComputeRecorder::EndAsyncCompute()
{
    // 非同期コンピュートの区間を終え、コンピュートキューへ投入する。描画キューはまだ待たない (WaitForAsyncCompute で待つ)。
    if (!m_context.GetFrameSync().IsComputeListOpen()) {
        return;
    }
    m_context.GetFrameSync().EndComputeList();
    // コンピュート側で束縛したルートシグネチャ・ヒープは描画リストには載っていない。
    // 区間の前後で記憶が食い違わないよう、ここでも捨てる。
    m_rootBindings.Invalidate();
}

void DX12ComputeRecorder::WaitForAsyncCompute()
{
    // 描画キューに、投入済みの非同期コンピュートの完了を待たせる。区間の結果を使う (または区間が使う資源を書き換える) 描画の直前に呼ぶ。
    // ここまでの描画は先に投入されるので、区間と重なって走る。待つものが無ければ何もしない。
    if (!m_context.GetFrameSync().IsFrameOpen() || m_context.GetFrameSync().IsComputeListOpen()) {
        return;
    }
    m_stateTracker.FlushBarriers(m_context.GetFrameSync().GetCommandList());
    const uint64_t listSerial = m_context.GetFrameSync().GetGraphicsCommandListSerial();
    if (!m_context.GetFrameSync().WaitForSubmittedCompute()) {
        return;
    }
    // 待つために描画の列を割ったなら、Reset で落ちた束縛を張り直す。
    if (listSerial != m_context.GetFrameSync().GetGraphicsCommandListSerial()) {
        m_rootBindings.Invalidate();
        m_targets.RebindAfterListSplit();
    }
}

} // namespace fbzz::renderer
