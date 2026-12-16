/// @file    SceneMeshInputs.hpp
/// @brief   テストがシーンのメッシュ入力を値で受け取るための呼び出し口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include "../../../Engine/src/Rendering/Extraction/RenderSceneExtraction.hpp"

namespace fbzz::tests {

/// @brief 本体の BuildSceneMeshInputs を呼び、描画入力 (形状だけで、材質は含まない) を値で返す。
/// @param[in,out] scene 描画入力を集めるシーン。
/// @param[in] frameStamp 収集フレームの識別子。
/// @param[in] identityPalette 骨を持たない物体へ与える恒等パレット。
/// @param[in] rayTracingInputs true なら実験 RT 用の LOD 収集も行う。
/// @return 収集した描画入力。
[[nodiscard]] inline renderer::RenderInputs CollectSceneMeshInputs(
    scene::Scene& scene, uint64_t frameStamp,
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette = {}, bool rayTracingInputs = false)
{
    renderer::RenderInputs output;
    scene::render_extraction_detail::BuildSceneMeshInputs(output, scene, frameStamp,
        { .rayTracingInputs = rayTracingInputs, .identityPalette = identityPalette });
    return output;
}

} // namespace fbzz::tests
