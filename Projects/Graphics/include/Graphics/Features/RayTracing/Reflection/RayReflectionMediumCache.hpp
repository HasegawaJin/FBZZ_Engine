/// @file    RayReflectionMediumCache.hpp
/// @brief   CPU-readable solid geometry bounds proving that one camera origin starts in air.
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayScene.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <array>
#include <functional>
#include <vector>

namespace fbzz::renderer {

class IBuffer;
class ResourceManager;
using RayReflectionMediumBufferLookup = std::function<const IBuffer*(ResourceHandle<BufferTag>)>;

/// @note Only the supplied origin is proved; orthographic pixel origins and secondary ray origins require independent initialization.
/// @note Authored closed, consistently wound solids remain a transport precondition; this cache does not validate watertight topology.
class RayReflectionMediumCache {
public:
    /// @brief Binds the cache to the resource manager that supplies the buffers; drops every entry when the manager or its reset version changed.
    /// @note Call once per frame before IsOriginProvenAir(scene, resources, origin). The query itself never resets the cache.
    FBZZ_GRAPHICS_API void BindResources(ResourceManager& resources);
    /// @brief Detaches the cache from any resource manager; drops every entry when one was bound.
    /// @note Call before the lookup form of IsOriginProvenAir when the same cache may have been used with BindResources.
    FBZZ_GRAPHICS_API void DetachResources();
    /// @brief Starts a scene: drops every entry when the scene generation changed and forgets geometry the scene no longer references.
    /// @note Call once per frame before IsOriginProvenAir. Does nothing for a scene that cannot be used for a proof (no generation or any diagnostic).
    FBZZ_GRAPHICS_API void BeginScene(const RayScene& scene);
    /// @return true only when the origin is strictly outside every validated solid owner's conservative world bounds; false means unknown or inside.
    /// @note Uses current live CPU-readable, non-UAV buffer versions and never reads back GPU-only geometry.
    /// @note Cache lifetime (resource binding, scene generation) is updated by BindResources / DetachResources / BeginScene, not here.
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsOriginProvenAir(const RayScene& scene, ResourceManager& resources,
                                       const math::Vector3& origin);
    /// @pre The lookup and CPU buffer updates run on the rendering thread; unchanged nonzero versions denote unchanged content.
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsOriginProvenAir(const RayScene& scene, const RayReflectionMediumBufferLookup& lookup,
                                       const math::Vector3& origin);
    FBZZ_GRAPHICS_API void Reset();

private:
    struct Bounds {
        std::array<double, 3> lower{}; ///< 境界箱の各軸の下端。座標空間は境界を作る処理で決まる。
        std::array<double, 3> upper{}; ///< 境界箱の各軸の上端。座標空間は境界を作る処理で決まる。
    };
    struct GeometryEntry {
        RayGeometryKey key; ///< 読み出した頂点・添字資源と内容版を照合するキー。
        const IBuffer* vertices = nullptr; ///< 頂点の読み出し元と照合する非所有ポインター。
        const IBuffer* indices = nullptr; ///< インデックスの読み出し元と照合する非所有ポインター。非インデックス形状では null。
        Bounds local; ///< 頂点位置から求めたローカル空間の境界箱。
        double minimumNormalLength = 0; ///< 頂点に記録された法線のうち長さが最小の値。
        double maximumNormalLength = 0; ///< 頂点に記録された法線のうち長さが最大の値。
        double minimumCrossLength = 0; ///< 非退化三角形の辺の外積の長さの最小値。
        double maximumCrossLength = 0; ///< 非退化三角形の辺の外積の長さの最大値。
        double relativeCrossError = 0; ///< 辺の外積の長さに対する丸め誤差の相対上界。
        double minimumNormalizedProjection = 0; ///< 頂点法線を面法線の方向へ射影した正規化値の下界。
    };
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsOriginProvenAirImpl(const RayScene& scene,
        const RayReflectionMediumBufferLookup& lookup, const math::Vector3& origin);
    [[nodiscard]] FBZZ_GRAPHICS_API const GeometryEntry* ReadGeometry(const RaySceneGeometry& geometry,
        const RayReflectionMediumBufferLookup& lookup);
    [[nodiscard]] FBZZ_GRAPHICS_API bool WorldBounds(const GeometryEntry& geometry, const math::Matrix4& world, Bounds& bounds) const;
    /// @brief 同じ所有者の全インスタンスの境界箱を、ワールド空間で和集合にして求める。
    /// @param[in] scene 対象のレイシーン。
    /// @param[in] first 所有者の最初のインスタンスの添字。
    /// @param[in] lookup バッファの引き当て。
    /// @param[out] owner 求めた境界箱。
    /// @return 全部品の形状を検証でき、境界箱を作れたら true。
    [[nodiscard]] bool AccumulateOwnerBounds(const RayScene& scene, size_t first,
        const RayReflectionMediumBufferLookup& lookup, Bounds& owner);
    std::vector<GeometryEntry> m_geometry; ///< 内容版が一致する場合に再利用するローカル形状検証結果。
    const ResourceManager* m_resources = nullptr; ///< キャッシュの有効期間を照合する資源管理器の非所有参照。
    ResourceEpoch m_epoch; ///< キャッシュを結び付けた時点の資源管理器の世代。
    uint64_t m_sceneGeneration = 0; ///< 検証結果を作ったシーンの世代。
};

} // namespace fbzz::renderer
