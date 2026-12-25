/// @file    InspectorNavigation.cpp
/// @brief   NavMesh 系 Component (Surface / Modifier / Agent / Patrol / Link / Sensor) の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include "InspectorCommon.hpp"

namespace fbzz::editor {

void DrawNavigationInspectors(scene::GameObject* go, EditorContext& ctx, std::any& m_componentClipboard, const std::type_info*& m_componentClipboardType)
{
    DrawComponentSection<scene::NavMeshSurfaceComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "NavMesh Surface",
        [](scene::NavMeshSurfaceComponent& surface, EditorContext&) {
            static constexpr const char* kCollectNames[] = { "This Object", "Volume" };
            int collectIdx = static_cast<int>(surface.collectObjects);
            if (property::Combo("Collect Objects", &collectIdx, kCollectNames, 2)) {
                surface.collectObjects = static_cast<scene::NavMeshCollectObjects>(collectIdx);
            }

            if (surface.collectObjects == scene::NavMeshCollectObjects::Volume) {
                widgets::DragVec3("Size", surface.size, 0.5f);
            }

            property::DragInt("Agent Type ID", &surface.agentTypeId, 1, 0, 31);
            property::DragFloat("Cell Size", &surface.cellSize, 0.05f, 0.1f, 10.0f);
            property::DragFloat("Max Slope (deg)", &surface.maxSlopeAngleDeg, 0.5f, 0.0f, 89.0f);
            property::DragFloat("Agent Radius", &surface.agentRadius, 0.05f, 0.0f, 5.0f);
            ImGui::SetItemTooltip(LOCT("Erodes the walkable surface inward by this width (Recast walkableRadius).\n"
                                       "Below half of Cell Size, not even one cell is eroded and the setting has no effect."));
            property::DragFloat("Agent Height", &surface.agentHeight, 0.05f, 0.1f, 10.0f);
            property::DragFloat("Max Climb", &surface.maxClimb, 0.02f, 0.0f, 5.0f);
            ImGui::SetItemTooltip(LOCT("Makes cells unwalkable where a step at the edge of a Walkable Modifier exceeds this height\n"
                                       "(Recast walkableClimb). At 0, the top of a platform and the ground become contiguous."));

            ImGui::Spacing();
            if (ImGui::TreeNode(LOC("Area Costs"))) {
                static constexpr const char* kAreaNames[] = {
                    "Default (0)", "Area 1", "Area 2", "Area 3", "Area 4",
                    "Area 5",      "Area 6", "Area 7", "Area 8", "Area 9",
                };
                for (int i = 0; i < 10; ++i) {
                    ImGui::PushID(i);
                    ImGui::DragFloat(kAreaNames[i], &surface.areaCosts[i], 0.1f, 0.1f, 100.0f, "%.2f");
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }

            ImGui::Spacing();
            const bool isBaking = (surface.bakeState == scene::NavMeshBakeState::Baking);
            const bool isQueued = surface.needsBake;
            if (isBaking || isQueued) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button(LOC("Bake NavMesh"))) {
                surface.needsBake = true;
            }
            if (isBaking || isQueued) {
                ImGui::EndDisabled();
            }
            ImGui::SameLine();

            if (surface.needsBake) {
                ImGui::TextDisabled("%s", LOCT("Queued..."));
            } else if (isBaking) {
                char progressLabel[32];
                std::snprintf(progressLabel, sizeof(progressLabel), LOCT("Baking... %d%%"),
                    static_cast<int>(surface.bakeProgress * 100.0f));
                ImGui::ProgressBar(surface.bakeProgress, ImVec2(-1.0f, 0.0f), progressLabel);
            } else if (surface.bakeStats.cellsX > 0) {
                ImGui::TextDisabled(LOCT("%d polygons / %.2f s"),
                    surface.bakeStats.polygonCount, surface.bakeStats.bakeSeconds);
            } else {
                ImGui::TextDisabled(LOCT("%zu polygons"), surface.navMesh.Polygons().size());
            }

            if (!surface.bakeStats.failReason.empty()) {
                ImGui::PushTextWrapPos(0.0f);
                widgets::ColoredText(surface.bakeStats.failReason.c_str(),
                                     ImVec4{ 1.0f, 0.42f, 0.35f, 1.0f });
                ImGui::PopTextWrapPos();
            }
            widgets::NoteText(LOCT("List, batch baking, and diagnostics are in Tools > Navigation..."));
        });

