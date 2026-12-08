/// @file    RagdollDefinitionFile.hpp
/// @brief   テストが RagdollDefinition を .ragdoll の TOML として書き出すための入口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 本体は .ragdoll を読むだけで書き出さない。テストが読み込み経路へ与える入力を作るために、ここだけが書く。
#pragma once
#include <Engine/Scene/Ragdoll/RagdollDefinition.hpp>
#include <Core/Util/FileIO.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <toml++/toml.hpp>
#include <sstream>
#include <string>

namespace fbzz::tests {

namespace ragdoll_file_detail {

inline bool Fail(std::string* error, const std::string& message)
{
    if (error) {
        *error = message;
    }
    return false;
}

inline toml::array Array(const math::Vector3& v) { return toml::array{v.x, v.y, v.z}; }
inline toml::array Array(const math::Quaternion& q) { return toml::array{q.x, q.y, q.z, q.w}; }

}

/// @brief 検証済みの定義を version=1 の TOML として path へ原子的に書く。角度は degrees。
/// @param[in] path 書き出し先。
/// @param[in] value 書き出す定義。検証に失敗したら何も書かない。
/// @param[out] error 失敗理由。null 可。
/// @return 書けたら true。
inline bool WriteRagdollDefinition(const std::string& path, const scene::RagdollDefinition& value, std::string* error = nullptr)
{
    if (!scene::ValidateRagdollDefinition(value,error)) {
        return false;
    }
    toml::table root;
    root.insert("ragdoll",toml::table{{"version",1},{"name",value.name},{"skeleton_source",value.skeletonSource},{"definitions_only",value.definitionsOnly}});
    toml::array bodies;
    for (const auto& b:value.bodies) {
        toml::table t{{"bone",b.bone},{"shape",b.shape==scene::RagdollBodyShape::CAPSULE?"capsule":b.shape==scene::RagdollBodyShape::SPHERE?"sphere":"box"},
            {"center",ragdoll_file_detail::Array(b.center)},{"rotation",ragdoll_file_detail::Array(b.rotation.Normalized())},{"radius",b.radius},{"half_height",b.halfHeight},
            {"half_extents",ragdoll_file_detail::Array(b.halfExtents)},{"mass",b.mass},{"inertia",ragdoll_file_detail::Array(b.inertia)},{"density",b.settings.density},
            {"joint_anchor",ragdoll_file_detail::Array(b.jointAnchor)},{"joint_rotation",ragdoll_file_detail::Array(b.jointRotation.Normalized())}};
        const auto& l=b.settings.limits;
        t.insert("limits_enabled", l.enabled);
        t.insert("limit_compliance", l.compliance);
        t.insert("twist_min", l.twistMin * math::RAD2DEG);
        t.insert("twist_max", l.twistMax * math::RAD2DEG);
        t.insert("swing_y_min", l.swingMinY * math::RAD2DEG);
        t.insert("swing_y_max", l.swingMaxY * math::RAD2DEG);
        t.insert("swing_z_min", l.swingMinZ * math::RAD2DEG);
        t.insert("swing_z_max", l.swingMaxZ * math::RAD2DEG);
        t.insert("servo_enabled", b.settings.servo.enabled);
        t.insert("servo_torque_scale", b.settings.servo.torqueScale);
        t.insert("servo_hold_sag", b.settings.servo.holdSag);
        t.insert("servo_damping", b.settings.servo.damping);
        const auto& d=b.drive;
        t.insert("drive_enabled", d.enabled);
        t.insert("drive_space", d.space == scene::RagdollDriveSpace::WORLD ? "world" : "parent");
        t.insert("linear_frequency", d.linearFrequency);
        t.insert("angular_frequency", d.angularFrequency);
        t.insert("linear_damping_ratio", d.linearDampingRatio);
        t.insert("angular_damping_ratio", d.angularDampingRatio);
        t.insert("max_force", d.maxForce);
        t.insert("max_torque", d.maxTorque);
        t.insert("target_velocity_multiplier", d.targetVelocityMultiplier);
        bodies.push_back(std::move(t));
    }
    root.insert("bodies",std::move(bodies));
    toml::array exclusions;
    for (const auto& p:value.collisionExclusions) {
        exclusions.push_back(toml::table{{"body_a",p.bodyA},{"body_b",p.bodyB}});
    }
    root.insert("collision_exclusions",std::move(exclusions));
    std::ostringstream stream;
    stream << root;
    return util::file_io::WriteTextAtomic(path,stream.str()) || ragdoll_file_detail::Fail(error,"Cannot save "+path);
}

} // namespace fbzz::tests
