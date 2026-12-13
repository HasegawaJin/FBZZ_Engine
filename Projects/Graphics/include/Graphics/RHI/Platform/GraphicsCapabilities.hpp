/// @file    GraphicsCapabilities.hpp
/// @brief   描画バックエンドに依存しない GPU の機能対応。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <cstdint>

namespace fbzz::renderer {

/// @note 実機の対応だけを表し、シェーダー・資源・描画パスの準備成功は含まない。
/// @note 未初期化・終了済み・能力不明では全機能を非対応として返す。
struct GraphicsCapabilities {
    bool bindless = false;  ///< bindless リソースを使えるか。
    bool inlineRayQuery = false;  ///< インライン RayQuery を使えるか。
    bool rayTracingPipeline = false;  ///< レイトレーシングパイプラインを使えるか。
    bool depthRegionClear = false;  ///< 深度の部分領域クリアを使えるか。
    uint8_t viewInstancingTier = 0; ///< ビューインスタンシングの機能レベル。0 は未対応。
    bool asyncComputeQueue = false; ///< 描画と並べて計算を走らせるコンピュートキューを使えるか。作れない機械と FBZZ_ASYNC_COMPUTE=0 では false。
};

}
