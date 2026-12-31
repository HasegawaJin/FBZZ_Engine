/// @file    RayGameReconstructionPass.hpp
/// @brief   Game 輸送成分の境界検証付き時間・空間再構成。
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

/// @note 空間処理後の表示を RAW/reference 履歴へ書き戻さない。履歴表は SRV/UAV を別実体にする。
/// @note RenderPassWith で書いたパス。Setup が自身のメンバー (空間段か) を読むので、Plan を持たず計画は省かない。
class RayGameReconstructionPass final : public RenderPassWith<RayGameReconstructionPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderViewLayout& layout; ///< ビューの解像度。
        const RenderPassInputs& passInputs; ///< 描画入力。履歴へ控えるフレーム番号を読む。
    };

    RayGameReconstructionPass(RayPathViewResources& state, ResourceHandle<ShaderTag> shader, bool spatial)
        : m_state(state), m_shader(shader), m_spatial(spatial) {}
    std::string_view Name() const override { return m_spatial ? passname::RAY_GAME_SPATIAL : passname::RAY_GAME_TEMPORAL; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
private:
    RayPathViewResources& m_state;  ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader;  ///< 再構築のシェーダー。
    bool m_spatial = false;  ///< 空間フィルターを使うか。
};

FBZZ_DECLARE_PASS_WITH(RayGameReconstructionPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
