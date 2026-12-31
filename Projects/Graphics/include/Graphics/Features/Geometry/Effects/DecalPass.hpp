/// @file    DecalPass.hpp
/// @brief   デカールを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
namespace fbzz::renderer {
/// @brief デカール (壁や床などへ貼る絵やひび割れ) を HDR バッファーへ重ねて描くパス。
/// @note RenderPassWith で書いたパス。Setup はシーンのデカールの一覧 (Plan の部品に置けない) を読むので、Plan を持たず Inputs で申告する。
class DecalPass final : public RenderPassWith<DecalPass> {
public:
    using Inputs = GeometryPassInputs;

    std::string_view Name() const override { return "Decal"; }
    /// @brief デカール用の深度を読み、HDR を読み書きすると申告する。受けるレイヤーを絞るデカールがあるときだけ、レイヤーのマスクも書くと申告する。
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Inputs& in) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DecalPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
