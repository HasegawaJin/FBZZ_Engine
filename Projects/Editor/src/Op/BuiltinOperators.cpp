/// @file    BuiltinOperators.cpp
/// @brief   エディター標準操作の登録 (Operator モデル Step 1)。
/// @author  Hasegawa Jin
/// @date    2026-08-22

/// @note メニュー・ホットキー・パレットの実行可能条件は poll を共有する。
/// @note パネル表示と Recent Scenes は m_panels 等から導出するためここに重複登録しない。
/// @see Docs/design/editor-operator-model.md
#include "Op/Scene/SceneFileOperators.hpp"
#include <Editor/EditorApp.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Prefab/PrefabStructureMerge.hpp>
#include <Editor/Op/Diagnostics/ProfilerOperators.hpp>
#include <Editor/Panels/Diagnostics/ProfilerPanel.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/Viewport/ViewportCamera.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Tools/TargetPointReferenceEditing.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <imgui.h>

#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

/// @brief Undo コマンドだけを持つ結果 (適用はレジストリが行う)。
OpResult CommandResult(std::unique_ptr<ICommand> command)
{
    OpResult result;
    result.command = std::move(command);
    return result;
}

} // namespace

void EditorApp::RegisterBuiltinOperators()
{
    // 引数付き操作は params を宣言し、EditorContext だけで完結する操作は OperatorGroups へ置く。
    auto add = [this](const char* id, const char* label, const char* category,
                      const char* desc, OpKind kind,
                      OpExec exec, OpPoll poll = {}, OpCheck checked = {}, OpDialog dialog = OpDialog::UNSPECIFIED) {
        EditorOperator op;
        op.id       = id;
        op.label    = label;
        op.category = category;
        op.desc     = desc;
        op.kind     = kind;
        op.exec     = std::move(exec);
        op.poll     = std::move(poll);
        op.checked  = std::move(checked);
        op.dialog   = dialog;
        m_operators.Register(std::move(op));
    };

    // 表示トグルは enabled の省略で反転、指定時はその値へ変更する。
    const auto addWindowToggle = [this](const char* id, const char* label, const char* desc,
                                        bool EditorContext::*field) {
        EditorOperator op;
        op.id       = id;
        op.label    = label;
        op.category = "Tools";
        op.desc     = desc;
        op.kind     = OpKind::Action;

        OpParam enabledParam;
        enabledParam.name     = "enabled";
        enabledParam.type     = OpParamType::Bool;
        enabledParam.desc     = "Toggles the current value when omitted";
        enabledParam.required = false;
        op.params = { enabledParam };

        op.checked = [field](const OpContext& c, const OpArgs&) { return c.ctx.*field; };
        op.exec = [field](OpContext& c, const OpArgs& args) -> OpResult {
            bool& value = c.ctx.*field;
            const bool next = args.Has("enabled") ? args.GetBool("enabled") : !value;
            OpResult result;
            result.noChange = (next == value);
            value = next;
            return result;
        };
        m_operators.Register(std::move(op));
    };

    // 共通の述語
    // メニュー・ホットキー・パレットは同じ条件を共有する。
    const auto hasScene = [](const OpContext& c, const OpArgs&) { return c.ctx.activeScene != nullptr; };
    const auto inPrefabEdit = [](const OpContext& c, const OpArgs&) { return c.ctx.InPrefabEditMode(); };
    const auto hasSelection = [](const OpContext& c, const OpArgs&) { return !c.ctx.selectedEntities.empty(); };
    const auto inEditor = [this](const OpContext&, const OpArgs&) { return m_playMode.IsInEditor(); };

    // 「シーンを編集できる状態か」— Play 中と Prefab 編集中は対象が違う。
    const auto canEditScene = [hasScene, inEditor](const OpContext& c, const OpArgs& a) {
        return hasScene(c, a) && inEditor(c, a);
    };
    const auto canEditSelection = [canEditScene, hasSelection](const OpContext& c, const OpArgs& a) {
        return canEditScene(c, a) && hasSelection(c, a);
    };

    // File
    // Prefab 編集中にシーンを新規作成/切り替えできてはいけない。
    add("scene.new", "New Scene", "File", "Closes the scene being edited and creates a new one. Asks for confirmation if there are unsaved changes.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_sceneDocument->RequestNewScene(); return OpResult::Ok(); }, [inPrefabEdit](const OpContext& c, const OpArgs& a) { return !inPrefabEdit(c, a); }, {}, OpDialog::POSSIBLE);

    // path を渡す呼び出し (AI バス) はダイアログを開かず直接実行する。
    m_operators.Register(MakeSceneOpenOperator([this]() { m_sceneDocument->RequestOpenSceneFromDialog(); }));

    // Prefab 編集中は SaveScene が SavePrefabEdit へ読み替わるため、ここでは禁じない。
    // Ctrl+S はインライン編集した未保存アセットも一緒に保存する。
    m_operators.Register(MakeSceneSaveOperator([this]() -> OpResult {
        if (m_sceneDocument->RejectWhileSceneSaving()) {
            return OpResult::Err("SCENE_SAVE_BUSY", "Scene save is in progress.");
        }
        const int failedAssets = AssetDirtyRegistry::SaveAll();
        m_sceneDocument->SaveScene(true);
        if (failedAssets != 0 || AssetDirtyRegistry::HasAny()) {
            return OpResult::Err("ASSET_SAVE_FAILED", "Some assets could not be saved.");
        }
        return OpResult::Ok();
    }));

    add("scene.save_as", "Save Scene As...", "File", "Saves the scene to a newly chosen location.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_sceneDocument->SaveSceneAsDialog(true); return OpResult::Ok(); }, [hasScene, inPrefabEdit](const OpContext& c, const OpArgs& a) { return hasScene(c, a) && !inPrefabEdit(c, a); }, {}, OpDialog::REQUIRED);

    add("asset.save_all", "Save All Assets", "File", "Saves all assets that have unsaved edits.", OpKind::Action, [](OpContext&, const OpArgs&) {
            if (AssetDirtyRegistry::SaveAll() != 0 || AssetDirtyRegistry::HasAny()) {
                return OpResult::Err("ASSET_SAVE_FAILED", "Some assets could not be saved.");
            }
            return OpResult::Ok(); }, [](const OpContext&, const OpArgs&) { return AssetDirtyRegistry::HasAny(); });

    add("app.exit", "Exit", "File", "Quits the editor. Asks for confirmation if there are unsaved changes.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_sceneDocument->RequestExit(); return OpResult::Ok(); }, {}, {}, OpDialog::POSSIBLE);

    // Edit
    add("edit.undo", "Undo", "Edit", "Undoes the last edit.", OpKind::Action, [](OpContext& c, const OpArgs&) { return c.undo.Undo() ? OpResult::Ok() : OpResult::Err("UNDO_CONFLICT", c.undo.LastDiagnostic()); }, [](const OpContext& c, const OpArgs&) { return c.undo.CanUndo(); });

    add("edit.redo", "Redo", "Edit", "Redoes the edit that was undone.", OpKind::Action, [](OpContext& c, const OpArgs&) { return c.undo.Redo() ? OpResult::Ok() : OpResult::Err("REDO_CONFLICT", c.undo.LastDiagnostic()); }, [](const OpContext& c, const OpArgs&) { return c.undo.CanRedo(); });

    // Mutation は Undo コマンドを返し、レジストリだけが UndoStack へ積む。
    add("edit.delete_selected", "Delete Selected", "Edit",
        "Deletes the selected GameObjects.",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) { return CommandResult(MakeDeleteSelectedCommand(c.ctx)); },
        canEditSelection);

    add("edit.duplicate", "Duplicate", "Edit",
        "Duplicates the selected GameObjects.",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) { return CommandResult(MakeDuplicateSelectedCommand(c.ctx)); },
        canEditSelection);

    add("edit.copy", "Copy", "Edit",
        "Copies the selected GameObjects to the clipboard.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            CopySelectedToClipboard(c.ctx);
            return OpResult::Ok();
        },
        canEditSelection);

    add("edit.paste", "Paste", "Edit",
        "Pastes the GameObjects from the clipboard.",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) { return CommandResult(MakePasteClipboardCommand(c.ctx)); },
        [canEditScene](const OpContext& c, const OpArgs& a) {
            return canEditScene(c, a) && HasGameObjectClipboard();
        });

    add("edit.paste_as_child", "Paste As Child", "Edit",
        "Pastes the GameObjects from the clipboard as children of the single selected node.",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) { return CommandResult(MakePasteClipboardCommand(c.ctx, c.ctx.PrimarySelected())); },
        [canEditScene](const OpContext& c, const OpArgs& a) {
            return canEditScene(c, a) && c.ctx.selectedEntities.size() == 1
                && c.ctx.GetSelectedGO() && HasGameObjectClipboard();
        });

    add("edit.rename", "Rename", "Edit",
        "Starts inline editing of the selected node name in the Hierarchy.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.requests.Post(request::RenameSelected{});
            return OpResult::Ok();
        },
        [canEditScene](const OpContext& c, const OpArgs& a) {
            return canEditScene(c, a) && c.ctx.selectedEntities.size() == 1;
        });

    // Selection
    add("select.all", "Select All", "Selection",
        "Selects all GameObjects that are not locked.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            auto& scene = *c.ctx.activeScene;
            std::unordered_set<const scene::GameObject*> locked;
            locked.reserve(c.ctx.lockedEntities.size());
            for (const auto id : c.ctx.lockedEntities)
                if (const auto* object = scene.GetGameObject(id)) {
                    locked.insert(object);
                }
            std::vector<scene::EntityID> all;
            all.reserve(scene.GameObjectCount());
            for (auto& go : scene.GameObjects())
                if (!locked.contains(&go)) {
                    all.push_back(go.GetID());
                }
            // 全選択で Hierarchy を先頭へ飛ばさない (どこを見ていたか分からなくなる)。
            SelectEntities(c.ctx, std::move(all), SelectionReveal::Skip);
            return OpResult::Ok();
        },
        canEditScene);

    add("select.clear", "Clear Selection", "Selection",
        "Clears the selection.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            ClearEntitySelection(c.ctx);
            return OpResult::Ok();
        },
        hasSelection);

    add("select.back", "Selection Back", "Selection",
        "Goes back one step in the selection history.",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { NavigateSelectionHistory(-1); return OpResult::Ok(); });

    add("select.forward", "Selection Forward", "Selection",
        "Goes forward one step in the selection history.",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { NavigateSelectionHistory(1); return OpResult::Ok(); });

    // Viewport
    add("view.frame_selected", "Frame Selected", "Viewport",
        "Moves the Scene View camera to a position that frames the selected objects.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            math::Vector3 center{};
            float radius = 0.0f;
            if (!ComputeSelectionBounds(c.ctx, center, radius)) {
                return OpResult::Err("NO_BOUNDS", "Could not compute bounds from the selection");
            }
            c.ctx.focusTargetPosition    = center;
            c.ctx.focusTargetRadius      = radius;
            c.ctx.requests.Post(request::FocusOnSelected{});
            return OpResult::Ok();
        },
        hasSelection);

    // 軸ビュー操作はメニュー・パレット・ホットキー・AI で同じ経路を共有する。
    add("view.toggle_projection", "Toggle Orthographic", "Viewport", "Switches the Scene View between perspective and orthographic projection.", OpKind::Action, [](OpContext& c, const OpArgs&) {
            if (!c.ctx.editorCamera) {
                return OpResult::Err("NO_CAMERA", "No Scene View camera");
            }
            SetEditorCameraProjection(c.ctx,
                IsEditorCameraOrthographic(c.ctx) ? renderer::ProjectionMode::Perspective
                                                  : renderer::ProjectionMode::Orthographic);
            return OpResult::Ok(); }, {}, [](const OpContext& c, const OpArgs&) { return IsEditorCameraOrthographic(c.ctx); });

    struct AxisViewEntry {
        const char* id; ///< Op の ID。
        const char* label; ///< 表示名。
        AxisView view; ///< 対応する視点の向き。
    };
    static constexpr AxisViewEntry kAxisViews[] = {
        { "view.axis_front",  "View Front",  AxisView::Front  },
        { "view.axis_back",   "View Back",   AxisView::Back   },
        { "view.axis_left",   "View Left",   AxisView::Left   },
        { "view.axis_right",  "View Right",  AxisView::Right  },
        { "view.axis_top",    "View Top",    AxisView::Top    },
        { "view.axis_bottom", "View Bottom", AxisView::Bottom },
    };
    for (const AxisViewEntry& entry : kAxisViews) {
        const AxisView view = entry.view;
        add(entry.id, entry.label, "Viewport",
            "Aligns the view straight along that axis while keeping the focus point.",
            OpKind::Action,
            [view](OpContext& c, const OpArgs&) {
                if (!c.ctx.editorCamera) {
                    return OpResult::Err("NO_CAMERA", "No Scene View camera");
                }
                SetEditorCameraAxisView(c.ctx, view);
                return OpResult::Ok();
            });
    }

    // Gizmo
    // 右ドラッグ中の W/A/S/D はカメラ移動と衝突するため、poll でギズモ切替を無効にする。
    const auto gizmoEnabled = [inEditor](const OpContext& c, const OpArgs& a) {
        return !ImGui::IsMouseDown(ImGuiMouseButton_Right)
            && (inEditor(c, a) || (c.ctx.playMode && c.ctx.playMode->CanEditTemporaryScene(c.ctx.activeScene)));
    };

    // 排他的なギズモモードは checked を通じて現在値を公開する。
    const auto addGizmoMode = [&add, &gizmoEnabled](const char* id, const char* label, const char* desc, EditorContext::GizmoMode mode) {
        add(id, label, "Gizmo", desc, OpKind::Action,
            [mode](OpContext& c, const OpArgs&) {
                c.ctx.gizmoMode = mode;
                return OpResult::Ok();
            }, gizmoEnabled,
            [mode](const OpContext& c, const OpArgs&) {
                return c.ctx.gizmoMode == mode;
            });
    };

    addGizmoMode("gizmo.move", "Gizmo: Move",
        "Sets the gizmo to translate mode.",
        EditorContext::GizmoMode::Translate);
    addGizmoMode("gizmo.rotate", "Gizmo: Rotate",
        "Sets the gizmo to rotate mode.",
        EditorContext::GizmoMode::Rotate);
    addGizmoMode("gizmo.scale", "Gizmo: Scale",
        "Sets the gizmo to scale mode.",
        EditorContext::GizmoMode::Scale);

    add("gizmo.toggle_space", "Gizmo: World / Local", "Gizmo",
        "Switches the gizmo coordinate space between World and Local.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.gizmoSpace = (c.ctx.gizmoSpace == EditorContext::GizmoSpace::World)
                ? EditorContext::GizmoSpace::Local
                : EditorContext::GizmoSpace::World;
            return OpResult::Ok();
        }, gizmoEnabled,
        // チェック = Local (World が既定なので、切り替わっている側を示す)。
        [](const OpContext& c, const OpArgs&) {
            return c.ctx.gizmoSpace == EditorContext::GizmoSpace::Local;
        });

    add("gizmo.toggle_pivot", "Gizmo: Pivot / Center", "Gizmo",
        "Switches the gizmo reference point between Pivot and Center.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.gizmoPivot = (c.ctx.gizmoPivot == EditorContext::GizmoPivot::Pivot)
                ? EditorContext::GizmoPivot::Center
                : EditorContext::GizmoPivot::Pivot;
            return OpResult::Ok();
        }, gizmoEnabled,
        [](const OpContext& c, const OpArgs&) {
            return c.ctx.gizmoPivot == EditorContext::GizmoPivot::Center;
        });

    add("gizmo.toggle_snap", "Toggle Grid Snap", "Gizmo", "Toggles grid snapping on or off.", OpKind::Action, [](OpContext& c, const OpArgs&) {
            c.ctx.snapEnabled = !c.ctx.snapEnabled;
            return OpResult::Ok(); }, gizmoEnabled, [](const OpContext& c, const OpArgs&) { return c.ctx.snapEnabled; });

    // Play
    RegisterStandalonePlayOperators(m_operators);
    // C# ビルド適用中とシェーダー再コンパイル中は Play 開始を拒否する。
    const auto buildBusy = [](const OpContext& c, const OpArgs&) {
        return (c.ctx.packageBuild && c.ctx.packageBuild->IsRunning()) || c.ctx.managedBuildBusy
            || c.ctx.hotReloadState == EditorContext::HotReloadState::Compiling
            || c.ctx.hotReloadState == EditorContext::HotReloadState::Reloading;
    };

    add("play.start", "Play", "Play", "Starts Play mode.", OpKind::Action, [this](OpContext& c, const OpArgs&) { m_playMode.StartSession({.allowPhysicalInput = c.source == OpInvocationSource::INTERACTIVE}); return OpResult::Ok(); }, [this, hasScene, inEditor, buildBusy](const OpContext& c, const OpArgs& a) { return hasScene(c, a) && inEditor(c, a) && !m_standalonePlay.IsActive() && !m_playMode.IsShadowBakePending() && !buildBusy(c, a); });

    add("play.stop", "Stop", "Play", "Stops Play mode and returns to the editing state.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_playMode.StopSession(); return OpResult::Ok(); }, [this, hasScene, inEditor](const OpContext& c, const OpArgs& a) { return m_playMode.IsShadowBakePending() || m_standalonePlay.IsActive() || (hasScene(c, a) && !inEditor(c, a)); });

    // 開始と停止を 1 キーへまとめたもの。停止は常に許し、開始だけ buildBusy を見る。
    add("play.toggle", "Play / Stop", "Play", "Starts or stops Play mode.", OpKind::Action, [this](OpContext& c, const OpArgs&) { m_playMode.ToggleSession(c.source == OpInvocationSource::INTERACTIVE); return OpResult::Ok(); }, [this, hasScene, inEditor, buildBusy](const OpContext& c, const OpArgs& a) {
            if (m_standalonePlay.IsActive() || m_playMode.IsShadowBakePending()) {
                return true;
            }
            if (!hasScene(c, a)) {
                return false;
            }
            return inEditor(c, a) ? !buildBusy(c, a) : true; });

    add("play.pause", "Pause", "Play", "Pauses or resumes the scene during Play.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_playMode.Pause(); return OpResult::Ok(); }, [inEditor](const OpContext& c, const OpArgs& a) { return !inEditor(c, a); });

    add("play.step", "Step", "Play", "Advances the paused scene by one frame.", OpKind::Action, [this](OpContext&, const OpArgs&) { m_playMode.RequestStep(); return OpResult::Ok(); }, [this](const OpContext&, const OpArgs&) { return m_playMode.IsPaused(); });

    ManagedScriptEditor::RegisterOperator(m_operators);
    RegisterPackageBuildOperators(m_operators);

    // Tools
    add("tools.map_editing_mode", "Map Editing Mode", "Tools", "Switches to the layout for map editing.", OpKind::Action, [](OpContext& c, const OpArgs&) {
            c.ctx.requests.Post(request::ToggleMapEditingMode{});
            return OpResult::Ok(); }, canEditScene, [](const OpContext& c, const OpArgs&) { return c.ctx.mapEditingMode; });

    add("tools.build_settings", "Build Settings...", "Tools",
        "Opens the build settings.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenBuildSettings{}); return OpResult::Ok(); });

    add("tools.project_settings", "Project Settings...", "Tools",
        "Opens the project settings.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenProjectSettings{}); return OpResult::Ok(); });

    add("tools.analysis", "Profiler", "Tools",
        "Opens the Profiler: frame time, its cause, and the CPU, GPU, script and memory details of any recent frame.",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenAnalysis{}); return OpResult::Ok(); });

    add("tools.script_profiler", "Profiler: Scripts", "Tools", "Opens the Profiler on the C# script times.", OpKind::Action,
        [this](OpContext& c, const OpArgs&) {
            RequestProfilerTab(*c.ctx.profilerView, ProfilerTab::SCRIPTS);
            InvokePanelFocus(m_profilerPanel);
            return OpResult::Ok();
        });
    add("tools.memory_debug", "Profiler: Memory", "Tools", "Opens the Profiler on memory use and leaks.", OpKind::Action,
        [this](OpContext& c, const OpArgs&) {
            RequestProfilerTab(*c.ctx.profilerView, ProfilerTab::MEMORY);
            InvokePanelFocus(m_profilerPanel);
            return OpResult::Ok();
        });

    addWindowToggle("tools.terrain", "Terrain Tool",
        "Toggles the terrain editing tool window.", &EditorContext::showTerrainTool);

    // Panels
    add("panel.command_palette", "Command Palette", "Panels",
        "Opens the command palette.",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_commandPaletteOpen = true; return OpResult::Ok(); });

    add("panel.shortcut_list", "Shortcut List", "Panels", "Toggles the shortcut list overlay.", OpKind::Action, [this](OpContext&, const OpArgs&) {
            m_showShortcutsOverlay = !m_showShortcutsOverlay;
            return OpResult::Ok(); }, {}, [this](const OpContext&, const OpArgs&) { return m_showShortcutsOverlay; });

    // EditorApp に依存しない操作群
    // パネル操作は m_panels を必要とするため EditorApp のメンバーとして別ファイルへ置く。
    RegisterPanelOperators();
    RegisterWorkspaceOperators();
    RegisterProfilerOperators(m_operators);

    // EditorContext と UndoStack だけで完結する登録関数はパネル実装へ依存しない。
    RegisterNodeOperators(m_operators);
    RegisterTargetPointMoveOperator(m_operators);
    RegisterControlPointOperators(m_operators);
    RegisterTargetPointReferenceOperators(m_operators);
    RegisterRenderOperators(m_operators);
    RegisterInspectorOperators(m_operators);
    RegisterAnimationOperators(m_operators);
    RegisterBehaviorTreeOperators(m_operators);
    RegisterAssetOperators(m_operators);
    RegisterAssetBrowserOperators(m_operators);
    RegisterAssetSaveOperators(m_operators);
    RegisterDocumentOperators(m_operators);
    RegisterPrefabStructureMergeOperators(m_operators);
    RegisterTerrainOperators(m_operators);
    RegisterWaterfallFluidOperators(m_operators);
    RegisterWorldPartitionOperators(m_operators);
    RegisterEffectOperators(m_operators);
    RegisterComponentActionOperators(m_operators);
    RegisterCollisionCheckOperators(m_operators);
    RegisterClothOperators(m_operators);
    RegisterFiberOperators(m_operators);
    RegisterSfxOperators(m_operators);
    RegisterDeveloperOperators(m_operators);
    RegisterPixOperators(m_operators);
}

/// @brief 4 面 (メニュー / ホットキー / パレット / AI) が共有する実行文脈。
/// @note 生成箇所を 1 つにしておかないと、面ごとに違う UndoStack や EditorContext を渡す事故が起きうる。
OpContext EditorApp::MakeOpContext()
{
    return OpContext{ m_ctx, m_undoStack };
}

bool EditorApp::CanInvokeOperator(std::string_view id, const OpArgs& args)
{
    const OpContext context = MakeOpContext();
    return m_operators.CanInvoke(id, context, args);
}

OpResult EditorApp::InvokeOperator(std::string_view id, const OpArgs& args)
{
    OpContext context = MakeOpContext();
    return m_operators.Invoke(id, context, args);
}

OpResult EditorApp::RunOperator(std::string_view id, const OpArgs& args)
{
    return RunNotifyingFailure(m_ctx, id, [&] { return InvokeOperator(id, args); });
}

} // namespace fbzz::editor
