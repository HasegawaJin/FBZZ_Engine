/// @file    XPBDConvergenceScene.cpp
/// @brief   substep 数を変えても静止位置が変わらないことを目で見る場面。
/// @author  Hasegawa Jin
/// @date    2026-09-02
///
/// XPBDSolverTests が «静止位置は substep 数に依らない» を数値で固定している。
/// ここではその «落ち着くまでの様子» を見る ── 数値が同じでも、刻みが粗いほうだけ
/// 一度深く沈んでから戻る、といった過渡は自動テストでは拾えない。
#include "Scenes.hpp"

#include <Physics/Solver/XPBD/XPBDPlaneContact.hpp>
#include <Physics/Solver/XPBD/XPBDSolver.hpp>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace fbzz::bench {

namespace {

constexpr float kStartHeight = 3.0f;
constexpr float kRadius      = 0.25f;
constexpr float kSpacing     = 1.6f;

/// 落ち着いたと見なす条件。時間だけで決めると、過渡の途中を静止と読み違える。
constexpr float kSettleSeconds = 2.0f;
constexpr float kSettleSpeed   = 0.02f;
/// 静止後に許す «刻みによる差»。この場面の主張そのものなので、緩めない。
constexpr float kSettleSpread  = 1.0e-3f;
constexpr float kRestTolerance = 5.0e-3f;
/// 床への食い込み。compliance 0 の拘束なので、目に見える量が出たら解けていない。
constexpr float kPenetration   = 1.0e-3f;

/// 1 本の «落として止める» 試験台。substep 数だけが違う個体を並べる。
struct Column {
    physics::XPBDSolver                 solver;
    std::unique_ptr<physics::RigidBody> body = std::make_unique<physics::RigidBody>();
    int                                 substeps = 8;
    float                               deepest  = kStartHeight;

    void Build(int substepCount, float x)
    {
        substeps = substepCount;

        solver.ClearBodies();
        solver.ClearConstraints();

        body->SetMass(1.0f);
        body->SetPosition({x, kStartHeight, 0.0f});
        body->SetRotation(math::Quaternion::Identity());
        body->m_linearDrag  = 0.0f;
        body->m_angularDrag = 0.0f;

        solver.SetGravity({0.0f, -9.81f, 0.0f});
        solver.SetSubsteps(substeps);
        solver.AddBody(body.get());
        solver.AddConstraint(std::make_unique<physics::XPBDPlaneContact>(
            body.get(), math::Vector3::ZERO, kRadius, math::Vector3::UP, 0.0f));

        deepest = kStartHeight;
    }

    ~Column() { solver.ClearBodies(); }
};

class XPBDConvergenceScene final : public BenchScene {
public:
    XPBDConvergenceScene() { Reset(); }

    const char* Name() const override { return "XPBD: 刻みと静止位置"; }

    const char* WhatToLookFor() const override
    {
        return "The 3 spheres differ only in substep count. After settling, all 3 should rest at the same height "
               "(= radius 0.25 m). If the heights do not match, the intent of writing the constraint with compliance "
               "(steady-state error independent of the step) is broken.\n"
               "The transient 'deepest penetration' may grow as the step gets coarser -- that is where differences show up.";
    }

    void Reset() override
    {
        m_elapsed = 0.0f;
        for (size_t i = 0; i < m_columns.size(); ++i) {
            m_columns[i].Build(kSubstepChoices[i],
                               (static_cast<float>(i) - 1.0f) * kSpacing);
        }
    }

    void Simulate(float dt) override
    {
        m_elapsed += dt;
        for (Column& column : m_columns) {
            column.solver.Step(dt);
            const float height = column.body->GetPosition().y;
            if (height < column.deepest) {
                column.deepest = height;
            }
        }
    }

    void DetectAnomalies(AnomalyLog& log) override
    {
        float lowest  = kStartHeight;
        float highest = -kStartHeight;

        for (const Column& column : m_columns) {
            const math::Vector3 position = column.body->GetPosition();

            char label[48];
            std::snprintf(label, sizeof(label), "Position at substep %d", column.substeps);
            if (!log.CheckFinite(label, position, 1.0e3f)) {
                return;
            }

            log.ReportIf(position.y < kRadius - kPenetration, Severity::Error,
                         "The sphere at substep %d sinks %.4f m into the floor",
                         column.substeps, kRadius - position.y);

            lowest  = (std::min)(lowest, position.y);
            highest = (std::max)(highest, position.y);
        }

        // 落ち着くまでは差が出てよい。固定するのは «静止位置» だけ。
        if (m_elapsed < kSettleSeconds || !Settled()) {
            return;
        }

        log.ReportIf(highest - lowest > kSettleSpread, Severity::Error,
                     "Although at rest, the height varies by %.5f m across substep counts", highest - lowest);

        for (const Column& column : m_columns) {
            const float error = column.body->GetPosition().y - kRadius;
            log.ReportIf(std::fabs(error) > kRestTolerance, Severity::Warning,
                         "The rest position at substep %d is %+.5f m off the radius",
                         column.substeps, error);
        }
    }

    void DrawControls() override
    {
        ImGui::Text("Elapsed %.2f s", m_elapsed);
        ImGui::Separator();

        if (ImGui::BeginTable("##columns", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("substeps");
            ImGui::TableSetupColumn("Height");
            ImGui::TableSetupColumn("Deepest");
            ImGui::TableSetupColumn("Error");
            ImGui::TableHeadersRow();

            for (const Column& column : m_columns) {
                const float height = column.body->GetPosition().y;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%d", column.substeps);
                ImGui::TableNextColumn();
                ImGui::Text("%.5f", height);
                ImGui::TableNextColumn();
                ImGui::Text("%.5f", column.deepest);
                ImGui::TableNextColumn();
                ImGui::Text("%+.5f", height - kRadius);
            }
            ImGui::EndTable();
        }
    }

    void Draw(Viewport2D& view) override
    {
        view.DrawGrid(0.5f);
        view.DrawGroundLine(0.0f, colors::kGround);

        for (const Column& column : m_columns) {
            const math::Vector3 position = column.body->GetPosition();
            view.DrawCircle(position, kRadius, colors::kBody, true);
            // 静止すべき高さ。球の底がここに触れていれば正しい。
            view.DrawLine({position.x - 0.5f, kRadius, 0.0f}, {position.x + 0.5f, kRadius, 0.0f},
                          colors::kNormal, 1.0f);

            char label[64];
            std::snprintf(label, sizeof(label), "%d steps", column.substeps);
            view.DrawText({position.x - 0.4f, position.y + kRadius + 0.35f, 0.0f}, colors::kHint,
                          label);
        }
    }

    void ConfigureView(Viewport2D& view) override
    {
        view.SetPlane(ViewPlane::XY);
        view.SetFocus({0.0f, 1.4f, 0.0f}, 110.0f);
    }

private:
    bool Settled() const
    {
        return std::none_of(m_columns.begin(), m_columns.end(), [&](const Column& column) {
            return column.body->GetVelocity().Length() > kSettleSpeed;
        });
    }

    static constexpr std::array<int, 3> kSubstepChoices{2, 8, 32};

    std::array<Column, 3> m_columns;
    float                 m_elapsed = 0.0f;
};

} // namespace

std::unique_ptr<BenchScene> MakeXPBDConvergenceScene()
{
    return std::make_unique<XPBDConvergenceScene>();
}

} // namespace fbzz::bench
