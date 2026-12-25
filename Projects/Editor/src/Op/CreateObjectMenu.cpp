/// @file    CreateObjectMenu.cpp
/// @brief   Create メニューの描画。
/// @author  Hasegawa Jin
/// @date    2026-09-16
#include <Editor/Op/CreateObjectMenu.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Objects/ObjectCreation.hpp>
#include <Editor/Scene/Objects/ObjectPresets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/Script/Authoring/ScriptObjectFactory.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>

#include <imgui.h>

#include <string_view>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

namespace {

/// @brief メニュー経由の生成は Scene View の注視点へ置く。
OpArgs MakeCreateMenuArgs(const std::string& parentGuid)
{
    OpArgs args;
    if (!parentGuid.empty()) {
        args.Set("parent", parentGuid);
    }
    args.Set("placeInView", true);
    return args;
}

/// @brief 実行可否を Operator の poll から引いて 1 項目描き、押されたら out へ積む。
void DrawCreateMenuEntry(EditorContext& ctx, const char* label, const char* tooltip,
                         const char* operatorId, OpArgs args, PendingObjectCreate& out)
{
    const bool enabled = CanInvokeOperator(ctx, operatorId, args);
    if (ImGui::MenuItem(LOC(label), nullptr, false, enabled)) {
        out.operatorId  = operatorId;
        out.args        = std::move(args);
        out.beginRename = true;
    }
    if (tooltip != nullptr && tooltip[0] != '\0'
        && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tooltip);
    }
}

scene::GameObject* DefaultCreateMenuParent(EditorContext& ctx)
{
    if (ctx.activeScene == nullptr || ctx.selectedEntities.empty()) {
        return nullptr;
    }
    // 複数選択なら最後に選んだもの (アクティブなオブジェクト)。削除直後の古い選択はルート扱い。
    return ctx.activeScene->GetGameObject(ctx.selectedEntities.back());
}

void DrawCreateMenuPresets(EditorContext& ctx, const std::string& parentGuid, PendingObjectCreate& out)
{
    std::string_view openCategory;
    bool             categoryOpen = false;
    const auto closeCategory = [&]() {
        if (categoryOpen) {
            ImGui::EndMenu();
        }
        categoryOpen = false;
        openCategory = {};
    };

    for (const ObjectPreset& preset : ObjectPresetCatalog()) {
        if (preset.category != openCategory) {
            closeCategory();
            openCategory = preset.category;
            categoryOpen = !preset.category.empty()
                && ImGui::BeginMenu(LOC(std::string(preset.category).c_str()));
        }
        if (!preset.category.empty() && !categoryOpen) {
            continue;
        }

        OpArgs args = MakeCreateMenuArgs(parentGuid);
        args.Set("preset", std::string(preset.id));
        DrawCreateMenuEntry(ctx, std::string(preset.label).c_str(), std::string(preset.description).c_str(),
                            "node.create_preset", std::move(args), out);
    }
    closeCategory();
}

void DrawCreateMenuPrefabs(EditorContext& ctx, const std::string& parentGuid, PendingObjectCreate& out)
{
    if (!ImGui::BeginMenu(LOC("Prefab"))) {
        return;
    }

    const std::string assetRoot = asset::ProjectAssetsDirTextOrRelative(ctx.projectRoot);
    bool anyFound = false;
    for (const std::string& path : util::dir_util::ListAll(assetRoot + "/Prefabs")) {
        const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(path));
        if (asset::ClassifyAssetExtension(ext) != asset::AssetKind::Prefab) {
            continue;
        }
        anyFound = true;
        OpArgs args = MakeCreateMenuArgs(parentGuid);
        args.Set("path", path);
        DrawCreateMenuEntry(ctx, util::path_util::GetFilename(path).c_str(), nullptr,
                            "prefab.instantiate", std::move(args), out);
    }
    if (!anyFound) {
        ImGui::TextDisabled("%s", LOCT("(No prefabs found in Assets/Prefabs)"));
    }
    ImGui::EndMenu();
}

