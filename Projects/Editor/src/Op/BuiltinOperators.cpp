/// @file    BuiltinOperators.cpp
/// @brief   エディター標準操作の登録 (Operator モデル Step 1)。
/// @author  Hasegawa Jin
/// @date    2026-08-22

/// @note メニュー・ホットキー・パレットの実行可能条件は poll を共有する。
/// @note パネル表示と Recent Scenes は m_panels 等から導出するためここに重複登録しない。
/// @see Docs/design/editor-operator-model.md
#include <Editor/EditorApp.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Prefab/PrefabStructureMerge.hpp>
#include <Editor/Op/Diagnostics/ProfilerOperators.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/Viewport/ViewportCamera.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Tools/TargetPointReferenceEditing.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <imgui.h>

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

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
        enabledParam.desc     = "省略すると現在値を反転する";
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
    const auto hasScene      = [](const OpContext& c, const OpArgs&) { return c.ctx.activeScene != nullptr; };
    const auto inPrefabEdit  = [](const OpContext& c, const OpArgs&) { return c.ctx.InPrefabEditMode(); };
    const auto hasSelection  = [](const OpContext& c, const OpArgs&) { return !c.ctx.selectedEntities.empty(); };
    const auto inEditor      = [this](const OpContext&, const OpArgs&) { return m_playMode.IsInEditor(); };

    // 「シーンを編集できる状態か」— Play 中と Prefab 編集中は対象が違う。
    const auto canEditScene = [hasScene, inEditor](const OpContext& c, const OpArgs& a) {
        return hasScene(c, a) && inEditor(c, a);
    };
    const auto canEditSelection = [canEditScene, hasSelection](const OpContext& c, const OpArgs& a) {
        return canEditScene(c, a) && hasSelection(c, a);
    };

    // File
    // Prefab 編集中にシーンを新規作成/切り替えできてはいけない。
    add("scene.new", "New Scene", "File",
        "編集中のシーンを閉じて新しいシーンを作る。未保存の変更があれば確認する。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_sceneDocument->RequestNewScene(); return OpResult::Ok(); },
        [inPrefabEdit](const OpContext& c, const OpArgs& a) { return !inPrefabEdit(c, a); }, {}, OpDialog::POSSIBLE);

    add("scene.open", "Open Scene...", "File",
        "ファイルダイアログからシーンを開く。未保存の変更があれば確認する。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_sceneDocument->RequestOpenSceneFromDialog(); return OpResult::Ok(); },
        [hasScene, inPrefabEdit](const OpContext& c, const OpArgs& a) { return hasScene(c, a) && !inPrefabEdit(c, a); },
        {}, OpDialog::REQUIRED);

    // Prefab 編集中は SaveScene が SavePrefabEdit へ読み替わるため、ここでは禁じない。
    // Ctrl+S はインライン編集した未保存アセットも一緒に保存する。
    add("scene.save", "Save", "File",
        "現在のシーンと未保存のアセットを保存する (Prefab 編集中は編集中の Prefab を保存する)。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) {
            if (m_sceneDocument->RejectWhileSceneSaving()) {
                return OpResult::Err("SCENE_SAVE_BUSY", "Scene save is in progress.");
            }
            const int failedAssets = AssetDirtyRegistry::SaveAll();
            m_sceneDocument->SaveScene(true);
            if (failedAssets != 0 || AssetDirtyRegistry::HasAny()) {
                return OpResult::Err("ASSET_SAVE_FAILED", "Some assets could not be saved.");
            }
            return OpResult::Ok();
        },
        hasScene, {}, OpDialog::POSSIBLE);

    add("scene.save_as", "Save Scene As...", "File",
        "保存先を選び直してシーンを保存する。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_sceneDocument->SaveSceneAsDialog(true); return OpResult::Ok(); },
        [hasScene, inPrefabEdit](const OpContext& c, const OpArgs& a) { return hasScene(c, a) && !inPrefabEdit(c, a); },
        {}, OpDialog::REQUIRED);

    add("asset.save_all", "Save All Assets", "File",
        "未保存の編集を持つアセットをまとめて保存する。",
        OpKind::Action,
        [](OpContext&, const OpArgs&) {
            if (AssetDirtyRegistry::SaveAll() != 0 || AssetDirtyRegistry::HasAny()) {
                return OpResult::Err("ASSET_SAVE_FAILED", "Some assets could not be saved.");
            }
            return OpResult::Ok();
        },
        [](const OpContext&, const OpArgs&) { return AssetDirtyRegistry::HasAny(); });

    add("app.exit", "Exit", "File",
        "エディターを終了する。未保存の変更があれば確認する。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_sceneDocument->RequestExit(); return OpResult::Ok(); }, {}, {}, OpDialog::POSSIBLE);

    // Edit
    add("edit.undo", "Undo", "Edit",
        "直前の編集を取り消す。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { return c.undo.Undo() ? OpResult::Ok() : OpResult::Err("UNDO_CONFLICT", c.undo.LastDiagnostic()); },
        [](const OpContext& c, const OpArgs&) { return c.undo.CanUndo(); });

    add("edit.redo", "Redo", "Edit",
        "取り消した編集をやり直す。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { return c.undo.Redo() ? OpResult::Ok() : OpResult::Err("REDO_CONFLICT", c.undo.LastDiagnostic()); },
        [](const OpContext& c, const OpArgs&) { return c.undo.CanRedo(); });

    // Mutation は Undo コマンドを返し、レジストリだけが UndoStack へ積む。
    add("edit.delete_selected", "Delete Selected", "Edit",
        "選択中の GameObject を削除する。",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) {
            OpResult result;
            result.command = MakeDeleteSelectedCommand(c.ctx);
            return result;
        },
        canEditSelection);

    add("edit.duplicate", "Duplicate", "Edit",
        "選択中の GameObject を複製する。",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) {
            OpResult result;
            result.command = MakeDuplicateSelectedCommand(c.ctx);
            return result;
        },
        canEditSelection);

    add("edit.copy", "Copy", "Edit",
        "選択中の GameObject をクリップボードへコピーする。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            CopySelectedToClipboard(c.ctx);
            return OpResult::Ok();
        },
        canEditSelection);

    add("edit.paste", "Paste", "Edit",
        "クリップボードの GameObject を貼り付ける。",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) {
            OpResult result;
            result.command = MakePasteClipboardCommand(c.ctx);
            return result;
        },
        [canEditScene](const OpContext& c, const OpArgs& a) {
            return canEditScene(c, a) && HasGameObjectClipboard();
        });

    add("edit.paste_as_child", "Paste As Child", "Edit",
        "クリップボードの GameObject を、1 件だけ選択したノードの子として貼り付ける。",
        OpKind::Mutation,
        [](OpContext& c, const OpArgs&) {
            OpResult result;
            result.command = MakePasteClipboardCommand(c.ctx, c.ctx.PrimarySelected());
            return result;
        },
        [canEditScene](const OpContext& c, const OpArgs& a) {
            return canEditScene(c, a) && c.ctx.selectedEntities.size() == 1
                && c.ctx.GetSelectedGO() && HasGameObjectClipboard();
        });

    add("edit.rename", "Rename", "Edit",
        "Hierarchy で選択中のノード名をインライン編集する。",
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
        "ロックされていない全 GameObject を選択する。",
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
        "選択を解除する。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            ClearEntitySelection(c.ctx);
            return OpResult::Ok();
        },
        hasSelection);

    add("select.back", "Selection Back", "Selection",
        "選択履歴を 1 つ前へ戻る。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { NavigateSelectionHistory(-1); return OpResult::Ok(); });

    add("select.forward", "Selection Forward", "Selection",
        "選択履歴を 1 つ先へ進む。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { NavigateSelectionHistory(1); return OpResult::Ok(); });

    // Viewport
    add("view.frame_selected", "Frame Selected", "Viewport",
        "選択中のオブジェクトが収まる位置へ Scene View カメラを寄せる。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            math::Vector3 center{};
            float radius = 0.0f;
            if (!ComputeSelectionBounds(c.ctx, center, radius)) {
                return OpResult::Err("NO_BOUNDS", "選択からバウンズを計算できませんでした");
            }
            c.ctx.focusTargetPosition    = center;
            c.ctx.focusTargetRadius      = radius;
            c.ctx.requests.Post(request::FocusOnSelected{});
            return OpResult::Ok();
        },
        hasSelection);

    // 軸ビュー操作はメニュー・パレット・ホットキー・AI で同じ経路を共有する。
    add("view.toggle_projection", "Toggle Orthographic", "Viewport",
        "Scene View を遠近投影 / 平行投影で切り替える。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            if (!c.ctx.editorCamera) {
                return OpResult::Err("NO_CAMERA", "Scene View カメラがありません");
            }
            SetEditorCameraProjection(c.ctx,
                IsEditorCameraOrthographic(c.ctx) ? renderer::ProjectionMode::Perspective
                                                  : renderer::ProjectionMode::Orthographic);
            return OpResult::Ok();
        },
        {},
        [](const OpContext& c, const OpArgs&) { return IsEditorCameraOrthographic(c.ctx); });

    struct AxisViewEntry { const char* id; const char* label; AxisView view; };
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
            "注視点を保ったまま、その軸の真正面へ視点を向ける。",
            OpKind::Action,
            [view](OpContext& c, const OpArgs&) {
                if (!c.ctx.editorCamera) {
                    return OpResult::Err("NO_CAMERA", "Scene View カメラがありません");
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
    add("gizmo.move", "Gizmo: Move", "Gizmo",
        "ギズモを移動モードにする。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.gizmoMode = EditorContext::GizmoMode::Translate;
            return OpResult::Ok();
        }, gizmoEnabled,
        [](const OpContext& c, const OpArgs&) {
            return c.ctx.gizmoMode == EditorContext::GizmoMode::Translate;
        });

    add("gizmo.rotate", "Gizmo: Rotate", "Gizmo",
        "ギズモを回転モードにする。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.gizmoMode = EditorContext::GizmoMode::Rotate;
            return OpResult::Ok();
        }, gizmoEnabled,
        [](const OpContext& c, const OpArgs&) {
            return c.ctx.gizmoMode == EditorContext::GizmoMode::Rotate;
        });

    add("gizmo.scale", "Gizmo: Scale", "Gizmo",
        "ギズモをスケールモードにする。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.gizmoMode = EditorContext::GizmoMode::Scale;
            return OpResult::Ok();
        }, gizmoEnabled,
        [](const OpContext& c, const OpArgs&) {
            return c.ctx.gizmoMode == EditorContext::GizmoMode::Scale;
        });

    add("gizmo.toggle_space", "Gizmo: World / Local", "Gizmo",
        "ギズモの座標系を World と Local で切り替える。",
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
        "ギズモの基準点を Pivot と Center で切り替える。",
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

    add("gizmo.toggle_snap", "Toggle Grid Snap", "Gizmo",
        "グリッドスナップの ON / OFF を切り替える。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.snapEnabled = !c.ctx.snapEnabled;
            return OpResult::Ok();
        }, gizmoEnabled,
        [](const OpContext& c, const OpArgs&) { return c.ctx.snapEnabled; });

    // Play
    RegisterStandalonePlayOperators(m_operators);
    // C# ビルド適用中とシェーダー再コンパイル中は Play 開始を拒否する。
    const auto buildBusy = [](const OpContext& c, const OpArgs&) {
        return (c.ctx.packageBuild && c.ctx.packageBuild->IsRunning()) || c.ctx.managedBuildBusy
            || c.ctx.hotReloadState == EditorContext::HotReloadState::Compiling
            || c.ctx.hotReloadState == EditorContext::HotReloadState::Reloading;
    };

    add("play.start", "Play", "Play",
        "Play モードを開始する。",
        OpKind::Action,
        [this](OpContext& c, const OpArgs&) { m_playMode.StartSession(false, c.source == OpInvocationSource::INTERACTIVE); return OpResult::Ok(); },
        [this, hasScene, inEditor, buildBusy](const OpContext& c, const OpArgs& a) {
            return hasScene(c, a) && inEditor(c, a) && !m_standalonePlay.IsActive()
                && !m_playMode.IsShadowBakePending() && !buildBusy(c, a);
        });

    add("play.stop", "Stop", "Play",
        "Play モードを停止して編集状態へ戻す。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_playMode.StopSession(); return OpResult::Ok(); },
        [this, hasScene, inEditor](const OpContext& c, const OpArgs& a) {
            return m_playMode.IsShadowBakePending() || m_standalonePlay.IsActive() || (hasScene(c, a) && !inEditor(c, a));
        });

    // 開始と停止を 1 キーへまとめたもの。停止は常に許し、開始だけ buildBusy を見る。
    add("play.toggle", "Play / Stop", "Play",
        "Play モードを開始/停止する。",
        OpKind::Action,
        [this](OpContext& c, const OpArgs&) { m_playMode.ToggleSession(c.source == OpInvocationSource::INTERACTIVE); return OpResult::Ok(); },
        [this, hasScene, inEditor, buildBusy](const OpContext& c, const OpArgs& a) {
            if (m_standalonePlay.IsActive() || m_playMode.IsShadowBakePending()) {
                return true;
            }
            if (!hasScene(c, a)) {
                return false;
            }
            return inEditor(c, a) ? !buildBusy(c, a) : true;
        });

    add("play.pause", "Pause", "Play",
        "Play 中のシーンを一時停止する / 再開する。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_playMode.Pause(); return OpResult::Ok(); },
        [inEditor](const OpContext& c, const OpArgs& a) { return !inEditor(c, a); });

    add("play.step", "Step", "Play",
        "一時停止中のシーンを 1 フレームだけ進める。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_playMode.RequestStep(); return OpResult::Ok(); },
        [this](const OpContext&, const OpArgs&) { return m_playMode.IsPaused(); });

    ManagedScriptEditor::RegisterOperator(m_operators);
    RegisterPackageBuildOperators(m_operators);

    // Tools
    add("tools.map_editing_mode", "Map Editing Mode", "Tools",
        "マップ編集用のレイアウトへ切り替える。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) {
            c.ctx.requests.Post(request::ToggleMapEditingMode{});
            return OpResult::Ok();
        },
        canEditScene,
        [](const OpContext& c, const OpArgs&) { return c.ctx.mapEditingMode; });

    add("tools.build_settings", "Build Settings...", "Tools",
        "ビルド設定を開く。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenBuildSettings{}); return OpResult::Ok(); });

    add("tools.project_settings", "Project Settings...", "Tools",
        "プロジェクト設定を開く。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenProjectSettings{}); return OpResult::Ok(); });

    add("tools.analysis", "Performance Profiler", "Tools",
        "Performance Profiler を開く。",
        OpKind::Action,
        [](OpContext& c, const OpArgs&) { c.ctx.requests.Post(request::OpenAnalysis{}); return OpResult::Ok(); });

    add("tools.script_profiler", "Script Profiler", "Tools", "Script Profiler を開く。", OpKind::Action,
        [this](OpContext&, const OpArgs&) { InvokePanelFocus(FindPanelByName("Script Profiler")); return OpResult::Ok(); });
    add("tools.memory_debug", "Memory Debug", "Tools", "Memory Debug を開く。", OpKind::Action,
        [this](OpContext&, const OpArgs&) { InvokePanelFocus(FindPanelByName("Memory Debug")); return OpResult::Ok(); });

    addWindowToggle("tools.terrain", "Terrain Tool",
        "地形編集ツールウィンドウの表示。", &EditorContext::showTerrainTool);

    // Panels
    add("panel.command_palette", "Command Palette", "Panels",
        "コマンドパレットを開く。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) { m_commandPaletteOpen = true; return OpResult::Ok(); });

    add("panel.shortcut_list", "Shortcut List", "Panels",
        "ショートカット一覧オーバーレイの表示を切り替える。",
        OpKind::Action,
        [this](OpContext&, const OpArgs&) {
            m_showShortcutsOverlay = !m_showShortcutsOverlay;
            return OpResult::Ok();
        },
        {},
        [this](const OpContext&, const OpArgs&) { return m_showShortcutsOverlay; });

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

} // namespace fbzz::editor
