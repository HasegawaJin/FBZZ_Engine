/// @file    GpuHiZ.cpp
/// @brief   実描画深度から最遠値の GPU 階層を構築する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include "../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace fbzz::renderer {
namespace {

constexpr uint32_t BASE_TILE = 4;
constexpr uint32_t THREAD_GROUP_SIDE = 8;
constexpr uint32_t LEVELS_PER_DISPATCH = 4;
constexpr uint32_t MAX_DISPATCH_GROUPS = 65535;
constexpr uint32_t MAX_LEVELS = std::numeric_limits<uint32_t>::digits;
constexpr uint32_t MAX_DISPATCHES = (MAX_LEVELS + LEVELS_PER_DISPATCH - 1) / LEVELS_PER_DISPATCH;

struct PyramidLevel {
    uint32_t width;  ///< 階層の 1 段の幅 [px]。
    uint32_t height;  ///< 階層の 1 段の高さ [px]。
    uint32_t offset;  ///< バッファ内の先頭位置。
};

struct HiZBuildConstants {
    std::array<uint32_t, 4> sourceRect;  ///< 元の深度の矩形。
    std::array<uint32_t, LEVELS_PER_DISPATCH> outputOffsets;  ///< 1 回の Dispatch で書く各段の出力位置。
    uint32_t sourceOffset;  ///< 元の深度の先頭位置。
    uint32_t levelCount;  ///< この Dispatch で作る段数。
    uint32_t readDepth;  ///< 深度バッファを読むか。
    uint32_t reversedZ;  ///< 反転 Z か。
};
static_assert(sizeof(HiZBuildConstants) == 48);

/// @brief HiZ 構築が ResourceManager ごとに持つ GPU 資源の持ち主。
/// @note 寿命は IGpuResourceOwner のフックが持つ。Reset では ReleaseResources で返し、次の構築で作り直す。
struct HiZResources final : IGpuResourceOwner {
    DynamicRWStructuredBufferPool depths; ///< 階層の深度を書き出すバッファの貸出プール。
    std::array<ResourceHandle<ConstantBufferTag>, MAX_DISPATCHES> constants; ///< Dispatch ごとの定数バッファ。
    ResourceHandle<ShaderTag> shader; ///< 階層構築のコンピュートシェーダー。

    void CreateResources(ResourceManager&) override
    {
        // 使う時に作る。ReleaseResources 後は空の状態から始まる。
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        depths.ReleaseAll(resources);
        for (const auto handle : constants) {
            if (handle.IsValid()) {
                resources.Release(handle);
            }
        }
        constants = {};
        shader = {};
    }
};

uint32_t RoundUpDivide(uint32_t value, uint32_t divisor)
{
    return value / divisor + (value % divisor != 0);
}

} // namespace

