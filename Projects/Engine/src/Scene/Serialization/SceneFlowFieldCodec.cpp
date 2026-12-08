/// @file    SceneFlowFieldCodec.cpp
/// @brief   流れの場 Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneFlowFieldCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>

namespace fbzz::scene::scene_codec {

using util::ArrToVec3;

void ReadFlowFieldComponent(GameObject& go, const toml::table& goTbl)
{
    const auto* fieldTbl = goTbl["FlowField"].as_table();
    if (fieldTbl == nullptr) {
        return;
    }
    FlowField component{};
    DeserializeReflected(*fieldTbl, component);
    if (component.forces.empty()) {
        return;
    }
    go.AddComponent<FlowField>(std::move(component));
}

} // namespace fbzz::scene::scene_codec
