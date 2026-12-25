/// @file    NativeCommandExecution.cpp
/// @brief   実デバイスへ直接出す CullDraw・連続ディスパッチ・計算と合成の組の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "NativeCommandExecution.hpp"
#include "QueuedComputeComposite.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>

namespace fbzz::renderer {
namespace {

/// @brief 描画を実行する時点のリソースで、間接引数またはインデックスの範囲を検証する。
// カリング付き描画の直前に、描画が参照するバッファーの範囲が今も有効かを確かめる。
// 録画したあとにバッファーが作り直されたり縮んだりすると、範囲外を GPU が読んでしまい不具合になるため、実行時に再確認する。
// メッシュシェーダー描画なら間接引数 (GPU が読む描画パラメーター) の範囲、通常描画ならインデックスの範囲を調べる。
bool CullDrawRangeCurrent(const DrawCall& call, ResourceManager& resources)
{
    if (call.meshGroupCountX != 0) {
        // Mesh Dispatch の各コマンドは X・Y・Z のグループ数を uint32_t で格納する。
        // メッシュシェーダーの 1 回の起動 (ディスパッチ) の引数は、X・Y・Z 方向のグループ数で 4 バイト x 3。
        constexpr uint32_t MESH_DISPATCH_ARGUMENT_BYTES = 3 * sizeof(uint32_t);
        // 間接引数用のバッファーと、描画するメッシュレットの選択結果バッファーを、現在のリソースから引き直す。
        const auto* arguments = resources.Get(call.indirectArguments);
        const auto* selection = resources.Get(call.meshletSelection);
        // 選択結果が無い、またはシェーダーから引ける番号 (ビンドレスインデックス) が無効なら、描画できない。
        if (!selection || selection->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
            return false;
        }
        // 引数バッファーが無い、または 1 件の大きさが想定と違うなら、読み違えるので描画しない。
        if (!arguments || arguments->GetStride() != MESH_DISPATCH_ARGUMENT_BYTES) {
            return false;
        }
        // 開始位置がバッファーの外なら不正。範囲内なら、そこから読める件数が要求の件数以上かを確かめる。
        const auto bufferBytes = arguments->GetSize();
        if (call.indirectArgumentOffset > bufferBytes) {
            return false;
        }
        return call.indirectCommandCount <= (bufferBytes - call.indirectArgumentOffset) / MESH_DISPATCH_ARGUMENT_BYTES;
    }
    // 通常の描画。インデックスバッファー (頂点の並びを指定する番号の配列) の中に、開始位置から必要な個数ぶんが収まっているかを確かめる。
    // 1 つのインデックスは 4 バイト (uint32_t) として数える。
    const auto* indices = resources.Get(call.indexBuffer);
    return indices && static_cast<uint64_t>(call.startIndex) + call.indexCount <= indices->GetSize()/sizeof(uint32_t);
}

} // namespace

namespace native_command_execution {

// 計算シェーダーの起動 (ディスパッチ) を順に記録し、各回が記録できたかを receipts に残す。
// stopOnFailure が true のとき、1 回失敗したらそれ以降は記録せず、残りを「失敗」で埋める。
// 前の結果に後の処理が依存する並びを、途中まで実行してしまわないための制御。
void DispatchSequence(IRenderContext& renderer, ResourceManager& resources,
    std::span<const ComputeCall> calls, std::span<uint8_t> receipts, bool stopOnFailure)
{
    for (size_t i = 0; i < calls.size(); ++i) {
        // 1 件を記録してみる。記録できたかどうかを、呼び出し元が確認できるよう receipts に書く。
        const bool recorded = renderer.TryDispatch(calls[i], resources);
        receipts[i] = recorded;
        if (!recorded && stopOnFailure) {
            // 失敗で止めるので、まだ試していない残りの件は「記録していない (0)」で埋めてから抜ける。
            std::fill(receipts.begin() + i + 1, receipts.end(), uint8_t{0});
            break;
        }
    }
}

/// @brief 描画を実行するスレッドでカリングを試み、記録できた命令に応じて描画を送信する。
// GPU カリング (見えないものを GPU 上で間引く計算) を試し、成功すれば間引き結果を使った間接描画を送る。
// 失敗したときは、間引きなしの代替描画 (fallback) を送って、画面から消えないようにする。
// 描画スレッドで、リソースが最新の状態のときに呼ばれる。
void CullDraw(IRenderContext& renderer, ResourceManager& resources, const ComputeCall& compute,
    const DrawCall& indirect, const DrawCall& fallback, const ComputeCall* setup)
{
    // 通常のインデックス描画は失効した範囲を使えない。メッシュ描画には独立した代替描画がある。
    // まず間接描画が参照する範囲が今も有効かを確かめ、無効で代替も使えないなら何も描かない。
    const bool rangeCurrent = CullDrawRangeCurrent(indirect, resources);
    if (!rangeCurrent && indirect.meshGroupCountX == 0) {
        return;
    }

    if (rangeCurrent) {
        // 任意の初期化を先に記録し、それが成功した場合だけカリング結果を間接描画に使う。
        // 初期化の計算 (あれば) → カリングの計算 → 間接描画の順で記録する。
        const bool setupReady = !setup || renderer.TryDispatch(*setup, resources);
        if (setupReady && renderer.TryDispatch(compute, resources)) {
            // 計測用の目印。CPU 側の処理時間をプロファイラーで見たとき、この描画の送信を区別できるようにする。
            const cpu_trace::SourceScope gpuDrawTrace(cpu_trace::Source::UNKNOWN, "GpuIndirect::NativeDraw");
            FBZZ_PROFILE_SCOPE("Render::GpuIndirect::NativeDraw");
            renderer.Submit(indirect, resources);
            return;
        }
    }

    // ここへ来たのは、範囲が失効している、または計算の記録に失敗した場合。間引きなしの代替描画を送る。
    const cpu_trace::SourceScope gpuFallbackTrace(cpu_trace::Source::UNKNOWN, "GpuIndirect::NativeFallback");
    FBZZ_PROFILE_SCOPE("Render::GpuIndirect::NativeFallback");
    renderer.Submit(fallback, resources);
}

/// @brief 計算の起動 → 描画先の切り替え → 合成の描画を順に記録する。
/// @note 計算を記録できなければ、古い結果を重ねないように描画先へ触れない。
void ComputeComposite(IRenderContext& renderer, ResourceManager& resources, const ComputeCall& compute,
    ResourceHandle<RenderTargetTag> target, const DrawCall& composite, ComputeCompositeReceipt* receipt)
{
    const bool recorded = renderer.TryDispatch(compute, resources);
    if (receipt) {
        receipt->recorded.store(recorded);
    }
    if (!recorded) {
        return;
    }
    renderer.SetRenderTarget(target, resources);
    renderer.Submit(composite, resources);
}

} // namespace native_command_execution
} // namespace fbzz::renderer
