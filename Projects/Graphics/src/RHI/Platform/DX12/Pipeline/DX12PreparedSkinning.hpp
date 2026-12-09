/// @file    DX12PreparedSkinning.hpp
/// @brief   専用 DIRECT 列と世代別頂点出力を保持する内部 backend。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#pragma once
#include <Graphics/Api.hpp>
#include "../../../Geometry/PreparedSkinningBackend.hpp"

namespace fbzz::renderer {
class DX12Context;
class DX12PsoCache;
class DX12StateTracker;
class DX12PreparedSkinningPool;
FBZZ_GRAPHICS_API std::shared_ptr<DX12PreparedSkinningPool> CreatePreparedSkinningPool(DX12Context& context);
FBZZ_GRAPHICS_API void StopPreparedSkinningPool(const std::shared_ptr<DX12PreparedSkinningPool>& pool);
FBZZ_GRAPHICS_API void BeginPreparedSkinningFrame(const std::shared_ptr<DX12PreparedSkinningPool>& pool);
FBZZ_GRAPHICS_API void EndPreparedSkinningFrame(const std::shared_ptr<DX12PreparedSkinningPool>& pool, uint64_t actualFence);
/// @brief PrepareDX12Skinning が使う描画側の持ち物への参照をまとめた束。いずれも呼び出しの間だけ有効。
struct DX12PreparedSkinningRefs {
    const std::shared_ptr<DX12PreparedSkinningPool>& pool;  ///< 作業枠 (スロット) のプール。
    DX12Context& context;  ///< D3D12 のデバイス・フレーム同期・ディスクリプターを持つコンテキスト。
    DX12PsoCache& pipelines;  ///< コンピュート PSO とルートシグネチャのキャッシュ。
    DX12StateTracker& tracker;  ///< リソース状態の追跡器。
    ResourceManager& resources;  ///< 頂点バッファなどのリソース管理。
};
FBZZ_GRAPHICS_API std::unique_ptr<prepared_skinning_detail::NativeWork> PrepareDX12Skinning(
    const DX12PreparedSkinningRefs& refs, ResourceHandle<ShaderTag> shaderHandle,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices);
} // namespace fbzz::renderer
