/// @file    RagdollDefinition.cpp
/// @brief   モデル別物理設定の検証と TOML 読み込み。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include <Engine/Scene/Ragdoll/RagdollDefinition.hpp>
#include <Engine/Asset/References/AssetPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <toml++/toml.hpp>
#include <cmath>
#include <unordered_set>

namespace fbzz::scene {
namespace {
bool Fail(std::string* error, const std::string& message)
{
    if (error) {
        *error = message;
    }
    return false;
}
bool Rotation(const math::Quaternion& q)
{
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w)
        && q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w > 1.0e-8f;
}
bool ReadVector(const toml::table& t, std::string_view key, math::Vector3& v)
{
    const auto node = t[key];
    if (!node) {
        return true;
    }
    const auto* a = node.as_array();
    if (!a || a->size() != 3) {
        return false;
    }
    float* fields[] = {&v.x, &v.y, &v.z};
    for (std::size_t i=0; i<3; ++i) {
        const auto f = (*a)[i].value<double>();
        if (!f) {
            return false;
        }
        *fields[i] = static_cast<float>(*f);
    }
    return true;
}
bool ReadRotation(const toml::table& t, std::string_view key, math::Quaternion& q)
{
    if (!t[key]) {
        return true;
    }
    const auto* a = t[key].as_array();
    if (!a || a->size()!=4) {
        return false;
    }
    float* fields[] = {&q.x,&q.y,&q.z,&q.w};
    for (std::size_t i=0;i<4;++i) {
        const auto f=(*a)[i].value<double>();
        if (!f) {
            return false;
        }
        *fields[i]=static_cast<float>(*f);
    }
    return true;
}
}

namespace {
/// @brief ボディの変換・質量・密度・慣性が有限で、範囲内かを検証する。
bool ValidateBodyBasics(const RagdollBodyDefinition& b, std::string* error)
{
    if (!math::IsFinite(b.center) || !math::IsFinite(b.jointAnchor) || !Rotation(b.rotation) || !Rotation(b.jointRotation)) {
        return Fail(error,"Invalid body/joint transform: "+b.bone);
    }
    if (!std::isfinite(b.mass) || b.mass<0 || !math::IsFinite(b.inertia)
        || !std::isfinite(b.settings.density) || b.settings.density<=0) {
        return Fail(error,"Invalid mass/density: "+b.bone);
    }
    if (b.inertia.LengthSq()!=0 && (b.inertia.x<=0 || b.inertia.y<=0 || b.inertia.z<=0)) {
        return Fail(error,"Inertia must be all zero or all positive: "+b.bone);
    }
    return true;
}

/// @brief 形状ごとのサイズ (半径・半高・箱の半径) が有効で、形状が既知かを検証する。
bool ValidateBodyShape(const RagdollBodyDefinition& b, std::string* error)
{
    if ((b.shape==RagdollBodyShape::CAPSULE || b.shape==RagdollBodyShape::SPHERE)
        && (!std::isfinite(b.radius) || b.radius<=0)) {
        return Fail(error,"Invalid radius: "+b.bone);
    }
    if (b.shape==RagdollBodyShape::CAPSULE && (!std::isfinite(b.halfHeight) || b.halfHeight<0)) {
        return Fail(error,"Invalid half height: "+b.bone);
    }
    if (b.shape==RagdollBodyShape::BOX && (!math::IsFinite(b.halfExtents)
        || b.halfExtents.x<=0 || b.halfExtents.y<=0 || b.halfExtents.z<=0)) {
        return Fail(error,"Invalid box: "+b.bone);
    }
    if (b.shape!=RagdollBodyShape::CAPSULE && b.shape!=RagdollBodyShape::SPHERE && b.shape!=RagdollBodyShape::BOX) {
        return Fail(error,"Unknown shape: "+b.bone);
    }
    return true;
}

/// @brief 駆動とサーボの係数が有限で非負か、駆動空間が既知かを検証する。
bool ValidateBodyDrive(const RagdollBodyDefinition& b, std::string* error)
{
    const auto& d=b.drive;
    const float fields[]={d.linearFrequency,d.angularFrequency,d.linearDampingRatio,d.angularDampingRatio,
        d.maxForce,d.maxTorque,d.targetVelocityMultiplier,b.settings.servo.torqueScale,b.settings.servo.holdSag,b.settings.servo.damping};
    for (float f:fields) if (!std::isfinite(f)||f<0) return Fail(error,"Invalid drive: "+b.bone);
    if (d.space!=RagdollDriveSpace::PARENT && d.space!=RagdollDriveSpace::WORLD) {
        return Fail(error,"Unknown drive space");
    }
    return true;
}

/// @brief 関節制限のコンプライアンスと角度が有限で、最小が最大を超えていないかを検証する。
bool ValidateBodyLimits(const RagdollBodyDefinition& b, std::string* error)
{
    const auto& l=b.settings.limits;
    if (!std::isfinite(l.compliance) || l.compliance<0) {
        return Fail(error,"Invalid limit compliance");
    }
    const float angles[]={l.twistMin,l.twistMax,l.swingMinY,l.swingMaxY,l.swingMinZ,l.swingMaxZ};
    for (float f:angles) if (!std::isfinite(f)) return Fail(error,"Invalid joint limit: "+b.bone);
    if (l.twistMin>l.twistMax || l.swingMinY>l.swingMaxY || l.swingMinZ>l.swingMaxZ) {
        return Fail(error,"Reversed joint limit: "+b.bone);
    }
    return true;
}
}

