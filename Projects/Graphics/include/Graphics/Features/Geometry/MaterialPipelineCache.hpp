/// @file    MaterialPipelineCache.hpp
/// @brief   材質と影の描画パイプラインの一時利用を管理する。
/// @author  Hasegawa Jin
/// @date    2026-12-13
#pragma once
#include <Graphics/Api.hpp>

namespace fbzz::renderer {

class ResourceManager;

/// @brief これ以降に新しく作る材質・影の PSO を一時利用として記録する。開始済みなら何もしない。
/// @param[in,out] resources 対象の管理器。既存の PSO は引き続き共有する。
/// @note 描画フレームの外で呼ぶ。期間中のデバイス再作成でも記録を継続する。
FBZZ_GRAPHICS_API void BeginTransientMaterialPipelines(ResourceManager& resources);

/// @brief 一時利用中に作った PSO だけを返す。開始前や終了後に呼んでも何もしない。
/// @param[in,out] resources 開始時と同じ管理器。
/// @note 一時 PSO を参照する描画の処理が終わった後、描画フレームの外で呼ぶ。
FBZZ_GRAPHICS_API void EndTransientMaterialPipelines(ResourceManager& resources);

} // namespace fbzz::renderer
