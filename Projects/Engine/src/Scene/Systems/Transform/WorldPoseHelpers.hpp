/// @file    WorldPoseHelpers.hpp
/// @brief   物理と Navigation が共有する位置・回転だけのワールド姿勢書き戻し。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::math {
struct Vector3;
struct Quaternion;
}
namespace fbzz::scene {
class GameObject;
}
namespace fbzz::scene::world_pose_detail {

/// @pre 親のワールド姿勢が確定済みであること。子孫の同期は呼び出し側が行う。
/// @note scale は変更せず、worldRotation は入力をそのまま保持する。
/// @note 親 scale が厳密に 0 の軸だけ localPosition を 0 へ投影する。
FBZZ_ENGINE_API void WriteWorldPoseToTransform(GameObject& go, const math::Vector3& worldPosition,
                                const math::Quaternion& worldRotation);

}