bool ValidateRagdollDefinition(const RagdollDefinition& value, std::string* error)
{
    std::unordered_set<std::string> names;
    if (value.bodies.empty()) {
        return Fail(error,"No rigid bodies");
    }
    for (const auto& b : value.bodies) {
        if (b.bone.empty() || !names.insert(b.bone).second) {
            return Fail(error,"Empty or duplicate bone: "+b.bone);
        }
        if (!ValidateBodyBasics(b, error) || !ValidateBodyShape(b, error)
            || !ValidateBodyDrive(b, error) || !ValidateBodyLimits(b, error)) {
            return false;
        }
    }
    for (const auto& p:value.collisionExclusions)
        if (p.bodyA==p.bodyB || !names.contains(p.bodyA) || !names.contains(p.bodyB)) {
            return Fail(error,"Unknown/self collision exclusion");
        }
    if (error) {
        error->clear();
    }
    return true;
}

namespace {
/// @brief ボディ定義の数値と真偽値の項目が、指定された型で書かれているかを検査する。
bool CheckBodyFieldTypes(const toml::table& t, std::string* error)
{
    for (const char* key:{"radius","half_height","mass","density","twist_min","twist_max","swing_y_min","swing_y_max",
        "swing_z_min","swing_z_max","limit_compliance","servo_torque_scale","servo_hold_sag","servo_damping",
        "linear_frequency","angular_frequency","linear_damping_ratio","angular_damping_ratio","max_force","max_torque","target_velocity_multiplier"})
        if (t[key] && !t[key].is_number()) {
            return Fail(error,std::string("Expected number: ")+key);
        }
    for (const char* key:{"limits_enabled","servo_enabled","drive_enabled"})
        if (t[key] && !t[key].is_boolean()) {
            return Fail(error,std::string("Expected boolean: ")+key);
        }
    return true;
}

/// @brief 形状 (球・箱・カプセル) の名前を列挙値へ変換し、サイズと姿勢のベクトルを読む。
bool ReadBodyShape(const toml::table& t, RagdollBodyDefinition& b, std::string* error)
{
    const auto shape=t["shape"].value_or(std::string{"capsule"});
    if (shape=="sphere") {
        b.shape=RagdollBodyShape::SPHERE;
    } else if (shape == "box") {
        b.shape = RagdollBodyShape::BOX;
    } else if (shape != "capsule") {
        return Fail(error, "Unknown shape: " + shape);
    }
    if (!ReadVector(t,"center",b.center) || !ReadVector(t,"half_extents",b.halfExtents)
        || !ReadVector(t,"inertia",b.inertia) || !ReadVector(t,"joint_anchor",b.jointAnchor)
        || !ReadRotation(t,"rotation",b.rotation) || !ReadRotation(t,"joint_rotation",b.jointRotation)) {
        return Fail(error,"Invalid vector/quaternion: "+b.bone);
    }
    return true;
}

/// @brief 質量・密度と、角度制限 (度からラジアンへ換算) を読む。
void ReadBodyLimits(const toml::table& t, RagdollBodyDefinition& b)
{
    b.radius=t["radius"].value_or(b.radius);
    b.halfHeight=t["half_height"].value_or(b.halfHeight);
    b.mass=t["mass"].value_or(b.mass);
    b.settings.density=t["density"].value_or(b.settings.density);
    auto& l=b.settings.limits;
    l.enabled=t["limits_enabled"].value_or(true);
    l.compliance=t["limit_compliance"].value_or(0.0f);
    l.twistMin=t["twist_min"].value_or(l.twistMin*math::RAD2DEG)*math::DEG2RAD;
    l.twistMax=t["twist_max"].value_or(l.twistMax*math::RAD2DEG)*math::DEG2RAD;
    l.swingMinY=t["swing_y_min"].value_or(l.swingMinY*math::RAD2DEG)*math::DEG2RAD;
    l.swingMaxY=t["swing_y_max"].value_or(l.swingMaxY*math::RAD2DEG)*math::DEG2RAD;
    l.swingMinZ=t["swing_z_min"].value_or(l.swingMinZ*math::RAD2DEG)*math::DEG2RAD;
    l.swingMaxZ=t["swing_z_max"].value_or(l.swingMaxZ*math::RAD2DEG)*math::DEG2RAD;
}

/// @brief サーボの設定と、目標姿勢への駆動 (空間・周波数・減衰・最大力) を読む。
bool ReadBodyServoAndDrive(const toml::table& t, RagdollBodyDefinition& b, std::string* error)
{
    b.settings.servo.enabled=t["servo_enabled"].value_or(false);
    b.settings.servo.torqueScale=t["servo_torque_scale"].value_or(b.settings.servo.torqueScale);
    b.settings.servo.holdSag=t["servo_hold_sag"].value_or(b.settings.servo.holdSag);
    b.settings.servo.damping=t["servo_damping"].value_or(b.settings.servo.damping);
    auto& d=b.drive;
    d.enabled=t["drive_enabled"].value_or(false);
    const auto space=t["drive_space"].value_or(std::string{"parent"});
    if (space=="world") {
        d.space=RagdollDriveSpace::WORLD;
    } else if (space != "parent") {
        return Fail(error, "Unknown drive space");
    }
    d.linearFrequency=t["linear_frequency"].value_or(d.linearFrequency);
    d.angularFrequency=t["angular_frequency"].value_or(d.angularFrequency);
    d.linearDampingRatio=t["linear_damping_ratio"].value_or(d.linearDampingRatio);
    d.angularDampingRatio=t["angular_damping_ratio"].value_or(d.angularDampingRatio);
    d.maxForce=t["max_force"].value_or(d.maxForce);
    d.maxTorque=t["max_torque"].value_or(d.maxTorque);
    d.targetVelocityMultiplier=t["target_velocity_multiplier"].value_or(d.targetVelocityMultiplier);
    return true;
}

/// @brief ボディ定義 1 件を読む。ボーン名と数値の型を検査し、形状・制限・サーボ・駆動の順に読む。
bool ReadBody(const toml::table& t, RagdollBodyDefinition& b, std::string* error)
{
    b.bone=t["bone"].value_or(std::string{});
    if (!CheckBodyFieldTypes(t, error) || !ReadBodyShape(t, b, error)) {
        return false;
    }
    ReadBodyLimits(t, b);
    return ReadBodyServoAndDrive(t, b, error);
}

/// @brief 衝突を除外するボディの組を読む。
bool ReadCollisionExclusions(const toml::table& root, RagdollDefinition& value, std::string* error)
{
    if (const auto* exclusions=root["collision_exclusions"].as_array()) for (const auto& node:*exclusions) {
        const auto* t=node.as_table();
        if (!t) {
            return Fail(error,"Invalid collision exclusion");
        }
        value.collisionExclusions.push_back({(*t)["body_a"].value_or(std::string{}),(*t)["body_b"].value_or(std::string{})});
    }
    return true;
}
}

