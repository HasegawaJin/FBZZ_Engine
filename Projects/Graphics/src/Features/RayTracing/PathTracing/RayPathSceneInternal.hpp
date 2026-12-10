/// @file    RayPathSceneInternal.hpp
/// @brief   RayPathScene の構築 (内容キー・発光面・光源の形) が .cpp 間で共有する、src 内部だけの宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Features/RayTracing/PathTracing/RayPathScene.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace fbzz::renderer::ray_path_detail {

/// @brief 値が有限で、全成分が 0 以上か。
inline bool Nonnegative(const math::Vector3& value)
{
    return math::IsFinite(value) && value.x >= 0 && value.y >= 0 && value.z >= 0;
}

inline std::array<float, 3> Values(const math::Vector3& value)
{
    return {value.x, value.y, value.z};
}

/// @brief 変換行列の左上 3x3 の行列式。向きの反転 (負) や潰れ (0) の判定に使う。
double TransformDeterminant(const math::Matrix4& transform);

/// @brief 変換行列が有限で、最下行が (0,0,0,1) の素直なアフィン変換か。
bool ValidTransform(const math::Matrix4& transform);

/// @brief シーンと発光分布から、内容が変わったかを比べるためのキー (32 ビット語の列) を作る。
std::vector<uint32_t> ContentKey(const RayScene& scene, const RayPathScene& path, bool respectArtistShadows);

bool MakeEmitter(const std::array<math::Vector3, 3>& local, const RaySceneInstance& instance,
    uint32_t primitiveId, RayPathEmitterRecord& record);

bool Radiance(const RayLightInput& light, math::Vector3& radiance);

bool ValidLight(RayLightInput& light, math::Vector3& radiance);

bool MakeShape(const RayLightInput& light, RayPathShapeRecord& record);

bool SameOwner(const RayPathEmitterRecord& emitter, const RayLightInput& light);

/// @note 初期 proxy は矩形四隅と一つの diagonal を持つ共面二面だけ。穴・重複・部分 patch を面積一致で誤認しない。
bool BindAreaMesh(const RayLightInput& light, const math::Vector3& radiance,
    std::vector<RayPathEmitterRecord>& emitters);

bool MakeVirtualArea(const RayLightInput& light, const math::Vector3& radiance,
    std::vector<RayPathEmitterRecord>& emitters, uint32_t& primitiveId);

} // namespace fbzz::renderer::ray_path_detail
