/// @file    ShadowCascadeDebugPass.hpp
/// @brief   影のカスケードを、不透明物の全体へ色分けして重ねる診断のパス。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

/// @brief 不透明物が出そろった HDR へ、画素ごとに使うカスケードの色を掛ける。
/// @note 材質のシェーダーに色を掛けさせると、材質ごとに実装の有無が分かれる。深度から位置を復元して 1 か所で掛け、
/// @note Forward・Deferred・利用者が書いた材質のどれで描いた面も同じ色分けにする。
class ShadowCascadeDebugPass final : public RenderPassWith<ShadowCascadeDebugPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const ShadowSettings& shadow; ///< 色分け表示を有効にするかと、カスケードの数。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・申告した資源の取得。
        const CommonRenderResources& common; ///< カメラの定数バッファ、全画面描画の PSO、写し戻しのシェーダー。
    };

    std::string_view Name() const override { return "ShadowCascadeDebug"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ShadowCascadeDebugPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
