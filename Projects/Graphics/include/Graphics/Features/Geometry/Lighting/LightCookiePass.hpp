/// @file    LightCookiePass.hpp
/// @brief   ライト Cookie をアトラスへ焼くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ReleaseLightCookieCache();

/// @brief ライト Cookie (ライトの前に置く模様入りのマスク画像) をアトラスのタイルへ焼くパス。
/// @note RenderPassWith で書いたパス。焼き直しが要るか (前回焼いた内容との違い) はパスの外の記録で決まり、Plan の部品に置けないので Plan を持たない。
/// @note IsEnabled は毎フレーム Inputs から «焼き直しが要るか» を判断し、要らないフレームはパスをグラフへ載せない (アトラスへ書くと申告しない)。
/// @note これで、焼かないフレームにアトラスを描画先へ切り替えて読み取りへ戻すバリアが出ない。
class LightCookiePass final : public RenderPassWith<LightCookiePass> {
public:
    /// @brief 判断 (IsEnabled) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderPassInputs& passInputs; ///< 焼く Cookie の一覧 (lightCookieViews)。
        const ShadowResources& shadow; ///< 転写用のシェーダーと定数バッファー。
        const CommonRenderResources& common; ///< 転写に使う PSO (postprocPSO)。
        const RenderPassResourceAccess& access; ///< アトラスがこのフレームのグラフにあるか (登録簿) を調べる。
    };

    std::string_view Name() const override { return "LightCookie"; }
    /// @brief このフレームにアトラスを焼き直すか。Cookie が無い・描く道具がそろわない・前回と同じ内容、のどれかなら false。
    FBZZ_GRAPHICS_API bool IsEnabled(const Inputs& in) const;
    /// @brief アトラスへ書くと申告する。IsEnabled が true のフレームだけ呼ばれる。
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(LightCookiePass, FBZZ_GRAPHICS_TEMPLATE_API);
}
