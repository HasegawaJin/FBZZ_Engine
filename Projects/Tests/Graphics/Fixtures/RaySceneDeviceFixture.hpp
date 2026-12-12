/// @file    RaySceneDeviceFixture.hpp
/// @brief   RT のテストが、手で組んだビューの入力からシーン単位の準備の窓口 (RaySceneDevice) を作る補助。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp>

namespace fbzz::renderer_test {

/// @brief 拡張のフック (RayTracingRenderExtension::PrepareView) と同じ形で、ビューの入力からシーン単位の準備の窓口を作る。
/// @param[in,out] context 準備するビューの入力。構築のグラフはこの入力の上で入れ子に実行する。窓口より長く生きること。
/// @return context の今の値 (フレーム番号・実験機能の許可・能力) を写した窓口。context の値を変えたら作り直すこと。
[[nodiscard]] inline renderer::RaySceneDevice RaySceneDeviceFor(renderer::RenderViewInputs& context)
{
    return renderer::RaySceneDevice{renderer::ViewCore{context},
        [&context](renderer::RenderPipeline& graph, bool measureGpu) { return graph.ExecuteNested(context, measureGpu); }};
}

} // namespace fbzz::renderer_test
