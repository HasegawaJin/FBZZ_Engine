/// @file    SkinningSignature.cpp
/// @brief   スキニング入力の内容シグネチャの作成・照合と、一致した出力の再利用。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SkinningRequestPreparation.cpp (旧 SceneSkinningComputePass.cpp) から、DirectSignature と SignatureWordWriter を分けた。振る舞いは変えていない。
#include "SkinningPreparationInternal.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <bit>
#include <span>
#include <type_traits>
#include <vector>

namespace fbzz::scene::skinning_preparation_detail {

namespace {

/// @note 両経路は行優先の浮動小数点ビット列を保持し、計測には予約または追加による実際の容量増加だけを含める。
template<bool TRACE_ENABLED>
class SignatureWordWriter {
public:
    SignatureWordWriter(std::vector<uint32_t>& content,AnimationSkinningCpuRow* trace,const AnimationSkinningCpuFrame& clock)
        :m_content(content),m_trace(trace),m_clock(clock){}
    void ReserveForPose(size_t matrixCount, size_t slotCount, bool baked)
    {
        constexpr size_t MATRIX_WORDS = 16, BAKE_WORDS = 15, SLOT_WORDS = 6;
        const size_t fixedWords = 1 + (baked ? BAKE_WORDS : 0);
        assert(matrixCount <= (m_content.max_size() - fixedWords) / MATRIX_WORDS);
        const size_t poseWords = fixedWords + matrixCount * MATRIX_WORDS;
        assert(slotCount <= (m_content.max_size() - poseWords) / SLOT_WORDS);
        const size_t required = poseWords + slotCount * SLOT_WORDS;
        if (required <= m_content.capacity()) {
            return;
        }
        [[maybe_unused]] const size_t sizeBefore = m_content.size();
        [[maybe_unused]] const uint64_t start = TRACE_ENABLED ? m_clock.Mark() : 0;
        m_content.reserve(required);
        if constexpr (TRACE_ENABLED) {
            m_trace->signatureReserveNs += m_clock.Elapsed(start);
            ++m_trace->signatureReserveCalls;
            ++m_trace->signatureClockPairCount;
            ++m_trace->signaturePayloadAllocationCalls;
            m_trace->signaturePayloadAllocationBytes += m_content.capacity() * sizeof(uint32_t);
            m_trace->signatureGrowthRelocatedLogicalBytes += sizeBefore * sizeof(uint32_t);
        }
    }
    void AppendMatrices(std::span<const math::Matrix4> matrices)
    {
        static_assert(std::is_trivially_copyable_v<math::Matrix4>);
        static_assert(std::is_standard_layout_v<math::Matrix4>);
        static_assert(offsetof(math::Matrix4, m) == 0);
        static_assert(sizeof(float) == sizeof(uint32_t));
        static_assert(sizeof(math::Matrix4) == 16 * sizeof(uint32_t));
        if (matrices.empty()) {
            return;
        }
        const size_t offset = m_content.size();
        assert(matrices.size() <= (m_content.max_size() - offset) / 16);
        m_content.resize(offset + matrices.size() * 16);
        std::memcpy(m_content.data() + offset, matrices.data(), matrices.size_bytes());
    }
    void Append(uint32_t word)
    {
        if constexpr(!TRACE_ENABLED){
            m_content.push_back(word);
        }
        else{
            const size_t capacityBefore=m_content.capacity(),sizeBefore=m_content.size();
            const bool grows=sizeBefore==capacityBefore;
            const uint64_t start=grows?m_clock.Mark():0;
            m_content.push_back(word);
            if(grows){
                m_trace->signatureGrowthPushNs+=m_clock.Elapsed(start);
                ++m_trace->signatureGrowthPushCalls;
                ++m_trace->signatureClockPairCount;
            }
            if(m_content.capacity()!=capacityBefore){
                ++m_trace->signaturePayloadAllocationCalls;
                m_trace->signaturePayloadAllocationBytes+=m_content.capacity()*sizeof(uint32_t);
                m_trace->signatureGrowthRelocatedLogicalBytes+=sizeBefore*sizeof(uint32_t);
            }
        }
    }
private:
    std::vector<uint32_t>& m_content;
    AnimationSkinningCpuRow* m_trace;
    const AnimationSkinningCpuFrame& m_clock;
};

/// @note 通常の非ベイク経路と同じ入力値を照合し、GPU 資源の照会・状態の保持・結果の公開は行わない。
DirectSignatureResult CompareCurrentSignature(const SkinnedMeshRenderer& skin,
    std::span<const math::Matrix4> matrices, std::span<const renderer::BufferResourceState> states, bool allowPending = false)
{
    const auto& published = skin.gpuSkinningContent;
    if ((!skin.gpuSkinnedThisFrame && !allowPending) || states.size() != skin.SubmeshCount() * 2) {
        return DirectSignatureResult::UNAVAILABLE;
    }
    size_t offset = 0;
    const auto word = [&](uint32_t value) {
        if (offset >= published.size() || published[offset] != value) {
            return false;
        }
        ++offset;
        return true;
    };
    if (!word(static_cast<uint32_t>(matrices.size()))) {
        return DirectSignatureResult::DIFFERENT;
    }
    static_assert(sizeof(math::Matrix4) == 16 * sizeof(uint32_t));
    static_assert(std::is_trivially_copyable_v<math::Matrix4>);
    if (matrices.size() > (published.size() - offset) / 16
        || (!matrices.empty() && std::memcmp(published.data() + offset, matrices.data(), matrices.size_bytes()) != 0)) {
        return DirectSignatureResult::DIFFERENT;
    }
    offset += matrices.size() * 16;
    bool ready = skin.gpuSkinnedThisFrame;
    for (size_t slot = 0; slot < skin.SubmeshCount(); ++slot) {
        const auto* mesh = skin.SubmeshMesh(slot);
        if (!mesh) {
            return DirectSignatureResult::UNAVAILABLE;
        }
        const auto source = skin.ResolveSlotVertexBuffer(slot, mesh->vertexBuffer);
        const auto version = states[slot * 2].contentVersion;
        if (!word(skin.SubmeshAt(slot)) || !word(source.id) || !word(source.gen)
            || !word(static_cast<uint32_t>(version)) || !word(static_cast<uint32_t>(version >> 32))
            || !word(static_cast<uint32_t>(mesh->cpuSkinnedVertices.size()))) {
            return DirectSignatureResult::DIFFERENT;
        }
        const auto& output = states[slot * 2 + 1];
        ready &= output.live && output.stride == sizeof(renderer::Vertex)
            && output.sizeBytes >= mesh->cpuSkinnedVertices.size() * sizeof(renderer::Vertex)
            && output.contentVersion != 0 && output.bindlessUavIndex != renderer::INVALID_BINDLESS_INDEX;
    }
    if (offset != published.size()) {
        return DirectSignatureResult::DIFFERENT;
    }
    return ready ? DirectSignatureResult::EQUAL_READY : DirectSignatureResult::EQUAL_UNREADY;
}
}

/// @note 公開済みの内容と現在の入力を、GPU 資源の照会や状態の保持なしで照合する。計測が有効なら照合時間を記録する。
DirectSignatureResult CompareSkinningInputs(SkinningPassState& pass, RendererStep& step, bool allowPending)
{
    auto* trace = pass.trace;
    auto& skinCpu = pass.skinCpu;
    auto*& smr = step.smr;
    auto*& matrices = step.matrices;
    auto& bufferStates = step.bufferStates;

    const uint64_t compareStart = trace ? skinCpu.Mark() : 0;
    const auto match = CompareCurrentSignature(*smr, *matrices, bufferStates, allowPending);
    if (trace) {
        trace->signatureCompareNs += skinCpu.Elapsed(compareStart);
        ++trace->signatureCompareCalls;
        ++trace->signatureClockPairCount;
    }
    return match;
}

/// @note 現在の出力をそのまま使い、入力頂点バッファをフレーム全体の使用集合へ含めて回収対象から外す。
void ReuseCurrentOutput(SkinningPassState& pass, RendererStep& step,
    std::span<const renderer::BufferResourceState> states, uint64_t frameStamp)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    auto*& smr = step.smr;

