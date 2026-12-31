/// @file    RayPathTracePass.hpp
/// @brief   Reference Path の光輸送と Progressive HDR 蓄積を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @pre state はパイプライン実行終了まで移動・破棄しない。Prepare が履歴 key と reset flag を確定済み。
/// @note RenderPassWith で書いたパス。Setup が自身のメンバー (パス資源) を読むので、Plan を持たず計画は省かない。
class RayPathTracePass final : public RenderPassWith<RayPathTracePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderViewLayout& layout; ///< ビューの解像度。
    };

    RayPathTracePass(RayPathViewResources& state, ResourceHandle<ShaderTag> shader)
        : m_state(state), m_shader(shader) {}
    std::string_view Name() const override { return passname::RAY_PATH_TRACE; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
private:
    RayPathViewResources& m_state;  ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader;  ///< パストレースのシェーダー。
};

FBZZ_DECLARE_PASS_WITH(RayPathTracePass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
