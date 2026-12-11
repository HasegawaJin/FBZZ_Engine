/// @file    InstancePassPlan.hpp
/// @brief   配置物の 1 回の描画で共通のパス設定。対象の選別方法と、そのビューで必要な入力を組にする。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include "InstanceShadowBatch.hpp"
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <cstdint>
#include <span>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::instancing {
/// @brief 1 回の描画で共通のパス設定。対象の選別方法と、そのビューで必要な入力を組にする。
struct InstancePassPlan {
    using AcceptInput = bool (*)(const RenderInstanceInput&, bool, uint64_t);

    InstancePass pass; ///< シェーダーと描画状態を選ぶパス種別。
    AcceptInput acceptInput; ///< 構造検査済みの入力をこのパスで描くか決める。
    const GpuHiZ* hierarchy = nullptr; ///< カメラの遮蔽判定用の深度階層。
    const math::Frustum* lightFrustum = nullptr; ///< 影描画に使うライトの視錐台。
    ResourceHandle<ConstantBufferTag> lightFrame; ///< ライト視点で描くときのカメラ定数。
    const InstanceShadowView* shadowView = nullptr; ///< バッチ化した影ビューの LOD と投影条件。
    uint64_t excludedOwner = 0; ///< キャプチャに写り込ませない所有者の世代付き ID。
    std::span<const uint32_t> excludedIndices{}; ///< 同じシーンの鏡面または撮影車体に属する所有者の添字（昇順）。
    bool enableGpu = true; ///< このビューで GPU カリングを試みてよいか。

    bool UsesForwardShader() const
    {
        return pass == InstancePass::FORWARD || pass == InstancePass::CAPTURE;
    }

    ResourceHandle<ConstantBufferTag> CameraBuffer(const RenderViewInputs& context) const
    {
        return pass == InstancePass::SHADOW ? lightFrame : ReadPart<CommonRenderResources>(context).frameCB;
    }

    static bool All(const RenderInstanceInput&, bool, uint64_t) { return true; }
    static bool Selected(const RenderInstanceInput& input, bool, uint64_t) { return input.selected; }
    static bool ShadowCaster(const RenderInstanceInput& input, bool, uint64_t) { return input.castShadows; }
    static bool OutsideCaptureOwner(const RenderInstanceInput& input, bool, uint64_t owner)
    {
        return input.identity[1] != owner;
    }
    static bool Forward(const RenderInstanceInput& input, bool deferred, uint64_t)
    {
        if (!deferred) {
            return true;
        }
        // GBuffer に入らなかった部品が一つでもあれば Forward で処理する。
        for (const auto& part : input.parts) {
            if (!part.mesh.material.shaderCapabilities.SupportsGBuffer()) {
                return true;
            }
        }
        return false;
    }

    static InstancePassPlan Shadow(const math::Frustum& frustum, ResourceHandle<ConstantBufferTag> frame)
    {
        return {.pass = InstancePass::SHADOW, .acceptInput = ShadowCaster, .lightFrustum = &frustum, .lightFrame = frame};
    }
};
} // namespace fbzz::renderer::instancing
