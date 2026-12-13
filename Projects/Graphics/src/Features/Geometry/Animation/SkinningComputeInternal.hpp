/// @file    SkinningComputeInternal.hpp
/// @brief   スキニングの標準経路と所有経路が共有する、src 内部だけの型・計測の受け口・検証関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/SkinningTrace.hpp>
#include "../../../RHI/Geometry/OwnedSkinningBatch.hpp"
#include <Core/Logger/Logger.hpp>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

namespace fbzz::renderer::skinning_detail {

/// 計測用のカウンターへのポインター。スレッドごとに持ち、計測を有効にしたスレッドだけが値を持つ。
extern thread_local skinning_trace_detail::RequestCounters* s_skinningWorkTrace;

/// @brief 1 回のバッチ Dispatch で、メッシュ 1 体ぶんの処理内容を表す行。シェーダー側の構造体と同じ並びで、16 バイト固定。
struct SkinningRow {
    uint32_t boneOffset, outputIndex, boneCount, padding;  ///< 骨パレットの先頭位置・出力の番号・骨数・詰め物。
};
static_assert(sizeof(SkinningRow) == 16);

/// @brief 行データ用バッファを作るファクトリー。作成の試行と成功を数えるために、標準のファクトリーを包んでいる。
/// @note 元のファクトリーをそのまま呼び、作成の回数は実際の Create 呼び出しの場所で数える (プールの大きさからの推測はしない)。
struct SkinningRowBufferFactory {
    static constexpr size_t kMinCapacity=detail::DynamicBufferFactory<StructuredBufferTag>::kMinCapacity;  ///< 行データを置く動的バッファの最小容量 (要素数)。
    static ResourceHandle<StructuredBufferTag> Create(ResourceManager& resources,size_t capacity,uint32_t stride,Where where)
    {
        auto* trace=s_skinningWorkTrace;
        if (trace) {
            ++trace->backendRowPoolCreateAttempts;
        }
        const auto handle=detail::DynamicBufferFactory<StructuredBufferTag>::Create(resources,capacity,stride,where);
        if (trace && handle.IsValid()) {
            ++trace->backendRowPoolCreateSuccesses;
        }
        return handle;
    }
};

/// 組分けのキー。「同じ入力頂点・同じ頂点数・同じパレット」の要求は同じ組になり、組ごとに 1 回の Dispatch で複数のメッシュを Y 方向に並べて処理する。
using SkinningGroupKey = std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,uint32_t>;

/// @brief スキニング要求の頂点範囲とボーンパレットを実行直前に検証する。
/// @param[in] input スキニングに使う頂点・出力バッファとパレットの範囲。
/// @param[in,out] resources バッファの照会と、必要なら出力 UAV の取得に使う資源管理元。
/// @param[in] matrices GPU パレットを直接使わない要求のための CPU 側行列。
/// @return 入力を読み取れ、出力へ指定の頂点数を書き込める場合は true。
bool ValidRequest(const RenderSkinningInput& input, ResourceManager& resources,
    std::span<const math::Matrix4> matrices);

/// @brief 要求とそのパレットから、組分けのキーを作る。
SkinningGroupKey MakeSkinningGroupKey(const RenderSkinningInput& input, ResourceHandle<StructuredBufferTag> palette);

/// @brief 要求を単独で Dispatch するしかないか。シェーダーやパレットが無い・骨が無い・頂点数が 1 回の Dispatch の X 方向の上限を超える要求。
/// @note 頂点数の上限 65535 * 64 は、Dispatch の X 方向のグループ数の上限から来ている。
bool NeedsSingleDispatch(const RenderSkinningInput& input, ResourceHandle<ShaderTag> shader, ResourceHandle<StructuredBufferTag> palette);

struct OwnedSkinningCache;

/// @brief 所有経路用のキャッシュを取得する (無ければ作る)。
std::shared_ptr<OwnedSkinningCache> AcquireOwnedSkinningCache(IRenderContext& facade, IRenderResourceOperations& operations, ResourceManager& resources);

/// @brief 所有経路で 1 回のバッチ処理に必要な入力・資源・結果をまとめた構造体。作業スレッドへ渡すので、値のコピーかハンドルだけを持つ (描画スレッドの文脈への参照は持たない)。
struct OwnedSkinningWork {
    std::vector<RenderSkinningInput> requests;  ///< スキニング要求の列。
    std::vector<math::Matrix4> matrices;  ///< 要求ごとの骨行列。
    ResourceHandle<ShaderTag> computeShader, batchShader;  ///< スキニングのコンピュートシェーダーとバッチ用シェーダー。
    ResourceHandle<ConstantBufferTag> constants;  ///< 定数バッファ。
    std::shared_ptr<OwnedSkinningCache> cache;  ///< 所有するスキニング資源のキャッシュ。
    RenderSkinningBatchReceipt receipt;  ///< 処理結果の受領情報。
    uint64_t vertices = 0, paletteBytes = 0;  ///< 処理した頂点数と骨パレットの転送バイト数。
    uint32_t dispatches = 0, paletteUploads = 0;  ///< Dispatch 回数と骨パレットの転送回数。
    bool traceEnabled = false;  ///< 計測を有効にするか。
    skinning_trace_detail::RequestCounters trace;  ///< 計測カウンター。
};

void ReleaseOwnedSkinningCache(ResourceManager& resources);

/// @brief 描画処理と同じ直列の列で、実行前の骨パレットと行の貸出本数を記録または復元する。
/// @param[in,out] resources スキニングを実行している管理器。
/// @param[in] restore true なら追加分を回収、false なら既存の本数を記録する。
void UpdateTransientSkinningPools(ResourceManager& resources, bool restore);

void RunOwnedSkinningWork(OwnedSkinningWork& work, IRenderContext& facade, ResourceManager& resources);

void AddOwnedSkinningCounters(skinning_trace_detail::RequestCounters& destination, const skinning_trace_detail::RequestCounters& source);

} // namespace fbzz::renderer::skinning_detail
