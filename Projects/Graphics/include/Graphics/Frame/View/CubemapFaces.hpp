/// @file    CubemapFaces.hpp
/// @brief   キューブマップとポイント光源の影で共有する面の向き。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>

namespace fbzz::renderer {

struct CubemapFaceBasis {
    math::Vector3 forward; ///< ワールド空間における面の正面方向。
    math::Vector3 up; ///< ワールド空間における面の上方向。
};

/// @brief D3D の面順 (+X, -X, +Y, -Y, +Z, -Z)。ポイント影の FBZZ_CubeFaceIndex も同じ順で面を引く。
inline constexpr std::array<CubemapFaceBasis, 6> CUBEMAP_FACE_BASES{{
    {{  1.0f,  0.0f,  0.0f }, { 0.0f, 1.0f,  0.0f }},
    {{ -1.0f,  0.0f,  0.0f }, { 0.0f, 1.0f,  0.0f }},
    {{  0.0f,  1.0f,  0.0f }, { 0.0f, 0.0f, -1.0f }},
    {{  0.0f, -1.0f,  0.0f }, { 0.0f, 0.0f,  1.0f }},
    {{  0.0f,  0.0f,  1.0f }, { 0.0f, 1.0f,  0.0f }},
    {{  0.0f,  0.0f, -1.0f }, { 0.0f, 1.0f,  0.0f }},
}};

inline constexpr float CUBEMAP_FACE_FOV_DEGREES = 90.0f;

} // namespace fbzz::renderer
