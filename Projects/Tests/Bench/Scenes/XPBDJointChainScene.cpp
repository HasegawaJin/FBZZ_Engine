/// @file    XPBDJointChainScene.cpp
/// @brief   関節でつないだ鎖の垂れ方・可動域・ドライブの効きを目で見る場面。
/// @author  Hasegawa Jin
/// @date    2026-09-02
///
/// XPBDJointTests は «釣り合いの角度» を数値で固定している。ここで見たいのは
/// そこへ至る過程 ── ドライブが力負けして back-drive する様子や、可動域で
/// 止まったあとに震えていないか。どちらも静止状態の数値には出ない。
#include "Scenes.hpp"

#include <Physics/Solver/XPBD/XPBDJoint.hpp>
#include <Physics/Solver/XPBD/XPBDSolver.hpp>

#include <imgui.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace fbzz::bench {

namespace {

constexpr float kBoneSpan = 0.7f;
constexpr float kRadToDeg = 57.2957795f;

/// ソケットに許す伸縮の割合。ここを超えると絵でも «骨が伸びた» と分かる。
constexpr float kSpanTolerance = 0.05f;
/// 可動域の判定に持たせる余裕 [rad]。境界ちょうどで震える 1 刻みぶんを異常にしない。
constexpr float kLimitSlack = 0.05f;

class XPBDJointChainScene final : public BenchScene {
public:
    XPBDJointChainScene() { Reset(); }
    ~XPBDJointChainScene() override { Teardown(); }

    const char* Name() const override { return "XPBD: 関節の鎖"; }

    const char* WhatToLookFor() const override
    {
        return "The root (left end) is fixed. The chain hangs under gravity.\n"
               "- Sockets do not stretch (bone lengths look constant)\n"
               "- With the range of motion enabled, the chain stops at that angle. If it jitters at the stop, "
               "compliance or substeps are insufficient\n"
               "- Lowering the drive torque limit makes the chain start to sag when it can no longer hold "
               "(overpowered joints are shown in orange)\n"
               "- Fewer substeps make it collapse, and more substeps let it hold";
    }

    void Reset() override
    {
        Teardown();

        m_solver.SetGravity({0.0f, m_gravity, 0.0f});
        m_solver.SetSubsteps(m_substeps);

        m_root = std::make_unique<physics::RigidBody>();
        m_root->SetMass(1.0f);
        m_root->m_isStatic = true;
        m_root->SetPosition(math::Vector3::ZERO);
        m_solver.AddBody(m_root.get());

        physics::RigidBody* previous = m_root.get();
        for (int i = 0; i < m_boneCount; ++i) {
            auto body = std::make_unique<physics::RigidBody>();
            body->SetMass(1.0f);
            body->SetPosition({kBoneSpan * static_cast<float>(i + 1), 0.0f, 0.0f});
            body->m_linearDrag  = m_damping;
            body->m_angularDrag = m_damping;
            m_solver.AddBody(body.get());

            auto joint = std::make_unique<physics::XPBDJoint>(previous, body.get());
            joint->Build({kBoneSpan * static_cast<float>(i), 0.0f, 0.0f},
                         math::Quaternion::Identity());
            ApplyJointSettings(*joint);
            m_joints.push_back(joint.get());
            m_solver.AddConstraint(std::move(joint));

            previous = body.get();
            m_bones.push_back(std::move(body));
        }

        m_elapsed = 0.0f;
    }

    void Simulate(float dt) override
    {
        m_elapsed += dt;
        m_solver.Step(dt);
    }

    void DetectAnomalies(AnomalyLog& log) override
    {
        math::Vector3 previous = m_root ? m_root->GetPosition() : math::Vector3::ZERO;
        if (!log.CheckFinite("Root", previous, 1.0e4f)) {
            return;
        }

        for (size_t i = 0; i < m_bones.size(); ++i) {
            const math::Vector3 position = m_bones[i]->GetPosition();

            char label[32];
            std::snprintf(label, sizeof(label), "Position of bone %zu", i);
            if (!log.CheckFinite(label, position, 1.0e4f)) {
                return;
            }

            // ソケットは «長さ» の拘束そのもの。伸びたらそこが解けていない。
            const float span  = (position - previous).Length();
            const float error = std::fabs(span - kBoneSpan);
            log.ReportIf(error > kBoneSpan * kSpanTolerance, Severity::Error,
                         "Bone %zu is stretched to %.3f m (from the reference %.2f m, %.0f%%)",
                         i, span, kBoneSpan, error / kBoneSpan * 100.0f);

            previous = position;
        }

        if (!m_limitsEnabled) {
            return;
        }

        // 有効にした可動域を越えているなら、制限そのものが解けていない。
        const float limit = m_swingLimitDeg / kRadToDeg + kLimitSlack;
        for (size_t i = 0; i < m_joints.size(); ++i) {
            const float swing = std::fabs(m_joints[i]->GetSwingAngleZ());
            log.ReportIf(swing > limit, Severity::Error,
                         "Joint %zu exceeds the range of motion by %.1f deg", i, (swing - limit) * kRadToDeg);
        }
    }