GpuHiZ BuildGpuHiZ(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    ResourceHandle<RenderTargetTag> source,
    uint32_t viewportX, uint32_t viewportY, uint32_t viewportWidth, uint32_t viewportHeight)
{
    FBZZ_PROFILE_SCOPE("ViewOcclusion::GpuHiZ");
    if (!info.SupportsIndirectDraw() || !source.IsValid()) {
        return {};
    }
    const auto frame = resources.Lifetime().FrameStamp();
    const auto* target = resources.Get(source);
    if (!target) {
        return {};
    }
    const uint32_t targetWidth = target->GetWidth(), targetHeight = target->GetHeight();
    const bool reversedZ = target->IsReversedZ();
    if (viewportWidth == 0 && viewportHeight == 0 && viewportX == 0 && viewportY == 0) {
        viewportWidth = targetWidth;
        viewportHeight = targetHeight;
    }
    if (viewportWidth == 0 || viewportHeight == 0 || viewportX >= targetWidth || viewportY >= targetHeight
        || viewportWidth > targetWidth - viewportX || viewportHeight > targetHeight - viewportY) {
        return {};
    }

    // 登録済みの通常 2D RT 深度だけを読む。DX12 の SRV は単一サンプルの R32_FLOAT。
    const auto depth = resources.RenderTargets().GetDepthTexture(source);
    const auto* depthTexture = resources.Get(depth);
    if (!depthTexture || depthTexture->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || depthTexture->GetWidth() != targetWidth || depthTexture->GetHeight() != targetHeight
        || depthTexture->GetDepth() != 1) {
        return {};
    }

    uint32_t width = RoundUpDivide(viewportWidth, BASE_TILE), height = RoundUpDivide(viewportHeight, BASE_TILE);
    if (RoundUpDivide(width, THREAD_GROUP_SIDE) > MAX_DISPATCH_GROUPS
        || RoundUpDivide(height, THREAD_GROUP_SIDE) > MAX_DISPATCH_GROUPS) {
        return {};
    }
    std::array<PyramidLevel, MAX_LEVELS> levels;
    uint32_t levelCount = 0, depthCount = 0;
    for (;;) {
        const auto size = uint64_t{width} * height;
        if (size + depthCount > (std::numeric_limits<uint32_t>::max)() / sizeof(float)) {
            return {};
        }
        levels[levelCount++] = {width, height, depthCount};
        depthCount += static_cast<uint32_t>(size);
        if (width == 1 && height == 1) {
            break;
        }
        width = RoundUpDivide(width, 2);
        height = RoundUpDivide(height, 2);
    }

    // 同じ CPU フレームの別ビュー・別光源には別のバッファを貸し出す。
    HiZResources& cache = resources.Lifetime().AcquireOwnedSystem<HiZResources>();
    if (!resources.Get(cache.shader)) {
        cache.shader = resources.Shaders().Load("Assets/Shaders/Pipeline/GpuHiZ.cs.hlsl");
    }
    if (!resources.Get(cache.shader)) {
        return {};
    }
    const auto output = cache.depths.Acquire(resources, depthCount, sizeof(float));
    const auto* buffer = resources.Get(output);
    if (!buffer || buffer->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || buffer->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX
        || resources.Lifetime().FrameStamp() != frame || resources.RenderTargets().GetDepthTexture(source) != depth) {
        return {};
    }

    // 段ごとの定数を分離し、依存する Dispatch の記録結果を 1 回の同期で受け取る。
    const uint32_t dispatchCount = RoundUpDivide(levelCount, LEVELS_PER_DISPATCH);
    std::array<ComputeCall, MAX_DISPATCHES> calls;
    for (uint32_t index = 0; index < dispatchCount; ++index) {
        auto& bufferHandle = cache.constants[index];
        if (!resources.Get(bufferHandle)) {
            bufferHandle = resources.Buffers().CreateConstant(sizeof(HiZBuildConstants));
        }
        if (!resources.Get(bufferHandle)) {
            return {};
        }
        auto& compute = calls[index];
        compute.shader = cache.shader;
        compute.constantBuffers[cb::HIZ_BUILD] = bufferHandle;
        compute.uavBuffers[StructuredUavIndex(uav::HIZ_PYRAMID)] = output;
        const uint32_t first = index * LEVELS_PER_DISPATCH;
        HiZBuildConstants constants{};
        constants.levelCount = (std::min)(LEVELS_PER_DISPATCH, levelCount - first);
        constants.reversedZ = reversedZ;
        if (first == 0) {
            constants.sourceRect = {viewportX, viewportY, viewportWidth, viewportHeight};
            constants.readDepth = 1;
            compute.srvInputs[srv::DEPTH] = depth;
        } else {
            const auto& previous = levels[first - 1];
            constants.sourceRect = {0, 0, previous.width, previous.height};
            constants.sourceOffset = previous.offset;
        }
        for (uint32_t i = 0; i < constants.levelCount; ++i) {
            constants.outputOffsets[i] = levels[first + i].offset;
        }
        resources.Update(bufferHandle, &constants, sizeof(constants));
        compute.dispatchX = RoundUpDivide(levels[first].width, THREAD_GROUP_SIDE);
        compute.dispatchY = RoundUpDivide(levels[first].height, THREAD_GROUP_SIDE);
    }
    if (resources.Lifetime().FrameStamp() != frame || resources.RenderTargets().GetDepthTexture(source) != depth) {
        return {};
    }

    // 読み取り中は source を DSV として束縛しない。失敗時も描画先を復元する。
    commands.SetRenderTarget({}, resources);
    std::array<uint8_t, MAX_DISPATCHES> receipts{};
    auto recorded = std::span{receipts}.first(dispatchCount);
    gpu_cull_detail::TryDispatchSequence(commands, resources, std::span{calls}.first(dispatchCount), recorded, true);
    commands.SetRenderTarget(source, resources);
    if (viewportX != 0 || viewportY != 0 || viewportWidth != targetWidth || viewportHeight != targetHeight) {
        commands.SetViewport(viewportX, viewportY, viewportWidth, viewportHeight);
    }
    if (std::find(recorded.begin(), recorded.end(), uint8_t{0}) != recorded.end()
        || resources.Lifetime().FrameStamp() != frame) {
        return {};
    }
    return {output, viewportWidth, viewportHeight, reversedZ};
}

} // namespace fbzz::renderer
