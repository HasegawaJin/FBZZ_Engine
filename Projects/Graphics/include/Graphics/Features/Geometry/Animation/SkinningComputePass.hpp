/// @file    SkinningComputePass.hpp
/// @brief   スキニング要求の計算とキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
namespace fbzz::renderer {

/// @brief スキニング要求を、コンピュートシェーダーで 1 フレームに 1 回だけ計算するパス。計算結果は各パスが共有する。
/// @note RenderPassWith で書いたパス。読む部品は Inputs の宣言に並ぶものだけ。計画で読むものが無いので Plan は持たない。
class SkinningComputePass final : public RenderPassWith<SkinningComputePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画・コンピュートの記録、資源の更新、記録と直列化が要る資源操作、描画機能の能力。
        const RenderPassInputs& passInputs; ///< スキニング要求の列とボーン行列列。
        const SkinningComputeResources& skinning; ///< コンピュートスキニングのシェーダーと定数バッファ。
    };

    std::string_view Name() const override { return "SkinningCompute"; }
    bool AllowCulling() const override { return false; }
    void Setup(PassBuilder&) const {}
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SkinningComputePass, FBZZ_GRAPHICS_API);

/// @brief グラフの外 (フレームの描画準備中) からスキニング要求を実行する。パスと同じ部品を ctx から取り出して実行する。
/// @param[in] ctx このビューの入力。
/// @param[in,out] out 実行済みの印・受領票・統計の出力先。
FBZZ_GRAPHICS_API void ExecuteSkinningRequests(const RenderViewInputs& ctx, RenderPassOutputs& out);
/// @brief バッチ化したスキニングに使うシェーダーを返す。
/// @param[in] info 描画機能の能力 (bindless が使えるか) を読む窓口。
/// @param[in,out] resources シェーダーの持ち主を引き、読み込み済みか確かめる資源管理元。
/// @return バッチ化が無効か、バックエンドまたはシェーダーが bindless 出力行を読めない場合は無効ハンドル。
FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> ResolveSkinningBatchShader(const IRendererInfo& info, ResourceManager& resources);
/// @note 提出済みのフレーム処理の完了後、シーンのスキニングキャッシュを破棄する前に呼ぶ。
FBZZ_GRAPHICS_API void ReleaseSkinningRequestCaches(ResourceManager& resources);
}
