/// @file    RenderPassInputs.hpp
/// @brief   パスが読む入力データ。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Pipeline/Passes/Context/RenderExtensionDemands.hpp>
#include <Graphics/Renderer/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/View/Lighting/RenderEnvironment.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <Graphics/Effects/Animation/RenderSkinningInput.hpp>
#include <Graphics/RenderData/RenderInputsFwd.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief パスが読む入力データ (照明・不変シーン入力・スキニング要求・フレーム時刻)。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderPassInputs {
    std::shared_ptr<RenderLightingInput> lighting; ///< このビューと派生ビューが共有する照明入力。
    [[nodiscard]] RenderLightingInput& Lighting()
    {
        if (!lighting) {
            lighting = std::make_shared<RenderLightingInput>();
        }
        return *lighting;
    }
    [[nodiscard]] const RenderLightingInput& Lighting() const
    {
        static const RenderLightingInput empty{};
        return lighting ? *lighting : empty;
    }
    /// @note ホストが実験機能 (開発保留中の機能) のセッション許可を渡す。保存された描画要求や実機能力とは独立する。
    /// @see Docs/design/developer-mode.md
    bool experimentalFeaturesEnabled = false; ///< ホストが当該セッションで実験機能を許可したかどうか。
    /// @note 描画拡張が ContributeDemands で決めた値。パスは拡張の名前を知らず、この値だけを読む。
    RenderExtensionDemands extensionDemands; ///< 描画拡張が通常経路の処理へ求める要求。拡張が無ければ何も求めない。
    /// @note スキニング完了後に抽出し、派生ビューを含む記録終了まで共有する不変入力。
    std::shared_ptr<const renderer::RenderInputs> renderInputs; ///< 派生ビューのコマンド記録完了まで保持する、このフレームの不変シーン入力。
    /// @return 現在の公開入力の環境。入力がなければ既定値。参照は公開入力の差し替えをまたいで保持しない。
    [[nodiscard]] FBZZ_GRAPHICS_API const RenderEnvironmentInput& Environment() const;
    std::vector<RenderSkinningInput> skinningRequests; ///< スキニングパスが処理する姿勢・形状の要求列。
    std::vector<math::Matrix4> skinningMatrices; ///< 要求のオフセットから読むボーン行列列。
    uint64_t frameStamp = 0; ///< このビューが属する資源フレームの番号。
    float time = 0.0f; ///< 描画のアニメーションへ渡すシミュレーション経過時間 [s]。
    float deltaTime = 0.0f; ///< ゲーム時間での前回更新からの経過 [s]。
    float unscaledDeltaTime = 0.0f; ///< 時間倍率を適用しない前回更新からの経過 [s]。
};

}