void DrawCreateMenuScripts(EditorContext& ctx, const std::string& parentGuid, PendingObjectCreate& out)
{
    const bool open = ImGui::BeginMenu(LOC("Script Object"));
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Create a GameObject with a C# script and its required components."));
    }
    if (!open) {
        return;
    }

    const std::vector<std::string> types = ScriptObjectTypeNames();
    // C# 未ビルド・ビルド失敗中は空になるため理由を表示する。
    if (types.empty()) {
        ImGui::TextDisabled("%s", LOCT("No C# scripts are available in the current project."));
    }
    for (const std::string& typeName : types) {
        const std::string displayName = scene::ScriptFactory::DisplayName(typeName);
        OpArgs args = MakeCreateMenuArgs(parentGuid);
        args.Set("script", typeName);
        DrawCreateMenuEntry(ctx, displayName.c_str(), nullptr, "node.create_script_object", std::move(args), out);
    }
    ImGui::EndMenu();
}

} // namespace

void DrawCreateObjectMenuItems(EditorContext& ctx, const std::string& parentGuid, PendingObjectCreate& out)
{
    const scene::GameObject* parent = (ctx.activeScene != nullptr && !parentGuid.empty())
        ? ctx.activeScene->FindByGuid(parentGuid) : nullptr;
    if (IsInsidePrefabInstance(parent)) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Warning));
        ImGui::TextUnformatted(LOCT("Adding under a prefab instance"));
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", PrefabInstanceChildWarning());
        }
        ImGui::Separator();
    }

    DrawCreateMenuPresets(ctx, parentGuid, out);
    ImGui::Separator();
    DrawCreateMenuPrefabs(ctx, parentGuid, out);
    DrawCreateMenuScripts(ctx, parentGuid, out);
}

void DrawCreateObjectMenu(EditorContext& ctx, PendingObjectCreate& out)
{
    const scene::GameObject* parent = DefaultCreateMenuParent(ctx);
    const std::string parentGuid = parent != nullptr ? parent->instanceId : std::string{};
    if (parent != nullptr) {
        ImGui::TextDisabled(LOCT("Create under \"%s\""), parent->name.c_str());
        ImGui::Separator();
    }

    DrawCreateObjectMenuItems(ctx, parentGuid, out);

    if (parent != nullptr) {
        ImGui::Separator();
        if (ImGui::BeginMenu(LOC("Create at Root"))) {
            DrawCreateObjectMenuItems(ctx, {}, out);
            ImGui::EndMenu();
        }
    }
}

OpResult InvokePendingObjectCreate(EditorContext& ctx, PendingObjectCreate& pending)
{
    if (!pending.IsSet()) {
        OpResult none;
        none.noChange = true;
        return none;
    }
    PendingObjectCreate taken = std::move(pending);
    pending = {};
    OpResult result = RunOperator(ctx, taken.operatorId, taken.args);
    if (!taken.moreArgs.empty()) {
        // Operator は呼ぶたびに作ったものだけを選ぶので、全部作ってから選択を束ね直す。
        std::vector<scene::EntityID> created;
        const auto collect = [&ctx, &created](const OpResult& r) {
            const OpData* ids = r.ok ? r.data.Find("ids") : nullptr;
            if (ids == nullptr || !ctx.activeScene) {
                return;
            }
            for (const OpData& guid : ids->AsArray())
                if (const scene::GameObject* go = ctx.activeScene->FindByGuid(guid.AsString())) {
                    created.push_back(go->GetID());
                }
        };
        collect(result);
        for (const OpArgs& args : taken.moreArgs) {
            OpResult more = RunOperator(ctx, taken.operatorId, args);
            collect(more);
            if (result.ok || !more.ok) {
                result = std::move(more);
            }
        }
        if (!created.empty()) {
            SelectEntities(ctx, std::move(created), SelectionReveal::Skip);
        }
        return result;
    }
    // Map Mode の絞り込み中は作った行が出ないことがあり、出ない行のリネームはキー操作を塞いだまま残る。
    const bool rowMayBeHidden = ctx.mapEditingMode && ctx.mapHierarchyFilter;
    if (result.ok && taken.beginRename && !rowMayBeHidden) {
        const OpData* ids = result.data.Find("ids");
        if (ids != nullptr && ids->AsArray().size() == 1) {
            ctx.requests.Post(request::RenameSelected{});
        }
    }
    return result;
}

} // namespace fbzz::editor
