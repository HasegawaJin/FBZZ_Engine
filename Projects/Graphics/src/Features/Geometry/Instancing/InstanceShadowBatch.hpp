/// @file    InstanceShadowBatch.hpp
/// @brief   Prepares InstanceSet visibility for all light views before submitting atlas draws.
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fbzz::renderer {

struct RenderPassOutputs;

struct InstanceShadowView {
    math::Frustum frustum;  ///< 視錐台。
    bool directional = false;  ///< 方向光の影か。
    bool preserveVegetationDetail = false;  ///< 植生の細部を省略せず残すか。
    float texelWorldSize = 0.0f;  ///< 影マップの 1 テクセルのワールド寸法 [m]。
    math::Matrix4 viewProjection;  ///< ビュー射影行列。
    uint32_t viewportX = 0;  ///< アトラス上の描画領域の左端 [px]。
    uint32_t viewportY = 0;  ///< アトラス上の描画領域の上端 [px]。
    uint32_t viewportSize = 0;  ///< アトラス上の描画領域の一辺 [px]。
    GpuHiZ hierarchy;  ///< Hi-Z 階層。
    std::vector<uint32_t> cachedInstances{}; ///< このタイルに復元した配置群のシーン内添字。昇順。
};

/// @note Each bit identifies a light view that may use a current-frame shadow depth hierarchy.
[[nodiscard]] uint32_t InstanceShadowOcclusionViewMask(const ViewVisibility& visibility,std::span<const InstanceShadowView> views);

class PreparedInstanceShadowBatch {
public:
    PreparedInstanceShadowBatch();
    ~PreparedInstanceShadowBatch();
    PreparedInstanceShadowBatch(PreparedInstanceShadowBatch&&) noexcept;
    PreparedInstanceShadowBatch& operator=(PreparedInstanceShadowBatch&&) noexcept;

private:
    struct State;
    std::unique_ptr<State> m_state;  ///< 実装の状態 (実体は .cpp)。

    friend PreparedInstanceShadowBatch PrepareInstanceShadowBatch(const ViewVisibility&, RenderPassOutputs& out,
        std::span<const InstanceShadowView>,std::vector<ComputeCall>&);
    friend void SubmitInstanceShadowBatchView(const GeometryDrawParts&, RenderPassOutputs& out,const PreparedInstanceShadowBatch&,
        size_t,std::span<const uint8_t>,ResourceHandle<ConstantBufferTag>);
};

/// @note Commands append to the caller's batch and share its receipt indices. Visibility outputs are leased for this resource frame.
[[nodiscard]] PreparedInstanceShadowBatch PrepareInstanceShadowBatch(const ViewVisibility& visibility, RenderPassOutputs& out,
    std::span<const InstanceShadowView> views,std::vector<ComputeCall>& commands);

/// @note The caller has bound the light viewport and uploaded its frame constants before replaying this view.
void SubmitInstanceShadowBatchView(const GeometryDrawParts& parts, RenderPassOutputs& out,const PreparedInstanceShadowBatch& batch,
    size_t viewIndex,std::span<const uint8_t> receipts,ResourceHandle<ConstantBufferTag> lightFrame);

} // namespace fbzz::renderer
