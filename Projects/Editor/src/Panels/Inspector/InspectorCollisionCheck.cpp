/// @file    InspectorCollisionCheck.cpp
/// @brief   当たらない理由と、直し方と、調べた 2 つの物の形・レイヤーを描く。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "InspectorCollisionCheck.hpp"
#include "InspectorCommon.hpp"
#include <Editor/Diagnostics/Physics/CollisionCheck.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>

#include <imgui.h>
#include <cstdio>
#include <optional>

namespace fbzz::editor {

namespace {

/// @brief 結果を読む前に良し悪しが分かるように、理由の文に付ける色。
ThemeColor VerdictColor(scene::CollisionVerdict verdict)
{
    switch (verdict) {
    case scene::CollisionVerdict::TOUCHING:
        return ThemeColor::Success;
    case scene::CollisionVerdict::APART:
    case scene::CollisionVerdict::NEAR_MISS:
        return ThemeColor::Text;
    default:
        return ThemeColor::Warning;
    }
}

/// @brief 調べた片側の物を、表の 1 行に描く。
void DrawSideRow(EditorContext& ctx, const scene::GameObject& object, const std::optional<physics::ColliderType>& shape)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(object.name.c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(shape ? LOCT(ColliderTypeLabel(*shape)) : "-");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(LayerDisplayName(ctx.projectSettings, object.layer).c_str());
}

/// @brief 調べた 2 つの物を並べる。子のコライダーを調べたときに、どれのことか分かるようにする。
void DrawSides(EditorContext& ctx, const scene::CollisionDiagnosis& diagnosis)
{
    if (!ImGui::BeginTable("##collisionSides", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Object"));
    ImGui::TableSetupColumn(LOC("Shape"));
    ImGui::TableSetupColumn(LOC("Layer"));
    ImGui::TableHeadersRow();
    DrawSideRow(ctx, *diagnosis.objectA, diagnosis.shapeA);
    DrawSideRow(ctx, *diagnosis.objectB, diagnosis.shapeB);
    ImGui::EndTable();
}

/// @brief 間隔か、食い込みの深さを描く。
void DrawDistance(const scene::CollisionDiagnosis& diagnosis)
{
    if (diagnosis.verdict == scene::CollisionVerdict::APART) {
        ImGui::Text(LOCT("Gap: %.3f m"), diagnosis.gap);
    }
    if (diagnosis.depth > 0.0f) {
        ImGui::Text(LOCT("Overlap depth: %.3f m"), diagnosis.depth);
    }
}

/// @brief 理由そのものではないが、結果を読み違えないために要ることを描く。
void DrawRemarks(EditorContext& ctx, const scene::CollisionDiagnosis& diagnosis)
{
    const ImVec4 warning = EditorTheme::Color(ThemeColor::Warning);
    if (diagnosis.travelPerStep > 0.0f) {
        char text[256];
        std::snprintf(text, sizeof(text),
            LOCT("Too fast: moves %.2f m in one physics step, more than the thickness of the shapes, so it can pass through."),
            diagnosis.travelPerStep);
        widgets::NoteText(text, warning);
    }
    const bool notTouchingYet = diagnosis.verdict == scene::CollisionVerdict::APART
        || diagnosis.verdict == scene::CollisionVerdict::NEAR_MISS;
    if (diagnosis.hasTrigger && notTouchingYet) {
        widgets::NoteText(LOCT("One of them is a trigger, so they will not push each other even when they touch."), warning);
    }
    if (diagnosis.resting) {
        widgets::NoteText(LOCT("Both came to rest. The physics skips them until something wakes them up."));
    }
    if (!ctx.playMode || ctx.playMode->IsInEditor()) {
        widgets::NoteText(LOCT("Checked at the current positions. The physics runs only while playing."));
    }
}

} // namespace

void DrawCollisionCheck(EditorContext& ctx, scene::GameObject& a, scene::GameObject& b)
{
    const scene::CollisionDiagnosis diagnosis = CheckCollision(ctx, a, b);
    if (diagnosis.verdict == scene::CollisionVerdict::NO_COLLIDER && !diagnosis.culprit) {
        return;
    }
    const ImU32 accent = EditorTheme::ColorU32(ThemeColor::Info);
    const widgets::ComponentHeaderResult header = widgets::ComponentHeader(LOCT("Collision between the two"), accent, nullptr);
    if (header.open) {
        const widgets::ComponentBodyScope body = widgets::BeginComponentBody(header, accent);
        ImGui::Spacing();
        const CollisionReason& reason = DescribeCollisionVerdict(diagnosis.verdict);
        if (diagnosis.culprit) {
            ImGui::TextUnformatted(diagnosis.culprit->name.c_str());
        }
        widgets::NoteText(LOCT(reason.reason), EditorTheme::Color(VerdictColor(diagnosis.verdict)));
        if (reason.remedy) {
            widgets::NoteText(LOCT(reason.remedy));
        }
        DrawDistance(diagnosis);
        ImGui::Spacing();
        DrawSides(ctx, diagnosis);
        DrawRemarks(ctx, diagnosis);
        ImGui::Spacing();
        widgets::EndComponentBody(body);
    }
    ImGui::Spacing();
}

} // namespace fbzz::editor