bool LoadRagdollDefinition(const std::string& reference, RagdollDefinition& out, std::string* error)
{
    // 定義ファイルを読み、TOML として解釈して version 1 のヘッダーを確かめる。
    std::string text;
    if (!util::file_io::ReadText(asset::ResolveAssetPath(reference),text)) {
        return Fail(error,"Cannot read "+reference);
    }
    const auto parsed=toml::parse(text);
    if (!parsed) {
        return Fail(error,"Invalid TOML: "+reference);
    }
    const auto& root=parsed.table();
    const auto* header=root["ragdoll"].as_table();
    if (!header || (*header)["version"].value_or(0)!=1) {
        return Fail(error,"Unsupported ragdoll version");
    }
    RagdollDefinition value;
    value.name=(*header)["name"].value_or(std::string{});
    value.skeletonSource=(*header)["skeleton_source"].value_or(std::string{});
    value.definitionsOnly=(*header)["definitions_only"].value_or(true);
    // 各ボディの定義を読む。数値・真偽値の型を先に検査し、形状と駆動空間の名前を列挙値へ変換する。
    // 角度は度で保存されているので、読み込み時にラジアンへ換算する。
    const auto* bodies=root["bodies"].as_array();
    if (!bodies) {
        return Fail(error,"Missing bodies");
    }
    for (const auto& node:*bodies) {
        const auto* t=node.as_table();
        if (!t) {
            return Fail(error,"Invalid body table");
        }
        RagdollBodyDefinition b;
        if (!ReadBody(*t, b, error)) {
            return false;
        }
        value.bodies.push_back(std::move(b));
    }
    if (!ReadCollisionExclusions(root, value, error)) {
        return false;
    }
    // ボーンの重複や非有限値・範囲外の値を検証し、問題がなければ回転を正規化する。署名は定義ファイル全文の FNV-1a 64 ビットで、変更検出に使う。
    if (!ValidateRagdollDefinition(value,error)) {
        return false;
    }
    for (auto& b : value.bodies) {
        b.rotation = b.rotation.Normalized();
        b.jointRotation = b.jointRotation.Normalized();
    }
    value.signature=::fbzz::util::FNV1A_64_OFFSET_BASIS;
    for (unsigned char c : text) {
        value.signature ^= c;
        value.signature *= ::fbzz::util::FNV1A_64_PRIME;
    }
    out=std::move(value);
    return true;
}

void ApplyRagdollDefinition(const RagdollDefinition& value, RagdollProfile& profile)
{
    profile.definitionsOnly=value.definitionsOnly;
    profile.bodies=value.bodies;
    profile.collisionExclusions=value.collisionExclusions;
    if (value.definitionsOnly) {
        profile.excludeNames.clear();
        profile.excludePatterns.clear();
        profile.noBodyPatterns.clear();
    }
}
}
