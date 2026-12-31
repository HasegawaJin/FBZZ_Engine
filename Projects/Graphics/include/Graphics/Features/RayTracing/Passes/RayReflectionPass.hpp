/// @file    RayReflectionPass.hpp
/// @brief   GBuffer を起点に静的定数 PBR 表面の一段反射を生成する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <array>
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

/// @brief RayReflectionPass が使う資源と設定の一式。
struct RayReflectionPassInputs {
    RaySceneGpu scene; ///< GPU 側のシーン。
    ResourceHandle<ConstantBufferTag> constants; ///< 定数バッファ。
    ResourceHandle<ShaderTag> shader; ///< 反射のシェーダー。
    bool incomplete = false; ///< シーンが不完全か。
    RayReflectionLightingResources lighting{}; ///< 反射用のライティング資源。
    RayReflectionReconstructionViewResources* reconstruction = nullptr; ///< 再構築資源 (非所有)。使わなければ nullptr。
    ResourceHandle<TextureTag> halfRaw{}; ///< 半解像度の生の反射結果。
    bool screenFirstReflection = false; ///< 画面空間の反射結果 (SSR) を先に使う計画か。Setup が SSR_RESULT を読むかを決める (ビューの計画からパスの構築時に写す)。
    std::array<bool, 2> probeVisibility{}; ///< ライトプローブ可視性テクスチャが使えるか (内側・外側の順)。Setup が申告する読み取りを決める (ビューの環境からパスの構築時に写す)。
};

/// @note 能力・表面・照明の被覆はパイプライン側で検証する。miss と未対応ヒットの alpha は 0。
/// @note RenderPassWith で書いたパス。Setup が自身のメンバー (照明資源・再構築資源・シーン) を読むので、Plan を持たず計画は省かない。
/// @note そのため、Setup が読むビューの計画 (SSR を先に使うか・プローブ可視性) は構築時にメンバーへ写してある。
class RayReflectionPass final : public RenderPassWith<RayReflectionPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderViewLayout& layout; ///< ビューの解像度と TAA ジッター。
        const RenderPassInputs& passInputs; ///< 照明 (主光源・環境光)・フレーム番号。
        const RenderScreenSpaceState& screenSpace; ///< 反射の解決を画面空間以外が担うか、SSR を先に使うか。
        const HybridQualitySettings& hybrid; ///< Hybrid 描画の品質設定 (サンプル数・最大距離・ガラス)。
        const RenderViewResources& view; ///< ビュー専用の資源。拡張グラフィックスの定数バッファ (b8) を読む。
    };

    explicit RayReflectionPass(const RayReflectionPassInputs& inputs)
        : m_scene(inputs.scene), m_constants(inputs.constants), m_shader(inputs.shader), m_incomplete(inputs.incomplete),
          m_lighting(inputs.lighting), m_reconstruction(inputs.reconstruction), m_halfRaw(inputs.halfRaw),
          m_screenFirstReflection(inputs.screenFirstReflection), m_probeVisibility(inputs.probeVisibility) {}
    std::string_view Name() const override { return passname::RAY_REFLECTION; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
private:
    RaySceneGpu m_scene;  ///< GPU 側のシーン。
    ResourceHandle<ConstantBufferTag> m_constants;  ///< 定数バッファ。
    ResourceHandle<ShaderTag> m_shader;  ///< 反射のシェーダー。
    bool m_incomplete = false;  ///< シーンが不完全か。
    RayReflectionLightingResources m_lighting;  ///< 反射用のライティング資源。
    RayReflectionReconstructionViewResources* m_reconstruction = nullptr;  ///< 再構築資源 (非所有)。使わなければ nullptr。
    ResourceHandle<TextureTag> m_halfRaw;  ///< 半解像度の生の反射結果。
    bool m_screenFirstReflection = false;  ///< 画面空間の反射結果 (SSR) を先に使う計画か。
    std::array<bool, 2> m_probeVisibility{};  ///< ライトプローブ可視性テクスチャが使えるか (内側・外側の順)。
};

FBZZ_DECLARE_PASS_WITH(RayReflectionPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
