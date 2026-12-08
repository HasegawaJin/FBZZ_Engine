/// @file    GpuGeometrySelection.cpp
/// @brief   候補とビューを検査し、GPU選択・間接引数生成をビュー別バッファで実行する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>

#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Scalar/MathUtils.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace fbzz::renderer {
namespace {

constexpr uint32_t kMaximumDispatchGroups = 65535;
constexpr uint32_t kMaximumCandidates = kGpuGeometrySelectionGroupSize * kMaximumDispatchGroups;
constexpr uint32_t kDecisionStride = sizeof(GpuGeometryDecision);
constexpr uint32_t kFramesInFlight = 3;
constexpr float kPlaneLengthTolerance = 0.01f;
constexpr const char* kSelectionShaderPath = "Assets/Shaders/Pipeline/GpuGeometrySelection.cs.hlsl";

bool ValidateView(const GpuGeometrySelectionView& view)
{
    for (const auto& plane : view.frustumPlanes) {
        float lengthSquared = 0.0f;
        for (float component : plane) {
            if (!math::IsFinite(component)) {
                return false;
            }
        }
        for (uint32_t axis = 0; axis < 3; ++axis) {
            lengthSquared += plane[axis] * plane[axis];
        }
        if (!math::IsFinite(lengthSquared) || std::abs(lengthSquared - 1.0f) > kPlaneLengthTolerance) {
            return false;
        }
    }

    for (float component : view.cameraAndProjectionScale) {
        if (!math::IsFinite(component)) {
            return false;
        }
    }
    for (float component : view.projectionMetrics) {
        if (!math::IsFinite(component)) {
            return false;
        }
    }

    const float projectionScale = view.cameraAndProjectionScale[3];
    const float orthographicPixelsPerWorld = view.projectionMetrics[0];
    const float targetCellPixels = view.projectionMetrics[1];
    const float minPerspectiveDepth = view.projectionMetrics[2];
    const float orthographicFlag = view.projectionMetrics[3];
    return projectionScale > 0.0f
        && targetCellPixels > 0.0f
        && minPerspectiveDepth > 0.0f
        && (orthographicFlag == 0.0f || orthographicFlag == 1.0f)
        && (orthographicFlag == 0.0f || orthographicPixelsPerWorld > 0.0f);
}

bool ValidateCandidates(std::span<const GpuGeometryCandidate> candidates,
    uint32_t indexCapacityElements, uint32_t vertexCapacityElements)
{
    if (candidates.empty() || candidates.size() > kMaximumCandidates
        || indexCapacityElements == 0 || vertexCapacityElements == 0) {
        return false;
    }

    const uint64_t groupCount =
        (static_cast<uint64_t>(candidates.size()) + kGpuGeometrySelectionGroupSize - 1u)
        / kGpuGeometrySelectionGroupSize;
    if (groupCount == 0 || groupCount > kMaximumDispatchGroups) {
        return false;
    }

    for (const GpuGeometryCandidate& candidate : candidates) {
        if (candidate.lodCount == 0 || candidate.lodCount > kGpuGeometryMaxLods) {
            return false;
        }
        for (uint32_t axis = 0; axis < 3; ++axis) {
            if (!math::IsFinite(candidate.boundsMin[axis]) || !math::IsFinite(candidate.boundsMax[axis])
                || candidate.boundsMin[axis] > candidate.boundsMax[axis]) {
                return false;
            }
        }

        float previousCellSize = 0.0f;
        for (uint32_t lodIndex = 0; lodIndex < candidate.lodCount; ++lodIndex) {
            const GpuGeometryLodRange& lod = candidate.lods[lodIndex];
            const uint64_t indexEnd = static_cast<uint64_t>(lod.startIndex) + lod.indexCount;
            const uint64_t vertexEnd = static_cast<uint64_t>(static_cast<uint32_t>(lod.baseVertex))
                + lod.vertexCount;
            // 生成する間接引数が三角形の単位に揃い、二つの共有バッファに収まることを確かめる。
            const bool validIndexRange = lod.indexCount != 0 && lod.indexCount % 3u == 0
                && indexEnd <= indexCapacityElements;
            if (!validIndexRange) {
                return false;
            }
            const bool validVertexRange = lod.baseVertex >= 0 && lod.vertexCount != 0
                && vertexEnd <= vertexCapacityElements;
            if (!validVertexRange) {
                return false;
            }

            // 同じ候補内の LOD はセル幅の小さい順に並び、GPU が選択順をたどれる必要がある。
            if (!math::IsFinite(lod.cellSizeWorld) || lod.cellSizeWorld <= 0.0f) {
                return false;
            }
            if (lodIndex != 0 && lod.cellSizeWorld < previousCellSize) {
                return false;
            }
            previousCellSize = lod.cellSizeWorld;
        }
    }
    return true;
}

class WritableStructuredBufferPool {
public:
    ResourceHandle<StructuredBufferTag> Acquire(ResourceManager& resources,
        uint32_t elementCount, uint32_t stride)
    {
        if (elementCount == 0 || stride == 0) {
            return {};
        }
        ResetForResources(resources);

        uint32_t capacity = 1;
        while (capacity < elementCount) {
            if (capacity > std::numeric_limits<uint32_t>::max() / 2u) {
                return {};
            }
            capacity *= 2u;
        }

        Bucket& bucket = BucketFor(capacity, stride);
        auto& lane = bucket.lanes[m_lane];
        if (bucket.next >= lane.size()) {
            const auto handle = resources.Buffers().CreateRWStructured(nullptr, capacity, stride);
            const auto* buffer = resources.Get(handle);
            if (!handle.IsValid() || !buffer || buffer->GetElementCount() < capacity
                || buffer->GetStride() != stride || buffer->GetSize() < static_cast<size_t>(capacity) * stride
                || buffer->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
                // Rejected buffers have no pool owner and must not accumulate after descriptor exhaustion.
                if (handle.IsValid()) {
                    resources.Release(handle);
                }
                return {};
            }
            lane.push_back(handle);
        }
        return lane[bucket.next++];
    }