    if (smr->preparedSkinning) {
        smr->preparedSkinningFrame = frameStamp;
    }
    if (trace) {
        ++trace->alreadyCurrentReuse;
    }
    for (size_t slot = 0; slot < smr->SubmeshCount(); ++slot) {
        const auto* mesh = smr->SubmeshMesh(slot);
        if (!mesh) {
            continue;
        }
        const auto source = smr->ResolveSlotVertexBuffer(slot, mesh->vertexBuffer);
        uint64_t version = 0;
        if (!states.empty()) {
            version = states[slot * 2].contentVersion;
        } else if (const auto* buffer = resources.Get(source)) {
            version = buffer->GetContentVersion();
        }
        skinning_cache_detail::RetainSkinningSource(resources, *mesh, source, version);
    }
    if (smr->gpuSkinningFrame != frameStamp) {
        smr->gpuSkinningVertexCount = 0;
        smr->gpuSkinningDispatchCount = 0;
        smr->gpuSkinningFrame = frameStamp;
    }
}

/// @note 計測マーカーは、パス内で最初の直接再利用のときだけ登録する。
void ReportDirectReuse(SkinningPassState& pass)
{
    if (!pass.directReuseMarker) {
        profiler::Profiler::PushMarker({"RenderSystem::SkinningPreparedReuse", "Rendering"});
        pass.directReuseMarker = true;
    }
}

