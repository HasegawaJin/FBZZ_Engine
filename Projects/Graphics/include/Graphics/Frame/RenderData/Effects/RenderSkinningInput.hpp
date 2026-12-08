/// @file    RenderSkinningInput.hpp
/// @brief   解決済みバッファへの GPU スキニング要求。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <vector>
namespace fbzz::renderer {
struct RenderSkinningInput {
    ResourceHandle<StructuredBufferTag> sourceVertices;  ///< スキニング前の頂点。
    ResourceHandle<StructuredBufferTag> bonePalette;  ///< ボーンパレット。
    ResourceHandle<BufferTag> outputVertices;  ///< スキニング後の頂点の出力先。
    uint32_t vertexCount = 0;  ///< 処理する頂点数。
    uint32_t boneOffset = 0; ///< ビューが所有する骨行列の連続バッファで、この骨パレットが始まる添字。
    uint32_t boneCount = 0; ///< 範囲内の骨行列数。0 なら独立した骨パレットを使う。
    bool gpuBonePalette = false; ///< true なら外部 GPU パレットの指定範囲を読み、CPU からの行列転送を省く。
};
/// @note バージョンが示すのは、DIRECT キュー向けの書き込みを CPU が記録し終えたこと。GPU フェンスの完了や CPU 更新の受理とは独立する。
struct RenderSkinningWriteReceipt {
    ResourceHandle<BufferTag> output;  ///< 書き込んだ出力バッファ。
    uint64_t previousVersion = 0, resultingVersion = 0;  ///< 書き込み前と書き込み後のバージョン。
    bool recorded = false;  ///< 書き込みを記録できたか。
    bool deformedInstancingReady = false; ///< このビューで、GPU 書き込み可能な有効出力を最初に順序付きの Add が解決したときに立つ。
};
/// @note 資源管理インスタンス、資源の世代、呼び出し元の現在のシーン所有者が一致した場合だけ、所有経路の結果を使う。
struct RenderSkinningBatchReceipt {
    uint64_t resourceInstance = 0, resourceFrame = 0;  ///< 資源の管理インスタンスとフレームの識別子。
    ResourceEpoch resourceEpoch; ///< 結果を作った時点の ResourceManager の世代。
    bool ownedPath = false;  ///< 所有バッチの経路で処理したか。
    std::vector<RenderSkinningWriteReceipt> writes;  ///< バッチ内の書き込みごとの受領情報。
};
}
