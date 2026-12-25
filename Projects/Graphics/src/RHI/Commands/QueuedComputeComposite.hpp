/// @file    QueuedComputeComposite.hpp
/// @brief   Value-owned compute and conditional composite without a producer receipt wait.
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <atomic>
#include <memory>

namespace fbzz::renderer {
class IRenderContext;
class ResourceManager;

/// @brief 計算と合成をまとめた記録が、最後に実行されたとき成功したかを、待たずに生産側へ伝える受領証。
/// @note 描画スレッドが実行のたびに書き、生産側は次の記録のときに読む。読めるのは多くの場合 1 フレーム前の結果で、今回の結果ではない。
/// @note 記録に失敗した計算の後では合成も行わないので、false は「描画先へ何も足していない」ことも表す。
struct ComputeCompositeReceipt {
    std::atomic<bool> recorded{true}; ///< 最後に実行した計算の記録が成功したか。まだ実行していなければ true。
};

namespace compute_composite_detail {
/// @brief 計算と、その結果を描画先へ重ねる描画を、切り離せない 1 つの記録として積む。
/// @param[in] renderer 記録先。
/// @param[in] resources ハンドルを解決する管理者。記録が完了するまで Submit と同じ寿命を持つこと。
/// @param[in] compute 先に行う計算。
/// @param[in] target 重ねる描画先。
/// @param[in] composite 計算の結果を重ねる描画。
/// @param[out] receipt 実行した結果を書く受領証。結果が要らなければ空。
/// @note 計算を記録できなければ描画先に触れない。呼び出し側は成否を待たない。
FBZZ_GRAPHICS_API void Submit(IRenderContext& renderer, ResourceManager& resources,
    const ComputeCall& compute, ResourceHandle<RenderTargetTag> target, const DrawCall& composite,
    std::shared_ptr<ComputeCompositeReceipt> receipt = {});
}
}
