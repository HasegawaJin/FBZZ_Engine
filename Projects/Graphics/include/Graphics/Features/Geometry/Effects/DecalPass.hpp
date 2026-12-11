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
/// @note RenderPassWith で書いたパス。Setup は部品を読まないので Plan は無い。
class DecalPass final : public RenderPassWith<DecalPass> {
public:
    using Inputs = GeometryPassInputs;

    std::string_view Name() const override { return "Decal"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DecalPass, FBZZ_GRAPHICS_API);
}