    void DrawControls() override
    {
        bool rebuild = false;
        rebuild |= ImGui::SliderInt("Bone count", &m_boneCount, 1, 10);
        rebuild |= ImGui::SliderFloat("Damping", &m_damping, 0.0f, 8.0f, "%.2f");
        rebuild |= ImGui::SliderFloat("Gravity", &m_gravity, -30.0f, 0.0f, "%.2f");

        if (ImGui::SliderInt("substeps", &m_substeps, 1, 64)) {
            m_solver.SetSubsteps(m_substeps);
        }

        ImGui::SeparatorText("Range of motion");
        bool jointDirty = false;
        jointDirty |= ImGui::Checkbox("Enabled##limits", &m_limitsEnabled);
        jointDirty |= ImGui::SliderFloat("Swing [deg]", &m_swingLimitDeg, 0.0f, 180.0f, "%.0f");

        ImGui::SeparatorText("Drive");
        jointDirty |= ImGui::Checkbox("Enabled##drive", &m_driveEnabled);
        jointDirty |= ImGui::SliderFloat("compliance", &m_driveCompliance, 0.0f, 1.0e-2f, "%.5f");
        jointDirty |= ImGui::SliderFloat("Torque limit [N·m]", &m_maxTorque, 0.0f, 200.0f, "%.1f");

        if (jointDirty) {
            for (physics::XPBDJoint* joint : m_joints) ApplyJointSettings(*joint);
        }
        if (rebuild) {
            Reset();
        }

        ImGui::Separator();
        ImGui::Text("Elapsed %.2f s / %zu joints", m_elapsed, m_joints.size());
        if (!m_bones.empty()) {
            const math::Vector3 tip = m_bones.back()->GetPosition();
            ImGui::Text("Tip (%+.3f, %+.3f)", tip.x, tip.y);
        }
    }

    void Draw(Viewport2D& view) override
    {
        view.DrawGrid(0.5f);

        math::Vector3 previous = m_root ? m_root->GetPosition() : math::Vector3::ZERO;
        view.DrawPoint(previous, colors::kGround, 6.0f);

        for (size_t i = 0; i < m_bones.size(); ++i) {
            const math::Vector3 position = m_bones[i]->GetPosition();
            const bool saturated = (i < m_joints.size()) && m_joints[i]->IsDriveSaturated();

            view.DrawLine(previous, position, saturated ? colors::kBodyAlt : colors::kBody, 3.0f);
            view.DrawCircle(position, 0.09f, saturated ? colors::kBodyAlt : colors::kBody, true);
            previous = position;
        }

        if (!m_joints.empty()) {
            char label[96];
            std::snprintf(label, sizeof(label), "Root deflection %.1f deg",
                          m_joints.front()->GetSwingAngleZ() * kRadToDeg);
            view.DrawText({0.1f, 0.35f, 0.0f}, colors::kHint, label);
        }
    }

    void ConfigureView(Viewport2D& view) override
    {
        view.SetPlane(ViewPlane::XY);
        view.SetFocus({2.0f, -1.5f, 0.0f}, 110.0f);
    }

private:
    void ApplyJointSettings(physics::XPBDJoint& joint) const
    {
        const float swing = m_swingLimitDeg / kRadToDeg;

        physics::XPBDJointLimits& limits = joint.Limits();
        limits.enabled   = m_limitsEnabled;
        limits.twistMin  = -swing;
        limits.twistMax  = swing;
        limits.swingMinY = -swing;
        limits.swingMaxY = swing;
        limits.swingMinZ = -swing;
        limits.swingMaxZ = swing;

        physics::XPBDJointDrive& drive = joint.Drive();
        drive.enabled    = m_driveEnabled;
        drive.compliance = m_driveCompliance;
        drive.damping    = 1.0f;
        drive.maxTorque  = m_maxTorque;
        drive.target     = math::Quaternion::Identity();
    }

    /// @note 拘束は剛体を生ポインタで持つ。剛体を先に壊すとソルバが破棄済みの剛体を触るため、必ず拘束→ボディ登録→実体の順で外す。
    void Teardown()
    {
        m_solver.ClearConstraints();
        m_solver.ClearBodies();
        m_joints.clear();
        m_bones.clear();
        m_root.reset();
    }

    physics::XPBDSolver                              m_solver;
    std::unique_ptr<physics::RigidBody>              m_root;
    std::vector<std::unique_ptr<physics::RigidBody>> m_bones;
    std::vector<physics::XPBDJoint*>                 m_joints;

    int   m_boneCount = 4;
    int   m_substeps  = 8;
    float m_damping   = 0.5f;
    float m_gravity   = -9.81f;
    float m_elapsed   = 0.0f;

    bool  m_limitsEnabled  = false;
    float m_swingLimitDeg  = 45.0f;
    bool  m_driveEnabled   = false;
    float m_driveCompliance = 1.0e-4f;
    float m_maxTorque      = 0.0f;
};

} // namespace

std::unique_ptr<BenchScene> MakeXPBDJointChainScene()
{
    return std::make_unique<XPBDJointChainScene>();
}

} // namespace fbzz::bench
