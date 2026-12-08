/// @file    GpuInstanceCulling.cpp
/// @brief   ビュー単位の GPU インスタンス選別と、インデックス付き間接描画の準備。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuInstanceCulling.hpp>
#include "../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace {

constexpr uint32_t CULL_THREADS_PER_GROUP = 64;
constexpr uint32_t MAX_CULL_GROUPS = 65535;
constexpr size_t MAX_QUEUED_INSTANCES = 4096;
constexpr size_t BOUNDS_SRV_SLOT = srv::INSTANCE_BOUNDS;
constexpr size_t INSTANCES_SRV_SLOT = srv::CULL_CANDIDATES;
constexpr size_t VIEW_SRV_SLOT = srv::CULL_VIEW;
constexpr size_t VISIBLE_INSTANCES_UAV_SLOT = StructuredUavIndex(uav::CULL_VISIBLE);
constexpr size_t DRAW_ARGUMENTS_UAV_SLOT = StructuredUavIndex(uav::CULL_ARGUMENTS);

struct CullView {
    std::array<math::Vector4, 6> planes{}; ///< ワールド空間の視錐台平面。xyz は単位法線、w は平面定数。
    uint32_t count = 0; ///< コンピュートシェーダーが照会する配置数。
    std::array<uint32_t, 3> padding{}; ///< GPU 側の 16 バイト境界に合わせる予約領域。
};
static_assert(sizeof(CullView) == 112);

struct IndexedArguments {
    uint32_t indexCount = 0; ///< 1 インスタンスが読むインデックス数。
    uint32_t instanceCount = 0; ///< GPU が選別後に書く可視インスタンス数。
    uint32_t startIndex = 0; ///< 共有インデックスバッファ内の開始位置 [要素]。
    int32_t baseVertex = 0; ///< 各インデックスへ加える頂点バッファ内の基準位置 [頂点]。
    uint32_t startInstance = 0; ///< 選別後のバッファ内で描画を始めるインスタンスの添字。
};
static_assert(sizeof(IndexedArguments) == 20);

