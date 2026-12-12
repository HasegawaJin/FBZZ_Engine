/// @file    RayPathOutputPasses.cpp
/// @brief   パストレースの結果を HDR へ書き出す 2 つのパス (色の全画素への転写と、一次ヒットの深度での解決)。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include "RayPathOutputPasses.hpp"
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>

namespace fbzz::renderer {

void RayPathColorPass::Setup(PassBuilder& builder) const
{
    // パストレースの色を読み、HDR の全画素を書く。
    builder.Read(resname::RAY_PATH_RESULT);
    builder.Write(resname::HDR);
}

void RayPathColorPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // HDR を不透明の黒で塗ってから、トレースが成功していればパストレースの色を全画素へ写す。
    // 失敗したフレームは黒のまま残し、前フレームの色を見せない。
    auto& commands = in.core.Commands();
    commands.SetRenderTarget(resources.Target(resname::HDR), in.core.Resources());
    commands.Clear({0, 0, 0, 1});
    if (!m_state.dispatchSucceeded) {
        return;
    }
    // 頂点 3 つで画面を覆う 1 枚の三角形を描き、各画素でパストレースの色を読む。
    DrawCall draw;
    draw.shader = m_shader;
    draw.pipelineState = m_pipelineState;
    draw.vertexCount = 3;
    draw.textures[srv::RAY_RESOLVE_RADIANCE] = resources.Texture(resname::RAY_PATH_RESULT);
    commands.Submit(draw, in.core.Resources());
}

void RayPathResolvePass::Setup(PassBuilder& builder) const
{
    // 色と一次ヒットの面を読み、色の転写を済ませた HDR を読み書きする (読み書きで申告するので転写の後に並ぶ)。
    builder.Read(resname::RAY_PATH_RESULT);
    builder.Read(resname::RAY_PATH_SURFACE);
    builder.ReadWrite(resname::HDR);
}

void RayPathResolvePass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // トレースが成功したフレームだけ、一次ヒットの深度で試験しながら HDR を上書きする。
    if (!m_state.dispatchSucceeded) {
        return;
    }
    auto& commands = in.core.Commands();
    commands.SetRenderTarget(resources.Target(resname::HDR), in.core.Resources());
    DrawCall draw;
    draw.shader = m_shader;
    draw.pipelineState = m_pipelineState;
    draw.vertexCount = 3;
    draw.textures[srv::RAY_RESOLVE_RADIANCE] = resources.Texture(resname::RAY_PATH_RESULT);
    draw.textures[srv::RAY_RESOLVE_SURFACE] = resources.Texture(resname::RAY_PATH_SURFACE);
    commands.Submit(draw, in.core.Resources());
}

FBZZ_DEFINE_PASS_WITH(RayPathColorPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(RayPathResolvePass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