/// @note 記録済みの出力が使える場合はネイティブの実値だけを読み、フレーム開始など無関係なコマンドを待たない。
/// @note 再利用したら DONE を返し、その Renderer の準備を終える。
StageResult TryReuseRecordedOutput(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto* gpuDemand = pass.gpuDemand;
    auto& bufferReads = pass.bufferReads;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto& bufferHandles = step.bufferHandles;
    auto& bufferStates = step.bufferStates;

    if (smr->gpuSkinnedThisFrame && !smr->preparedSkinning && !gpuDemand && !(anim && anim->boneBake.active)
        && bufferReads.TryReadStable(bufferHandles, bufferStates)
        && CompareSkinningInputs(pass, step, false) == DirectSignatureResult::EQUAL_READY) {
        if (inputs.statsDemandMode != 0) {
            ++inputs.statsDemandRequired;
        }
        ReportDirectReuse(pass);
        ReuseCurrentOutput(pass, step, bufferStates, inputs.frameCount);
        return StageResult::DONE;
    }
    return StageResult::NEXT;
}

/// @note 現在の姿勢と入力から内容シグネチャを作り、公開済みの内容と一致して出力が使えるなら再利用する。
/// @note 呼び出し側が借りた作業領域 step.content にシグネチャを書く。
StageResult MatchFullSignature(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    auto& skinCpu = pass.skinCpu;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto*& matrices = step.matrices;
    auto& bufferStates = step.bufferStates;
    auto& useBufferStates = step.useBufferStates;
    auto& currentStates = step.currentStates;
    auto& directSignature = step.directSignature;
    auto& frameStamp = step.frameStamp;
    auto& content = *step.content;
    auto& outputsReady = step.outputsReady;

    // 内容シグネチャの照合: 現在の姿勢・ボーンベイク・サブメッシュ入力から内容シグネチャを作り、公開済みの内容と比べる。
    // 一致して出力が使える場合は、スキニングを省いて前回の出力を再利用する。
    outputsReady=false;
    // シグネチャの構築: 計測の有無でコードを分け、計測しないときの余計な処理を避ける。
    const auto buildSignature=[&]<bool TRACE_ENABLED>(){
        [[maybe_unused]] const uint64_t signatureBuildStart=TRACE_ENABLED?skinCpu.Mark():0;
        [[maybe_unused]] const uint64_t payloadAllocationsBefore=TRACE_ENABLED?trace->signaturePayloadAllocationCalls:0;
        SignatureWordWriter<TRACE_ENABLED> signatureWords(content,trace,skinCpu);
        if constexpr(TRACE_ENABLED) {
            ++trace->signatureVectors;
        }
        // ボーン行列: 行列の数と中身をシグネチャへ書く。
        signatureWords.ReserveForPose(matrices->size(), smr->SubmeshCount(), anim && anim->boneBake.active && anim->boneBake.source);
        signatureWords.Append(static_cast<uint32_t>(matrices->size()));
        signatureWords.AppendMatrices(*matrices);
        if (anim && anim->boneBake.active && anim->boneBake.source) {
            // ベイク再生中のボーン: スケルトンとクリップの指紋・フレーム位置・補間重み・モードも、姿勢を決める入力としてシグネチャへ書く。
            const auto& bake = anim->boneBake;
            const auto appendHash = [&signatureWords](uint64_t value) {
                signatureWords.Append(static_cast<uint32_t>(value));
                signatureWords.Append(static_cast<uint32_t>(value >> 32));
            };
            appendHash(bake.source->skeletonFingerprint);
            appendHash(bake.source->clipFingerprint);
            appendHash(bake.target ? bake.target->clipFingerprint : 0);
            signatureWords.Append(static_cast<uint32_t>(bake.generation));
            signatureWords.Append(bake.frame.first);
            signatureWords.Append(bake.frame.second);
            signatureWords.Append(std::bit_cast<uint32_t>(bake.frame.alpha));
            signatureWords.Append(bake.targetFrame.first);
            signatureWords.Append(bake.targetFrame.second);
            signatureWords.Append(std::bit_cast<uint32_t>(bake.targetFrame.alpha));
            signatureWords.Append(std::bit_cast<uint32_t>(bake.blendWeight));
            signatureWords.Append(static_cast<uint32_t>(anim->boneBakeMode));
        }
        // サブメッシュごとの入力: ソース頂点バッファの識別子と内容版、頂点数をシグネチャへ書く。
        // 同時に出力バッファが使える状態かを調べ、1 つでも使えなければ再利用しない。
        outputsReady = smr->gpuSkinnedThisFrame;
        for (size_t slot = 0; slot < smr->SubmeshCount(); ++slot) {
            const auto* mesh = smr->SubmeshMesh(slot);
            if (!mesh) {
                outputsReady = false;
                continue;
            }
            const auto source = smr->ResolveSlotVertexBuffer(slot, mesh->vertexBuffer);
            [[maybe_unused]] bool observedMorphPath=false,observedDifferentSource=false;
            if constexpr(TRACE_ENABLED) {
                // GPU 資源の取得が待機に入る場合に備え、取得前の選択は値で保持し、以前のシーン・モデル参照を再利用しない。
                const uint32_t index=smr->SubmeshAt(slot);
                observedMorphPath=index<smr->morphVertexBuffers.size() && smr->morphVertexBuffers[index].IsValid();
                observedDifferentSource=source!=mesh->vertexBuffer;
            }
            renderer::BufferResourceState sourceState;
            if (useBufferStates) {
                sourceState = bufferStates[slot * 2];
            }
            else if (const auto* buffer = resources.Get(source)) {
                sourceState.contentVersion = buffer->GetContentVersion();
                sourceState.live = true;
            }
            const uint64_t version = sourceState.contentVersion;
            if constexpr(TRACE_ENABLED) {
                ++trace->sourceObservedSlots;
                if(observedMorphPath) {
                    ++trace->sourceMorphPathSlots;
                } else ++trace->sourceBasePathSlots;
                if(observedDifferentSource) {
                    ++trace->sourceDiffersFromBaseSlots;
                }
                if(!sourceState.live) {
                    ++trace->sourceLookupNullSlots;
                } else if (observedMorphPath) {
                    ++trace->sourceLookupNonNullMorphPathSlots;
                } else {
                    ++trace->sourceLookupNonNullBasePathSlots;
                }
                if(version==0) {
                    ++trace->sourceNativeVersionZeroSlots;
                }
            }
            signatureWords.Append(smr->SubmeshAt(slot));
            signatureWords.Append(source.id);
            signatureWords.Append(source.gen);
            signatureWords.Append(static_cast<uint32_t>(version));
            signatureWords.Append(static_cast<uint32_t>(version >> 32));
            signatureWords.Append(static_cast<uint32_t>(mesh->cpuSkinnedVertices.size()));
            renderer::BufferResourceState outputState;
            if (useBufferStates) {
                outputState = bufferStates[slot * 2 + 1];
            }
            else if (const auto* output = resources.Get(smr->ResolveSlotSkinnedVertexBuffer(slot)))
                outputState = {output->GetSize(), output->GetStride(), output->GetContentVersion(), output->GetBindlessUavIndex(), true};
            outputsReady &= outputState.live && outputState.stride == sizeof(renderer::Vertex)
                && outputState.sizeBytes >= mesh->cpuSkinnedVertices.size() * sizeof(renderer::Vertex)
                && outputState.contentVersion != 0
                && outputState.bindlessUavIndex != renderer::INVALID_BINDLESS_INDEX;
        }
        if constexpr(TRACE_ENABLED){
            trace->signatureBuildNs+=skinCpu.Elapsed(signatureBuildStart);
            ++trace->signatureBuildCalls;
            ++trace->signatureClockPairCount;
            trace->signatureBytes+=content.size()*sizeof(uint32_t);
            trace->signatureCapacityBytes+=content.capacity()*sizeof(uint32_t);
            if(!content.empty() && trace->signaturePayloadAllocationCalls>payloadAllocationsBefore) {
                ++trace->signatureAllocationLowerBound;
            }
        }
    };
    if(trace) {
        buildSignature.template operator()<true>();
    }
    else {
        buildSignature.template operator()<false>();
    }
    // 一致の判定: 作ったシグネチャと公開済みの内容を比べる。
    const auto signatureMatches=[&]{
        if(!trace) {
            return smr->gpuSkinningContent==content;
        }
        const uint64_t start=skinCpu.Mark();
        const bool matches=smr->gpuSkinningContent==content;
        trace->signatureCompareNs+=skinCpu.Elapsed(start);
        ++trace->signatureCompareCalls;
        ++trace->signatureClockPairCount;
        return matches;
    };
    if (outputsReady && directSignature != DirectSignatureResult::DIFFERENT && signatureMatches()) {
        ReuseCurrentOutput(pass, step, currentStates, frameStamp);
        return StageResult::DONE;
    }
    return StageResult::NEXT;
}

} // namespace fbzz::scene::skinning_preparation_detail
