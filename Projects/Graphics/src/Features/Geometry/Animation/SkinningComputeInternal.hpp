/// @file    SkinningComputeInternal.hpp
/// @brief   スキニングの入口 (SkinningComputePass) とバッチ実行 (SkinningBatchDispatch) が共有する、src 内部だけの型と関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/RHI/Geometry/SkinningTrace.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::renderer {
class IRenderContext;
class IRenderResourceOperations;
class ResourceManager;
}

namespace fbzz::renderer::skinning_detail {

/// 計測用のカウンターへのポインター。スレッドごとに持ち、計測を有効にしたスレッドだけが値を持つ。
extern thread_local skinning_trace_detail::RequestCounters* s_skinningWorkTrace;

struct SkinningBatchCache;

/// @brief この ResourceManager 用の CPU 側キャッシュ (パレットと行のプール) を取得する。無ければ作る。
std::shared_ptr<SkinningBatchCache> AcquireSkinningBatchCache(IRenderContext& facade, IRenderResourceOperations& operations, ResourceManager& resources);

/// @brief 1 回のバッチ処理に必要な入力・資源・結果をまとめた構造体。描画スレッドへ渡すので、値のコピーかハンドルだけを持つ (呼び出し元の文脈への参照は持たない)。
struct SkinningBatchWork {
    std::vector<RenderSkinningInput> requests;  ///< スキニング要求の列。
    std::vector<math::Matrix4> matrices;  ///< 要求ごとの骨行列。
    ResourceHandle<ShaderTag> computeShader, batchShader;  ///< スキニングのコンピュートシェーダーとバッチ用シェーダー。
    ResourceHandle<ConstantBufferTag> constants;  ///< 定数バッファ。
    std::shared_ptr<SkinningBatchCache> cache;  ///< 所有するスキニング資源のキャッシュ。
    RenderSkinningBatchReceipt receipt;  ///< 処理結果の受領情報。
    uint64_t vertices = 0, paletteBytes = 0;  ///< 処理した頂点数と骨パレットの転送バイト数。
    uint32_t dispatches = 0, paletteUploads = 0;  ///< Dispatch 回数と骨パレットの転送回数。
    bool traceEnabled = false;  ///< 計測を有効にするか。
    skinning_trace_detail::RequestCounters trace;  ///< 計測カウンター。
};

/// @brief この ResourceManager 用のキャッシュを登録表から外し、持っているバッファの返却を予約する。
void ReleaseSkinningBatchCache(ResourceManager& resources);

/// @brief 描画処理と同じ直列の列で、実行前の骨パレットと行の貸出本数を記録または復元する。
/// @param[in,out] resources スキニングを実行している管理器。
/// @param[in] restore true なら追加分を回収、false なら既存の本数を記録する。
void UpdateTransientSkinningPools(ResourceManager& resources, bool restore);

/// @brief バッチの本体。資源操作用の直列の列 (ExecuteResourceOperation) の中で呼ぶ。
/// @param[in,out] work 入力と、結果 (受領票・集計) の置き場所。
/// @param[in,out] facade Dispatch を積む窓口。
/// @param[in,out] resources バッファの照会と更新に使う資源管理元。
void RunSkinningBatch(SkinningBatchWork& work, IRenderContext& facade, ResourceManager& resources);

/// @brief 描画スレッドで数えた計測値を、呼び出し元の計測カウンターへ足し込む。
void AddSkinningCounters(skinning_trace_detail::RequestCounters& destination, const skinning_trace_detail::RequestCounters& source);

} // namespace fbzz::renderer::skinning_detail