    void ReleaseAll(ResourceManager& resources)
    {
        for (Bucket& bucket : m_buckets) {
            for (auto& lane : bucket.lanes) {
                for (ResourceHandle<StructuredBufferTag> handle : lane) {
                    if (handle.IsValid()) {
                        resources.Release(handle);
                    }
                }
            }
        }
        m_buckets.clear();
        m_frame = std::numeric_limits<uint64_t>::max();
        m_lane = 0;
    }

private:
    struct Bucket {
        uint32_t capacity = 0;  ///< バケットの容量 (要素数)。
        uint32_t stride = 0;  ///< 要素のバイト数。
        size_t next = 0;  ///< 次に使うバッファの位置。
        std::array<std::vector<ResourceHandle<StructuredBufferTag>>, kFramesInFlight> lanes;  ///< フレームインフライトごとのバッファの列。
    };

    void ResetForResources(ResourceManager& resources)
    {
        if (m_frame != resources.Lifetime().FrameStamp()) {
            m_frame = resources.Lifetime().FrameStamp();
            m_lane = static_cast<size_t>(m_frame % kFramesInFlight);
            for (Bucket& bucket : m_buckets) {
                bucket.next = 0;
            }
        }
    }

    Bucket& BucketFor(uint32_t capacity, uint32_t stride)
    {
        for (Bucket& bucket : m_buckets) {
            if (bucket.capacity == capacity && bucket.stride == stride) {
                return bucket;
            }
        }
        m_buckets.push_back(Bucket{capacity, stride, 0, {}});
        return m_buckets.back();
    }

    std::vector<Bucket> m_buckets;  ///< サイズ別のバケット。
    uint64_t m_frame = std::numeric_limits<uint64_t>::max();  ///< 最後に使ったフレーム。
    size_t m_lane = 0;  ///< 現在のレーン。
};

} // namespace

struct GpuGeometrySelection::State {
    DynamicStructuredBufferPool candidateInputs{1};  ///< 候補入力の動的バッファプール。
    DynamicStructuredBufferPool viewInputs{1};  ///< ビュー入力の動的バッファプール。
    WritableStructuredBufferPool decisions;  ///< 選択結果のバッファプール。
    WritableStructuredBufferPool arguments;  ///< 間接引数のバッファプール。
    ResourceHandle<ShaderTag> computeShader{};  ///< 選択用のコンピュートシェーダー。

    /// @brief 持ち主の ReleaseResources から呼ぶ。プールの GPU バッファを返し、シェーダーの控えを空にする。
    void ReleaseAll(ResourceManager& resources)
    {
        candidateInputs.ReleaseAll(resources);
        viewInputs.ReleaseAll(resources);
        decisions.ReleaseAll(resources);
        arguments.ReleaseAll(resources);
        computeShader = {};
    }
};

GpuGeometrySelection::GpuGeometrySelection()
    : m_state(std::make_unique<State>())
{
}

GpuGeometrySelection::~GpuGeometrySelection()
{
    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みの State に触れないようにする。
    m_binding.Unbind();
}

void GpuGeometrySelection::CreateResources(ResourceManager&)
{
    // バッファとシェーダーは使う時に確保する。作り直しは ReleaseResources 後の最初の Prepare が行う。
}

void GpuGeometrySelection::ReleaseResources(ResourceManager& resources)
{
    if (m_state) {
        m_state->ReleaseAll(resources);
    }
}

bool GpuGeometrySelection::Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    const GpuGeometrySelectionView& view, std::span<const GpuGeometryCandidate> candidates,
    uint32_t indexCapacityElements, uint32_t vertexCapacityElements, GpuGeometryDispatch& out)
{
    ComputeCall compute;
    GpuGeometryDispatch prepared;
    if (!PrepareDispatch(commands, info, resources, view, candidates, indexCapacityElements, vertexCapacityElements,
        compute, prepared) || !commands.TryDispatch(compute, resources)) {
        return false;
    }
    out = prepared;
    return true;
}