bool IsFiniteCullInstance(const GpuCullInstance& input)
{
    if (!std::isfinite(input.bounds.x) || !std::isfinite(input.bounds.y)
        || !std::isfinite(input.bounds.z) || !std::isfinite(input.bounds.w) || input.bounds.w < 0) {
        return false;
    }

    for (const auto* matrix : {&input.world, &input.worldInvTranspose}) {
        for (const auto& row : matrix->m) {
            for (float component : row) {
                if (!std::isfinite(component)) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool BuildCullView(const math::Frustum& frustum, size_t instanceCount, CullView& view)
{
    view.count = static_cast<uint32_t>(instanceCount);
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const auto& plane = frustum.GetPlane(planeIndex);
        const float lengthSquared = plane.normal.LengthSq();
        if (!std::isfinite(lengthSquared) || std::abs(lengthSquared - 1.0f) > 0.01f
            || !std::isfinite(plane.distance)) {
            return false;
        }
        view.planes[planeIndex] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
    return true;
}

bool IsIndexedCullDraw(const DrawCall& call)
{
    // 選別は 1 件のインデックス付き描画を間接描画に変換する。
    if (call.indirectArguments.IsValid() || call.meshGroupCountX != 0) {
        return false;
    }
    if (call.indexCount == 0 || call.indexCount % 3 != 0) {
        return false;
    }
    const bool standardArgumentLayout = call.indirectArgumentOffset == 0
        && call.indirectCommandCount == 1 && !call.indirectInstanceOffset;
    if (!standardArgumentLayout || call.topology != PrimitiveTopology::TRIANGLE_LIST) {
        return false;
    }
    return call.baseVertex <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
}

IndexedArguments MakeEmptyDrawArguments(const DrawCall& call)
{
    return {call.indexCount, 0, call.startIndex, static_cast<int32_t>(call.baseVertex), 0};
}

} // namespace

struct GpuInstanceCulling::State {
    ResourceHandle<ShaderTag> shader;  ///< 静的インスタンス用のカリングシェーダー。
    ResourceHandle<ShaderTag> deformedShader;  ///< 変形メッシュ用のカリングシェーダー。
    ResourceHandle<ShaderTag> queuedShader;  ///< キュー提出用のカリングシェーダー。
    DynamicStructuredBufferPool deformedInputs{64};  ///< 変形インスタンスの入力バッファプール。
    DynamicStructuredBufferPool queuedBounds{64};  ///< キュー提出用の境界バッファプール。
    DynamicStructuredBufferPool queuedInputs{64};  ///< キュー提出用の入力バッファプール。
    DynamicRWStructuredBufferPool deformedOutputs{64};  ///< 変形インスタンスの出力バッファプール。
    DynamicStructuredBufferPool inputs{64};  ///< インスタンス入力のバッファプール。
    DynamicStructuredBufferPool views{1};  ///< ビュー入力のバッファプール。
    DynamicRWStructuredBufferPool outputs{64};  ///< 詰め直したインスタンスの出力バッファプール。
    DynamicRWStructuredBufferPool arguments{1};  ///< 間接引数のバッファプール。

    /// @brief 持ち主の ReleaseResources から呼ぶ。プールの GPU バッファを返し、シェーダーの控えを空にする。
    void ReleaseAll(ResourceManager& resources)
    {
        queuedInputs.ReleaseAll(resources);
        deformedInputs.ReleaseAll(resources);
        queuedBounds.ReleaseAll(resources);
        deformedOutputs.ReleaseAll(resources);
        inputs.ReleaseAll(resources);
        views.ReleaseAll(resources);
        outputs.ReleaseAll(resources);
        arguments.ReleaseAll(resources);
        shader = {};
        deformedShader = {};
        queuedShader = {};
    }

    /// @note Prepare packs bounds with each instance. Queued draws upload a separate bounds buffer for either layout.
    template<class Instance>
    static bool Cull(std::unique_ptr<State>& storage, IRenderContext& commands, ResourceManager& resources,
        const math::Frustum& frustum, std::span<const Instance> instances,
        std::span<const math::Vector4> bounds, DrawCall& call)
    {
        CullView view;
        if (!BuildCullView(frustum, instances.size(), view)) {
            return false;
        }

        // 寿命は持ち主のフック (CreateResources / ReleaseResources) が持つ。ここでは世代を比べない。
        auto& state = *storage;

        constexpr bool queued = !std::is_same_v<Instance, GpuCullInstance>;
        constexpr bool deformed = std::is_same_v<Instance, GpuDeformedInstance>;
        // 配置の形式ごとに、シェーダーと入力バッファを対応させる。
        const char* shaderPath = "Assets/Shaders/Pipeline/GpuInstanceCull.cs.hlsl";
        auto* shaderHandle = &state.shader;
        auto* inputPool = &state.inputs;
        if constexpr (deformed) {
            shaderPath = "Assets/Shaders/Pipeline/GpuDeformedInstanceCull.cs.hlsl";
            shaderHandle = &state.deformedShader;
            inputPool = &state.deformedInputs;
        } else if constexpr (queued) {
            shaderPath = "Assets/Shaders/Pipeline/GpuQueuedInstanceCull.cs.hlsl";
            shaderHandle = &state.queuedShader;
            inputPool = &state.queuedInputs;
        }
        auto& cullShader = *shaderHandle;
        if (!resources.Get(cullShader)) {
            cullShader = resources.Shaders().Load(shaderPath);
        }

        if (!resources.Get(cullShader)) {
            return false;
        }

        // GPU で選別を実行する前に、全バッファの確保と記述子を確認する。
        auto& outputPool = deformed ? state.deformedOutputs : state.outputs;
        constexpr size_t outputStride = deformed ? sizeof(GpuDeformedInstance) : sizeof(PerInstanceData);
        const auto input = inputPool->Acquire(resources, instances.size(), sizeof(Instance));
        const auto spheres = queued ? state.queuedBounds.Acquire(resources, bounds.size(), sizeof(math::Vector4))
            : ResourceHandle<StructuredBufferTag>{};
        const auto viewInput = state.views.Acquire(resources, 1, sizeof(CullView));
        const auto output = outputPool.Acquire(resources, instances.size(), outputStride);
        const auto drawArguments = state.arguments.Acquire(resources, 1, sizeof(IndexedArguments));
        if (!resources.Get(input) || (queued && !resources.Get(spheres)) || !resources.Get(viewInput)
            || !resources.Get(output) || !resources.Get(drawArguments)) {
            return false;
        }

        const auto hasSrv = [&](auto handle) { return resources.Get(handle)->GetBindlessIndex() != INVALID_BINDLESS_INDEX; };
        const auto hasUav = [&](auto handle) { return resources.Get(handle)->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX; };
        if constexpr (!queued) {
            if (!hasUav(output) || !hasSrv(output)) {
                return false;
            }
        }
        if (!hasSrv(input) || (queued && !hasSrv(spheres)) || !hasSrv(viewInput)) {
            return false;
        }
        if constexpr (queued) {
            if (!hasSrv(output) || !hasUav(output)) {
                return false;
            }
        }
        if (!hasUav(drawArguments)) {
            return false;
        }

        // 可視インスタンス数は GPU が埋めるため、間接描画引数を 0 件で初期化してから渡す。
        resources.Update(input, instances.data(), instances.size_bytes());
        if constexpr (queued) {
            resources.Update(spheres, bounds.data(), bounds.size_bytes());
        }
        resources.Update(viewInput, &view, sizeof(view));
        const auto initialArguments = MakeEmptyDrawArguments(call);
        resources.Update(drawArguments, &initialArguments, sizeof(initialArguments));

        ComputeCall compute;
        compute.shader = cullShader;
        compute.srvBuffers[BOUNDS_SRV_SLOT] = spheres;
        compute.srvBuffers[INSTANCES_SRV_SLOT] = input;
        compute.srvBuffers[VIEW_SRV_SLOT] = viewInput;
        compute.uavBuffers[VISIBLE_INSTANCES_UAV_SLOT] = output;
        compute.uavBuffers[DRAW_ARGUMENTS_UAV_SLOT] = drawArguments;
        if constexpr (queued) {
            // Native rejection uses the original instance order and bypasses indirect drawing.
            DrawCall fallback = call;
            fallback.instanceBuffer = input;
            fallback.instanceCount = view.count;
            DrawCall indirect = fallback;
            indirect.instanceBuffer = output;
            indirect.indirectArguments = drawArguments;
            gpu_cull_detail::SubmitCullDraw(commands, resources, compute, indirect, fallback);
            call = std::move(indirect);
        } else {
            compute.dispatchX = (view.count + CULL_THREADS_PER_GROUP - 1) / CULL_THREADS_PER_GROUP;
            if (!commands.TryDispatch(compute, resources)) {
                return false;
            }
            call.instanceBuffer = output;
            call.instanceCount = view.count;
            call.indirectArguments = drawArguments;
        }
        return true;
    }
};

GpuInstanceCulling::GpuInstanceCulling() : m_state(std::make_unique<State>()) {}
GpuInstanceCulling::~GpuInstanceCulling()
{
    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みの State に触れないようにする。
    m_binding.Unbind();
}

void GpuInstanceCulling::CreateResources(ResourceManager&)
{
    // バッファとシェーダーは使う時に確保する。作り直しは ReleaseResources 後の最初の Cull が行う。
}

void GpuInstanceCulling::ReleaseResources(ResourceManager& resources)
{
    m_state->ReleaseAll(resources);
}

bool GpuInstanceCulling::Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
    std::span<const GpuCullInstance> instances, DrawCall& call)
{
    if (!info.SupportsIndirectDraw() || instances.empty() || instances.size() > MAX_CULL_GROUPS * CULL_THREADS_PER_GROUP
        || !IsIndexedCullDraw(call)) {
        return false;
    }

    const auto* indices = resources.Get(call.indexBuffer);
    if (!indices || static_cast<uint64_t>(call.startIndex) + call.indexCount > indices->GetSize() / sizeof(uint32_t)) {
        return false;
    }
    for (const auto& instance : instances) {
        if (!IsFiniteCullInstance(instance)) {
            return false;
        }
    }

    m_binding.Bind(resources, *this);
    return State::Cull(m_state, commands, resources, frustum, instances, {}, call);
}

bool GpuInstanceCulling::SubmitDeformed(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
    std::span<const GpuDeformedInstance> instances, std::span<const math::Vector4> bounds, DrawCall& call)
{
    if (!info.SupportsIndirectDraw() || instances.empty() || instances.size() > MAX_QUEUED_INSTANCES
        || instances.size() != bounds.size() || !IsIndexedCullDraw(call)
        || call.preparedSkinning || !call.indexBuffer.IsValid()) {
        return false;
    }
    for (size_t index = 0; index < instances.size(); ++index) {
        const auto& instance = instances[index];
        if (!IsFiniteCullInstance({instance.world, instance.worldInvTranspose, bounds[index]})
            || instance.vertexIndex == INVALID_BINDLESS_INDEX) {
            return false;
        }
    }

    m_binding.Bind(resources, *this);
    return State::Cull(m_state, commands, resources, frustum, instances, bounds, call);
}

bool GpuInstanceCulling::SubmitStatic(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
    std::span<const GpuCullInstance> instances, DrawCall& call)
{
    if (instances.empty() || instances.size() > MAX_QUEUED_INSTANCES) {
        return false;
    }

    std::vector<PerInstanceData> transforms;
    std::vector<math::Vector4> spheres;
    transforms.reserve(instances.size());
    spheres.reserve(instances.size());
    for (const auto& instance : instances) {
        transforms.push_back({instance.world, instance.worldInvTranspose});
        spheres.push_back(instance.bounds);
    }

    if (!info.SupportsIndirectDraw() || !IsIndexedCullDraw(call) || call.preparedSkinning || !call.indexBuffer.IsValid()) {
        return false;
    }
    for (size_t index = 0; index < transforms.size(); ++index) {
        const auto& transform = transforms[index];
        if (!IsFiniteCullInstance({transform.world, transform.worldInvTranspose, spheres[index]})) {
            return false;
        }
    }

    m_binding.Bind(resources, *this);
    return State::Cull(m_state, commands, resources, frustum, std::span<const PerInstanceData>(transforms), spheres, call);
}

void GpuInstanceCulling::Release(ResourceManager& resources)
{
    if (!m_binding.IsBoundTo(resources.GetInstanceId())) {
        return;
    }
    ReleaseResources(resources);
}
} // namespace fbzz::renderer