    // 本体は Reflect() の宣言から描く。カードの既定順 (Surface → Modifier → Agent) を保つため、自動 Inspector ではなくここで呼ぶ。
    DrawReflectedComponentSection<scene::NavMeshModifierComponent>(
        go, ctx, m_componentClipboard, m_componentClipboardType, "NavMesh Modifier");

    DrawComponentSection<scene::NavMeshAgentComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "NavMesh Agent",
        [go](scene::NavMeshAgentComponent& agent, EditorContext& ctx) {
            property::DragInt("Agent Type ID", &agent.agentTypeId, 1, 0, 31);
            property::DragFloat("Radius", &agent.radius, 0.02f, 0.05f, 5.0f);
            property::DragFloat("Max Speed", &agent.maxSpeed, 0.1f, 0.0f, 50.0f);
            property::DragFloat("Acceleration", &agent.acceleration, 0.1f, 0.0f, 100.0f);
            property::DragFloat("Angular Speed (deg/s)", &agent.angularSpeedDeg, 1.0f, 0.0f, 1080.0f);
            property::DragFloat("Stopping Distance", &agent.stoppingDistance, 0.01f, 0.0f, 5.0f);
            property::DragInt("Avoidance Priority", &agent.avoidancePriority, 1, -100, 100);
            property::Checkbox("Snap To NavMesh",   &agent.snapToNavMesh);
            if (agent.snapToNavMesh) {
                ImGui::SameLine();
                if (ImGui::Button(LOC("Apply (Editor)"))) {
                    scene::Scene* sc = ctx.activeScene;
                    if (sc) {
                        for (scene::EntityID sid : sc->GetEntities<scene::NavMeshSurfaceComponent>()) {
                            auto* surf = sc->GetComponent<scene::NavMeshSurfaceComponent>(sid);
                            if (!surf || !surf->navMesh.IsValid()) {
                                continue;
                            }
                            if (surf->agentTypeId != agent.agentTypeId) {
                                continue;
                            }
                            const float y = surf->navMesh.SampleHeight(go->transform.worldPosition);
                            if (y > -1e6f) {
                                float colliderOffset = 0.0f;
                                if (const auto* cap = go->GetComponent<scene::CapsuleColliderComponent>()) {
                                    colliderOffset = cap->halfHeight + cap->radius - cap->center.y;
                                } else if (const auto* cyl = go->GetComponent<scene::CylinderColliderComponent>()) {
                                    colliderOffset = cyl->halfHeight - cyl->center.y;
                                } else if (const auto* box = go->GetComponent<scene::BoxColliderComponent>()) {
                                    colliderOffset = box->size.y * 0.5f - box->center.y;
                                } else if (const auto* sph = go->GetComponent<scene::SphereColliderComponent>()) {
                                    colliderOffset = sph->radius - sph->center.y;
                                }
                                const float snapY = y + colliderOffset;
                                auto worldPosition = go->transform.worldPosition;
                                worldPosition.y = snapY;
                                go->transform.SetWorldPosition(worldPosition);
                                if (auto* parent = go->GetParent()) {
                                    const auto& pt = parent->transform;
                                    const math::Quaternion invRot = pt.worldRotation.Inverse();
                                    const math::Vector3 ls = invRot * (go->transform.worldPosition - pt.worldPosition);
                                    go->transform.position.y = pt.worldScale.y == 0.0f ? 0.0f : ls.y / pt.worldScale.y;
                                } else {
                                    go->transform.position.y = snapY;
                                }
                                if (ctx.markSceneDirty) {
                                    ctx.markSceneDirty();
                                }
                            }
                            break;
                        }
                    }
                }
                ImGui::SetItemTooltip("%s", LOCT("Snap this GO to the NavMesh surface (edit-mode, requires baked NavMesh)"));
            }
            property::Checkbox("Update Position",   &agent.updatePosition);
            property::Checkbox("Update Rotation",   &agent.updateRotation);
            property::Checkbox("Auto Braking",       &agent.autoBraking);
            property::DragInt("Area Mask",            &agent.areaMask, 1, -1, 0x7fffffff);

            ImGui::Spacing();
            if (agent.target.IsAssigned()) {
                widgets::ReadOnlyText("Target Follow", "active");
            }
            if (agent.isStuck) {
                widgets::ColoredText(LOCT("Stuck! (path recalculated)"), { 1.0f, 0.35f, 0.25f, 1.0f });
            }
            const char* stateLabel =
                (agent.state == scene::NavMeshAgentState::TRAVERSING_LINK) ? LOCT("Traversing Link") :
                (agent.state == scene::NavMeshAgentState::MOVING)          ? (agent.isStopped ? "Paused" : "Moving") :
                                                                              "Idle";
            widgets::ReadOnlyText("State", stateLabel);
            if (agent.state == scene::NavMeshAgentState::MOVING
             || agent.state == scene::NavMeshAgentState::TRAVERSING_LINK) {
                char distBuf[32];
                std::snprintf(distBuf, sizeof(distBuf), "%.2f m", agent.remainingDistance);
                widgets::ReadOnlyText("Remaining Distance", distBuf);

                if (agent.isStopped) {
                    if (ImGui::Button(LOC("Resume"))) {
                        agent.isStopped = false;
                    }
                } else {
                    if (ImGui::Button(LOC("Pause"))) {
                        agent.isStopped = true;
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button(LOC("Cancel Path"))) {
                    agent.Stop();
                }
            }
        });

