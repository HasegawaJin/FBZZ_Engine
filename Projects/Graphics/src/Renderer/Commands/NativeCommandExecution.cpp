/// @file    NativeCommandExecution.cpp
/// @brief   実デバイスへ直接出す CullDraw と連続ディスパッチの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "NativeCommandExecution.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>

namespace fbzz::renderer {
namespace {

/// @brief 描画を実行する時点のリソースで、間接引数またはインデックスの範囲を検証する。
bool CullDrawRangeCurrent(const DrawCall& call, ResourceManager& resources)
{
    if (call.meshGroupCountX != 0) {
        // Mesh Dispatch の各コマンドは X・Y・Z のグループ数を uint32_t で格納する。
        constexpr uint32_t MESH_DISPATCH_ARGUMENT_BYTES = 3 * sizeof(uint32_t);
        const auto* arguments = resources.Get(call.indirectArguments);
        const auto* selection = resources.Get(call.meshletSelection);
        if (!selection || selection->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
            return false;
        }
        if (!arguments || arguments->GetStride() != MESH_DISPATCH_ARGUMENT_BYTES) {
            return false;
        }
        const auto bufferBytes = arguments->GetSize();
        if (call.indirectArgumentOffset > bufferBytes) {
            return false;
        }
        return call.indirectCommandCount <= (bufferBytes - call.indirectArgumentOffset) / MESH_DISPATCH_ARGUMENT_BYTES;
    }
    const auto* indices = resources.Get(call.indexBuffer);
    return indices && static_cast<uint64_t>(call.startIndex) + call.indexCount <= indices->GetSize()/sizeof(uint32_t);
}

} // namespace

namespace native_command_execution {

void DispatchSequence(IRenderer& renderer, ResourceManager& resources,
    std::span<const ComputeCall> calls, std::span<uint8_t> receipts, bool stopOnFailure)
{
    for (size_t i = 0; i < calls.size(); ++i) {
        const bool recorded = renderer.TryDispatch(calls[i], resources);
        receipts[i] = recorded;
        if (!recorded && stopOnFailure) {
            std::fill(receipts.begin() + i + 1, receipts.end(), uint8_t{0});
            break;
        }
    }
}

/// @brief 描画を実行するスレッドでカリングを試み、記録できた命令に応じて描画を送信する。
void CullDraw(IRenderer& renderer, ResourceManager& resources, const ComputeCall& compute,
    const DrawCall& indirect, const DrawCall& fallback, const ComputeCall* setup)
{
    // 通常のインデックス描画は失効した範囲を使えない。メッシュ描画には独立した代替描画がある。
    const bool rangeCurrent = CullDrawRangeCurrent(indirect, resources);
    if (!rangeCurrent && indirect.meshGroupCountX == 0) {
        return;
    }

    if (rangeCurrent) {
        // 任意の初期化を先に記録し、それが成功した場合だけカリング結果を間接描画に使う。
        const bool setupReady = !setup || renderer.TryDispatch(*setup, resources);
        if (setupReady && renderer.TryDispatch(compute, resources)) {
            const cpu_trace::SourceScope gpuDrawTrace(cpu_trace::Source::UNKNOWN, "GpuIndirect::NativeDraw");
            FBZZ_PROFILE_SCOPE("Render::GpuIndirect::NativeDraw");
            renderer.Submit(indirect, resources);
            return;
        }
    }

    const cpu_trace::SourceScope gpuFallbackTrace(cpu_trace::Source::UNKNOWN, "GpuIndirect::NativeFallback");
    FBZZ_PROFILE_SCOPE("Render::GpuIndirect::NativeFallback");
    renderer.Submit(fallback, resources);
}

} // namespace native_command_execution
} // namespace fbzz::renderer
