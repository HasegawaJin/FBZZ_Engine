/// @file    BoneBakeSkinning.hpp
/// @brief   シーン所有のボーンベイクを既存の独立したスキニング要求に解決する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <cstdint>
#include <span>
namespace fbzz::asset { struct Model; }
namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {
struct RenderViewInputs;
struct BoneBakeRuntime;
struct BoneBakeSkinRequest {
    uint32_t requestIndex = 0;
    BoneBakeRuntime* runtime = nullptr;
    const asset::Model* model = nullptr;
    EntityID animatorEntity = EntityID::INVALID;
    uint64_t animatorLifetime = 0;
};
/// @note 再生が成功するまで CPU パレットを保持し、成功後に不要となった行列転送を除く。
FBZZ_ENGINE_API void PrepareBakedSkinningRequests(RenderViewInputs& context, renderer::RenderPassOutputs& out, std::span<const BoneBakeSkinRequest> requests);
/// @brief この ResourceManager のボーンベイク再生資源を返す。持ち主が無ければ何もしない。
/// @param[in,out] resources 返却先。
FBZZ_ENGINE_API void ReleaseBoneBakeSkinningCaches(renderer::ResourceManager& resources);
}
