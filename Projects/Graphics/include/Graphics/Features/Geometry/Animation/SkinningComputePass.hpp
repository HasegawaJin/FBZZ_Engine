/// @file    SkinningComputePass.hpp
/// @brief   スキニング要求の計算とキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteSkinningRequests(const RenderViewInputs& ctx, RenderPassOutputs& out);
/// @return バッチ化が無効か、バックエンドまたはシェーダーが bindless 出力行を読めない場合は無効ハンドル。
FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> ResolveSkinningBatchShader(const RenderViewInputs& ctx);
/// @note 提出済みのフレーム処理の完了後、シーンのスキニングキャッシュを破棄する前に呼ぶ。
FBZZ_GRAPHICS_API void ReleaseSkinningRequestCaches(ResourceManager& resources);
class SkinningComputePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "SkinningCompute"; }
    void Setup(PassBuilder&, const RenderViewInputs&) const override {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