    DrawComponentSection<scene::NavMeshPatrolComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "NavMesh Patrol",
        [go](scene::NavMeshPatrolComponent& patrol, EditorContext&) {
            int modeIdx = static_cast<int>(patrol.mode);
            static constexpr const char* kModeNames[] = { "Loop", "Ping-Pong" };
            if (property::Combo("Mode", &modeIdx, kModeNames, 2)) {
                patrol.mode = static_cast<scene::NavMeshPatrolComponent::Mode>(modeIdx);
            }
            property::DragFloat("Wait Time (s)", &patrol.waitTime, 0.05f, 0.0f, 60.0f);

            ImGui::Spacing();
            ImGui::TextDisabled(LOCT("%zu waypoints"), patrol.waypoints.size());

            // Per-waypoint データ表示切り替え
            static bool showPerWaypoint = false;
            property::Checkbox("Per-Waypoint Settings", &showPerWaypoint);

            int removeIndex = -1;
            for (size_t i = 0; i < patrol.waypoints.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const bool isCurrent = (i == patrol.currentIndex);
                if (isCurrent) {
                    ImGui::TextColored({ 1.0f, 0.85f, 0.1f, 1.0f }, "%zu", i);
                } else {
                    ImGui::Text("%zu", i);
                }
                ImGui::SameLine();
                widgets::DragVec3("##wp", patrol.waypoints[i], 0.1f);
                ImGui::SameLine();
                if (ImGui::Button("X")) {
                    removeIndex = static_cast<int>(i);
                }

                if (showPerWaypoint) {
                    // waypointWaitTimes を waypoints と同サイズに揃える
                    patrol.waypointWaitTimes.resize(patrol.waypoints.size(), 0.0f);
                    patrol.waypointSpeeds.resize(patrol.waypoints.size(), 0.0f);
                    ImGui::Indent();
                    property::DragFloat("Wait##wt", &patrol.waypointWaitTimes[i], 0.05f, 0.0f, 60.0f);
                    ImGui::SameLine();
                    ImGui::DragFloat(LOC("Speed##sp"), &patrol.waypointSpeeds[i], 0.1f, 0.0f, 50.0f);
                    ImGui::Unindent();
                }
                ImGui::PopID();
            }
            if (removeIndex >= 0) {
                patrol.waypoints.erase(patrol.waypoints.begin() + removeIndex);
                if (removeIndex < static_cast<int>(patrol.waypointWaitTimes.size())) {
                    patrol.waypointWaitTimes.erase(patrol.waypointWaitTimes.begin() + removeIndex);
                }
                if (removeIndex < static_cast<int>(patrol.waypointSpeeds.size())) {
                    patrol.waypointSpeeds.erase(patrol.waypointSpeeds.begin() + removeIndex);
                }
            }

            if (go && ImGui::Button(LOC("+ Add Waypoint (here)"))) {
                patrol.waypoints.push_back(go->transform.worldPosition);
            }
            ImGui::SameLine();
            if (ImGui::Button(LOC("Clear All"))) {
                patrol.waypoints.clear();
                patrol.waypointWaitTimes.clear();
                patrol.waypointSpeeds.clear();
                patrol.currentIndex = 0;
                patrol.started = false;
            }
        });

    DrawComponentSection<scene::NavMeshOffMeshLinkComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Off-Mesh Link",
        [](scene::NavMeshOffMeshLinkComponent& link, EditorContext&) {
            widgets::DragVec3("Start Point", link.startPoint, 0.1f);
            widgets::DragVec3("End Point",   link.endPoint,   0.1f);
            property::Checkbox("Bidirectional", &link.bidirectional);
            property::Checkbox("Activated",     &link.activated);
            property::DragFloat("Traversal Time (s)", &link.traversalTime, 0.01f, 0.0f, 10.0f);
            property::DragInt("Agent Type Mask",       &link.agentTypeMask, 1, -1, 0x7fffffff);
            widgets::NoteText(LOCT("Re-bake NavMesh to apply changes."));
        });

    DrawComponentSection<scene::NavMeshSensorComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "NavMesh Sensor",
        [](scene::NavMeshSensorComponent& sensor, EditorContext&) {
            property::DragFloat("View Distance", &sensor.viewDistance, 0.1f, 0.0f, 200.0f);
            property::DragFloat("View Angle (deg)", &sensor.viewAngleDeg, 1.0f, 1.0f, 360.0f);
            char tagBuf[128];
            std::snprintf(tagBuf, sizeof(tagBuf), "%s", sensor.targetTag.c_str());
            if (property::InputText("Target Tag", tagBuf, sizeof(tagBuf))) {
                sensor.targetTag = tagBuf;
            }
            property::Checkbox("Use Line of Sight", &sensor.useLineOfSight);
            property::Checkbox("Auto Chase", &sensor.autoChase);
            if (sensor.autoChase) {
                property::DragFloat("Chase Repath Interval", &sensor.chaseRepathInterval, 0.02f, 0.05f, 5.0f);
            }
            property::DragFloat("Memory Time (s)",   &sensor.memoryTime,      0.05f, 0.0f, 30.0f);
            property::DragFloat("Scan Interval (s)", &sensor.scanInterval,    0.01f, 0.0f, 2.0f);
            property::DragFloat("Height Threshold",  &sensor.heightThreshold, 0.1f,  0.0f, 50.0f);

            ImGui::Spacing();
            if (sensor.targetVisible) {
                if (sensor.memoryTime > 0.0f && sensor.memoryTimer > 0.0f) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), LOCT("Target visible (memory %.1fs)"), sensor.memoryTimer);
                    widgets::ColoredText(buf, ImVec4{ 1.0f, 0.35f, 0.25f, 1.0f });
                } else {
                    widgets::ColoredText(LOCT("Target visible"), ImVec4{ 1.0f, 0.35f, 0.25f, 1.0f });
                }
            } else {
                widgets::ColoredText(LOCT("No target"), ImVec4{ 0.6f, 0.6f, 0.6f, 1.0f });
            }
        });
}

} // namespace fbzz::editor
