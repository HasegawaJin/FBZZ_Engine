/// @file    SkinningPreparedOutput.hpp
/// @brief   需要経路が所有する変形チケットの公開状態。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>

#include <Core/Util/ExternalCallbackBoundary.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <memory>
#include <vector>

namespace fbzz::asset { struct Model; }
namespace fbzz::renderer {
class PreparedSkinningTicket;
struct RenderPassOutputs;
}

namespace fbzz::scene {
class GameObject;
struct RenderViewInputs;
struct AnimatorComponent;
struct SkinnedMeshRenderer;

namespace skinning_demand_detail {

/// @note 元のディスパッチ境界で確定したチケットだけを外部コールバック前に完了する。
struct GpuOutputDemandState {
    struct Publication {
        EntityID owner = EntityID::INVALID;
        uint64_t lifetime = 0, generation = 0;
        const asset::Model* model = nullptr;
        std::shared_ptr<renderer::PreparedSkinningTicket> ticket;
        uint64_t vertices = 0;
        uint32_t dispatches = 0;
        bool submitted = false;
    };
    GpuOutputDemandState(RenderViewInputs& value, renderer::RenderPassOutputs& output);
    static bool BeforeCallback(void* value);
    bool SubmitTicket(const std::shared_ptr<renderer::PreparedSkinningTicket>& ticket);
    bool Complete();

    RenderViewInputs& context;
    renderer::RenderPassOutputs& out; ///< 実行で確定した統計の書き込み先。
    std::vector<Publication> publications;
    std::vector<std::shared_ptr<const renderer::RenderInputs>> retiredSnapshots;
    bool cancelled = false, committed = false;
    core::ExternalCallbackScope observer;
};

[[nodiscard]] GpuOutputDemandState* FindGpuOutputDemand(const RenderViewInputs& context);
[[nodiscard]] bool NeedsCurrentOutput(const RenderViewInputs& context, GameObject& object,
    const SkinnedMeshRenderer& skin, const AnimatorComponent* animator);

}
}
