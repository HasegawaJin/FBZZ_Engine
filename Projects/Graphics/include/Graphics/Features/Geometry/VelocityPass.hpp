/// @file    VelocityPass.hpp
/// @brief   速度バッファを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
namespace fbzz::renderer {
/// @brief 動いた物体・繊維・配置物の速度 (モーションベクター) を速度バッファへ描くパス。TAA とモーションブラーが読む。
/// @note RenderPassWith で書いたパス。Setup は部品を読まないので Plan は無い。
class VelocityPass final : public RenderPassWith<VelocityPass> {
public:
    using Inputs = GeometryPassInputs;

    std::string_view Name() const override { return "Velocity"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(VelocityPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
