/// @file    GpuInstanceCulling.hpp
/// @brief   GPU compaction of opaque instance batches and indirect draw generation.
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <memory>
#include <span>

namespace fbzz::math { struct Frustum; }
namespace fbzz::renderer {
class IRenderContext;
class IRendererInfo;
class ResourceManager;
struct DrawCall;
/// @note The first 128 bytes match PerInstanceData; bounds are a conservative world-space sphere.
struct GpuCullInstance {
    math::Matrix4 world;
    math::Matrix4 worldInvTranspose;
    math::Vector4 bounds;
};
static_assert(sizeof(GpuCullInstance) == 144);

/// @note Layout matches the 144-byte deformed-instance shader input.
struct GpuDeformedInstance {
    math::Matrix4 world, worldInvTranspose;
    uint32_t vertexIndex = 0;
    uint32_t padding[3]{};
};
static_assert(sizeof(GpuDeformedInstance) == 144);

/// @note Compaction may reorder instances and is restricted to opaque, depth-writing batches without LOD fades.
/// @note 自分自身が持ち主として ResourceManager に登録され、Reset の通知で GPU 資源を返す (IGpuResourceOwner)。
/// @note 登録後はアドレスを動かさないこと。
class GpuInstanceCulling : private IGpuResourceOwner {
public:
    FBZZ_GRAPHICS_API GpuInstanceCulling();
    FBZZ_GRAPHICS_API ~GpuInstanceCulling();
    GpuInstanceCulling(const GpuInstanceCulling&) = delete;
    GpuInstanceCulling& operator=(const GpuInstanceCulling&) = delete;
    /// @return Success replaces the instance and indirect buffers; failure leaves call unchanged.
    /// @note GPU output counts stay on the GPU. Separate views and passes acquire separate output buffers.
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/indirect-drawing - GPU-generated command buffers.
    [[nodiscard]] FBZZ_GRAPHICS_API bool Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
        std::span<const GpuCullInstance> instances, DrawCall& call);
    /// @note Stable GPU compaction preserves order. Call owns the deformed-buffer dependencies.
    /// @return Success queues both culling and drawing. Failure submits nothing and leaves call unchanged.
    /// @note Native validation failure draws the original input. Transparent/Velocity paths must not call this.
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitDeformed(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
        std::span<const GpuDeformedInstance> instances, std::span<const math::Vector4> bounds, DrawCall& call);
    /// @note Queues static culling and drawing together. Index ranges are validated on the native thread before GPU work.
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitStatic(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
        std::span<const GpuCullInstance> instances, DrawCall& call);
    /// @note 呼び出し側が明示的に返す古い入口。登録先の Manager と同じときだけ ReleaseResources と同じ処理をする。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);
private:
    void CreateResources(ResourceManager& resources) override;
    void ReleaseResources(ResourceManager& resources) override;

    struct State;
    ResourceOwnerBinding m_binding; ///< 登録先の Manager との結び付き。State より先に宣言して後に破棄する。
    std::unique_ptr<State> m_state; ///< プールとシェーダー。
};
} // namespace fbzz::renderer
