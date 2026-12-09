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
/// @brief GPU カリングの入力 1 インスタンス。|/// @note 先頭 128 バイトは PerInstanceData と一致し、bounds は保守的なワールド空間の球。
struct GpuCullInstance {
    math::Matrix4 world;  ///< インスタンスのワールド行列。
    math::Matrix4 worldInvTranspose;  ///< ワールド行列の逆転置 (法線変換用)。
    math::Vector4 bounds;  ///< ワールド空間の境界球 (xyz=中心、w=半径)。
};
static_assert(sizeof(GpuCullInstance) == 144);

/// @brief 変形メッシュ用の GPU カリング入力 1 インスタンス。|/// @note 配置は 144 バイトの deformed-instance シェーダー入力と一致する。
struct GpuDeformedInstance {
    math::Matrix4 world, worldInvTranspose;  ///< インスタンスのワールド行列と逆転置。
    uint32_t vertexIndex = 0;  ///< 変形後頂点の先頭を指す頂点番号。
    uint32_t padding[3]{};  ///< 144 バイトへ合わせる詰め物。
};
static_assert(sizeof(GpuDeformedInstance) == 144);

/// @brief 変形メッシュのカリングへ渡す入力一式。
struct GpuDeformedBatch {
    const math::Frustum& frustum;  ///< カメラの視錐台。
    std::span<const GpuDeformedInstance> instances;  ///< 選別するインスタンス。
    std::span<const math::Vector4> bounds;  ///< インスタンスごとの境界球 (instances と同じ数)。
};

/// @brief GPU でインスタンスを視錐台カリングし、詰め直して間接描画する。|/// @note 詰め直しで順序が変わりうるので、深度を書く不透明で LOD フェードの無いバッチに限る。
/// @note 自分自身が持ち主として ResourceManager に登録され、Reset の通知で GPU 資源を返す (IGpuResourceOwner)。
/// @note 登録後はアドレスを動かさないこと。
class GpuInstanceCulling : private IGpuResourceOwner {
public:
    /// @brief GPU 資源を持たない状態で構築する。資源は ResourceManager へ登録されたときに作られる。
    FBZZ_GRAPHICS_API GpuInstanceCulling();
    /// @brief 登録を解除して GPU 資源を返す。
    FBZZ_GRAPHICS_API ~GpuInstanceCulling();
    GpuInstanceCulling(const GpuInstanceCulling&) = delete;
    GpuInstanceCulling& operator=(const GpuInstanceCulling&) = delete;
    /// @return 成功時は call のインスタンスと間接引数のバッファを差し替える。失敗時は call を変えない。
    /// @note 出力の個数は GPU 上に残る。ビューやパスごとに別の出力バッファを確保する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/indirect-drawing - GPU-generated command buffers.
    [[nodiscard]] FBZZ_GRAPHICS_API bool Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
        std::span<const GpuCullInstance> instances, DrawCall& call);
    /// @brief 変形メッシュのカリングと描画を GPU で行う要求を積む。|/// @note 安定した詰め直しなので順序は保たれる。変形バッファへの依存は call が持つ。
    /// @return 成功時はカリングと描画の両方を積む。失敗時は何も提出せず call も変えない。
    /// @note ネイティブ側の検証に失敗したときは元の入力をそのまま描く。透明・Velocity のパスは呼ばないこと。
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitDeformed(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
        const GpuDeformedBatch& batch, DrawCall& call);
    /// @brief 静的メッシュのカリングと描画を GPU で行う要求を積む。|/// @note index の範囲は GPU 作業の前にネイティブスレッドで検証する。
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitStatic(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
        std::span<const GpuCullInstance> instances, DrawCall& call);
    /// @note 呼び出し側が明示的に資源を返すための入口。登録先の Manager と同じときだけ ReleaseResources と同じ処理をする。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);
private:
    void CreateResources(ResourceManager& resources) override;
    void ReleaseResources(ResourceManager& resources) override;

    struct State;  ///< GPU バッファのプールとシェーダー (実体は .cpp)。
    ResourceOwnerBinding m_binding; ///< 登録先の Manager との結び付き。State より先に宣言して後に破棄する。
    std::unique_ptr<State> m_state; ///< プールとシェーダー。
};
} // namespace fbzz::renderer
