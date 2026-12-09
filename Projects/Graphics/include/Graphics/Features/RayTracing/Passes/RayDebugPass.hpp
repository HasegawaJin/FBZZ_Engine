/// @file    RayDebugPass.hpp
/// @brief   カメラレイの距離・幾何法線・完全な object ID の診断表示。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp>

namespace fbzz::renderer {
class Camera;
/// @note LAYOUT: RayDebug.cs.hlsl b0。right/up の w は投影面の半幅/半高さ。
struct RayDebugConstants {
    math::Vector4 cameraPosition;  ///< カメラの位置。
    math::Vector4 cameraRight;  ///< カメラの右方向 (w=投影面の半幅)。
    math::Vector4 cameraUp;  ///< カメラの上方向 (w=投影面の半高さ)。
    math::Vector4 cameraForward;  ///< カメラの前方向。
    uint32_t width = 0;  ///< 出力の幅 [px]。
    uint32_t height = 0;  ///< 出力の高さ [px]。
    uint32_t mode = 0;  ///< デバッグ表示のモード。
    uint32_t instanceCount = 0;  ///< シーンのインスタンス数。
    uint32_t orthographic = 0;  ///< 正射影なら 1。
    uint32_t incomplete = 0;  ///< シーンが不完全なら 1。
    float nearDistance = 0;  ///< 近平面の距離 [m]。
    float farDistance = 0;  ///< 遠平面の距離 [m]。
};
static_assert(sizeof(RayDebugConstants) == 96);
/// @note 一般 VP 逆行列の特異判定と遠方面の斉次除算を避け、Camera と同じ投影パラメーターを使う。
/// @see https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models §5.2 Orthographic / Perspective cameras
[[nodiscard]] FBZZ_GRAPHICS_API bool MakeRayDebugCameraConstants(const Camera& camera, RayDebugConstants& output);

class RayDebugPass final : public IRenderPass {
public:
    RayDebugPass(const RaySceneGpu& scene, ResourceHandle<ConstantBufferTag> constants,
        ResourceHandle<ShaderTag> shader, bool incomplete)
        : m_scene(scene), m_constants(constants), m_shader(shader), m_incomplete(incomplete) {}
    std::string_view Name() const override { return "RayDebug"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs&) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
private:
    RaySceneGpu m_scene;  ///< GPU 側のシーン。
    ResourceHandle<ConstantBufferTag> m_constants;  ///< 定数バッファ。
    ResourceHandle<ShaderTag> m_shader;  ///< デバッグ描画のシェーダー。
    bool m_incomplete = false;  ///< シーンが不完全か。
};

class RayDebugCopyPass final : public IRenderPass {
public:
    RayDebugCopyPass(std::string outputName, ResourceHandle<ShaderTag> shader,
        ResourceHandle<PipelineStateTag> state) : m_outputName(std::move(outputName)), m_shader(shader), m_state(state) {}
    std::string_view Name() const override { return "RayDebugCopy"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs&) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
private:
    std::string m_outputName;  ///< 出力するリソース名。
    ResourceHandle<ShaderTag> m_shader;  ///< 合成用シェーダー。
    ResourceHandle<PipelineStateTag> m_state;  ///< 合成用パイプライン状態。
};
} // namespace fbzz::renderer