bool GpuGeometrySelection::PrepareDispatch(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    const GpuGeometrySelectionView& view, std::span<const GpuGeometryCandidate> candidates,
    uint32_t indexCapacityElements, uint32_t vertexCapacityElements, ComputeCall& compute, GpuGeometryDispatch& out)
{
    if (!m_state || !info.SupportsIndirectDraw() || !ValidateView(view)
        || !ValidateCandidates(candidates, indexCapacityElements, vertexCapacityElements)) {
        return false;
    }

    // 寿命は持ち主のフックが持つ。Reset や Manager の付け替えでは ReleaseResources が先に呼ばれる。
    m_binding.Bind(resources, *this);
    State& state = *m_state;
    if (!resources.Get(state.computeShader)) {
        state.computeShader = resources.Shaders().Load(kSelectionShaderPath);
    }
    if (!resources.Get(state.computeShader)) {
        return false;
    }

    const uint32_t candidateCount = static_cast<uint32_t>(candidates.size());
    const auto candidateInput = state.candidateInputs.Acquire(
        resources, candidateCount, sizeof(GpuGeometryCandidate));
    const auto viewInput = state.viewInputs.Acquire(resources, 1, sizeof(GpuGeometrySelectionView));
    const auto decisionOutput = state.decisions.Acquire(resources, candidateCount, kDecisionStride);
    const auto argumentOutput = state.arguments.Acquire(
        resources, candidateCount, kGpuGeometryIndexedArgumentStride);
    if (!candidateInput.IsValid() || !viewInput.IsValid()
        || !decisionOutput.IsValid() || !argumentOutput.IsValid()) {
        return false;
    }

    const auto* candidateBuffer = resources.Get(candidateInput);
    const auto* viewBuffer = resources.Get(viewInput);
    const auto* decisionBuffer = resources.Get(decisionOutput);
    const auto* argumentBuffer = resources.Get(argumentOutput);
    if (!candidateBuffer || !viewBuffer || !decisionBuffer || !argumentBuffer) {
        return false;
    }

    // プールの各バッファがシェーダーの要素形式と今回の入出力の件数を満たすことを確かめる。
    const auto fitsBuffer = [](const IStructuredBuffer& buffer, size_t stride, uint32_t count, size_t bytes) {
        return buffer.GetStride() == stride && buffer.GetElementCount() >= count && buffer.GetSize() >= bytes;
    };
    const size_t candidateBytes = candidates.size_bytes();
    const size_t decisionBytes = static_cast<size_t>(candidateCount) * kDecisionStride;
    const size_t argumentBytes = static_cast<size_t>(candidateCount) * kGpuGeometryIndexedArgumentStride;
    if (!fitsBuffer(*candidateBuffer, sizeof(GpuGeometryCandidate), candidateCount, candidateBytes)
        || !fitsBuffer(*viewBuffer, sizeof(GpuGeometrySelectionView), 1, sizeof(GpuGeometrySelectionView))
        || !fitsBuffer(*decisionBuffer, kDecisionStride, candidateCount, decisionBytes)
        || !fitsBuffer(*argumentBuffer, kGpuGeometryIndexedArgumentStride, candidateCount, argumentBytes)) {
        return false;
    }

    // ビューに実際の件数を添えて転送し、同じ件数で書き込み先と dispatch を設定する。
    resources.Update(candidateInput, candidates.data(), candidateBytes);
    GpuGeometrySelectionView viewWithCount = view;
    viewWithCount.candidateCount = candidateCount;
    resources.Update(viewInput, &viewWithCount, sizeof(viewWithCount));

    ComputeCall call;
    call.shader = state.computeShader;
    call.srvBuffers[srv::CULL_CANDIDATES] = candidateInput;
    call.srvBuffers[srv::CULL_VIEW] = viewInput;
    call.uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)] = decisionOutput;
    call.uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)] = argumentOutput;
    call.dispatchX = (candidateCount - 1u) / kGpuGeometrySelectionGroupSize + 1u;
    call.dispatchY = 1;
    call.dispatchZ = 1;
    GpuGeometryDispatch prepared;
    prepared.decisions = decisionOutput;
    prepared.indirectArguments = argumentOutput;
    prepared.candidateCount = candidateCount;
    prepared.indirectArgumentOffset = 0;
    compute = std::move(call);
    out = prepared;
    return true;
}

void GpuGeometrySelection::Release(ResourceManager& resources)
{
    if (!m_state) {
        return;
    }
    if (!m_binding.IsBoundTo(resources.GetInstanceId())) {
        return;
    }
    ReleaseResources(resources);
}

} // namespace fbzz::renderer
