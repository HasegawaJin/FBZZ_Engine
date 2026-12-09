/// @file    AnimationOperators.cpp
/// @brief   Animation Graph とアセット保存の Operator。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// AI が Animator の構造を編集した結果を保存する手段と、キャンバスの自動整列を Operator として公開する。
/// 保存手段が無いと、「編集は成功したのに次に開くと元に戻っている」形でしか気づけない。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include "Op/Animation/AnimationOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/AnimatorGraphOps.hpp>
#include <Editor/GraphEditor/GraphLayout.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorControllerBinding.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief Animation Graph パネルが開いている Controller ドキュメント。
/// @note レイアウト (graphLayouts) も dirty 登録も「今開いているドキュメント」単位で、閉じたファイルへ
///       直接書くとパネルの編集中モデルと食い違う 2 つの真実ができる。
scene::AnimatorComponent* OpenController(const OpContext& c, std::string* pathOut)
{
    if (!c.ctx.animationControllerEditor) {
        return nullptr;
    }
    if (c.ctx.animationControllerEditorPath.empty()) {
        return nullptr;
    }
    if (pathOut != nullptr) {
        *pathOut = c.ctx.animationControllerEditorPath;
    }
    return c.ctx.animationControllerEditor.get();
}

bool HasOpenController(const OpContext& c, const OpArgs&)
{
    return OpenController(c, nullptr) != nullptr;
}

/// @brief node 引数 (空なら選択中) の Animator を返す。見つからなければ nullptr。
scene::GameObject* ResolveAnimatorOwner(const OpContext& c, const OpArgs& args)
{
    const std::string nodeId = args.GetString("node");
    if (nodeId.empty()) {
        return c.ctx.GetSelectedGO();
    }
    return c.ctx.activeScene ? c.ctx.activeScene->FindByGuid(nodeId) : nullptr;
}

/// @brief Controller 未設定の Animator の現在の設定から .animcontroller を作り、その Animator へ割り当てる。
OpResult CreateControllerFromCurrent(OpContext& c, const OpArgs& args)
{
    scene::GameObject* owner = ResolveAnimatorOwner(c, args);
    auto* animator = owner ? owner->GetComponent<scene::AnimatorComponent>() : nullptr;
    if (animator == nullptr) {
        return OpResult::Err("NO_ANIMATOR", "The target has no AnimatorComponent.");
    }
    if (!animator->controllerPath.empty()) {
        return OpResult::Err("ALREADY_ASSIGNED", "A Controller is already assigned: " + animator->controllerPath);
    }

    // 保存先: <projectRoot>/Assets/Animation/<name>.animcontroller (重複時は連番付き)。
    const std::string directory = c.ctx.projectRoot + "/Assets/Animation";
    util::dir_util::EnsureDirectory(directory);
    std::string safeName = owner->name.empty() ? "Animator" : owner->name;
    for (char& character : safeName) {
        const bool valid = std::isalnum(static_cast<unsigned char>(character)) || character == '_' || character == '-';
        if (!valid) {
            character = '_';
        }
    }
    std::string path = directory + "/" + safeName + ".animcontroller";
    for (int suffix = 1; util::file_io::Exists(path) && suffix < 10000; ++suffix) {
        path = directory + "/" + safeName + " " + std::to_string(suffix) + ".animcontroller";
    }

    // ファイルへ書けたときだけ Animator へ結ぶ。失敗時は何も変えない。
    const auto controller = scene::MakeAnimatorControllerAsset(*animator);
    if (!asset::SaveAnimatorControllerAsset(path, controller)) {
        return OpResult::Err("SAVE_FAILED", "Cannot save the Controller: " + path);
    }
    animator->controllerPath = NormalizeAssetPath(path);
    animator->loadedControllerPath = animator->controllerPath;
    SelectAsset(c.ctx, path);
    c.ctx.requests.Post(request::RefreshAssetBrowser{});
    if (c.ctx.markSceneDirty) {
        c.ctx.markSceneDirty();
    }

    OpResult result;
    auto data = OpData::MakeObject();
    data.Set("controllerPath", animator->controllerPath);
    result.data = std::move(data);
    return result;
}

} // namespace

void RegisterAnimationOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op;
        op.id       = "animation.auto_layout";
        op.label    = "Auto Layout States";
        op.category = "Animation";
        op.desc     = "Rearranges the states of the open Animator Controller into columns by transition depth."
                      "The default state is the root, so the leftmost column is the starting point."
                      "This is the same implementation as the Editor's Auto Layout, so coordinates do not move when a person re-aligns.";
        op.caution  = "Existing node placement is lost (can be restored with Undo).";
        op.kind     = OpKind::Mutation;
        op.undoLabel = "AI: Auto Layout Animator";
        op.poll     = HasOpenController;
        op.exec     = [](OpContext& c, const OpArgs&) -> OpResult {
            std::string path;
            scene::AnimatorComponent* animator = OpenController(c, &path);
            if (animator == nullptr)
                return OpResult::Err("NO_CONTROLLER",
                                     "Open a .animcontroller in the Animation Graph.");

            GraphLayout& layout = c.ctx.graphLayouts[path];
            const GraphLayout before = layout;
            AutoLayoutAnimatorStates(layout, *animator);
            const GraphLayout after = layout;

            MarkAnimatorControllerDirty(c.ctx);

            EditorContext* context = &c.ctx;
            OpResult result;
            result.command = std::make_unique<LambdaCommand>(
                "AI: Auto Layout Animator",
                [context, path, after]() { context->graphLayouts[path] = after; },
                [context, path, before]() { context->graphLayouts[path] = before; });
            return result;
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "animation.set_state_position";
        op.label    = "Set State Position";
        op.category = "Animation";
        op.desc     = "Sets the canvas coordinates of a state."
                      "Use this to fix only the spots you dislike after auto_layout, one by one.";
        op.kind     = OpKind::Mutation;
        op.undoLabel = "AI: Move Animator State";
        op.poll     = HasOpenController;

        OpParam stateParam;
        stateParam.name = "state";
        stateParam.type = OpParamType::String;
        stateParam.desc = "State name (states[].name of animation_get_graph)";
        OpParam xParam;
        xParam.name = "x";
        xParam.type = OpParamType::Float;
        xParam.desc = "Canvas X coordinate";
        OpParam yParam;
        yParam.name = "y";
        yParam.type = OpParamType::Float;
        yParam.desc = "Canvas Y coordinate";
        op.params = { stateParam, xParam, yParam };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            std::string path;
            scene::AnimatorComponent* animator = OpenController(c, &path);
            if (animator == nullptr)
                return OpResult::Err("NO_CONTROLLER",
                                     "Open a .animcontroller in the Animation Graph.");

            const std::string stateName = args.GetString("state");
            // 実在しないステート名を黙って受けると、座標だけが亡霊として layout に残り、
            // 「設定したのに動かない」という形でしか現れない。
            const bool exists = std::any_of(
                animator->states.begin(), animator->states.end(),
                [&stateName](const scene::AnimationState& s) { return s.name == stateName; });
            if (!exists) {
                return OpResult::Err("UNKNOWN_STATE", "No such state: " + stateName);
            }

            GraphLayout& layout = c.ctx.graphLayouts[path];
            const auto found = layout.nodePositions.find(stateName);
            const bool  hadPosition = found != layout.nodePositions.end();
            const ImVec2 before = hadPosition ? found->second : ImVec2(0.0f, 0.0f);
            const ImVec2 after(args.GetFloat("x"), args.GetFloat("y"));

            layout.nodePositions[stateName] = after;
            MarkAnimatorControllerDirty(c.ctx);

            EditorContext* context = &c.ctx;
            OpResult result;
            result.command = std::make_unique<LambdaCommand>(
                "AI: Move Animator State",
                [context, path, stateName, after]() {
                    context->graphLayouts[path].nodePositions[stateName] = after;
                },
                [context, path, stateName, before, hadPosition]() {
                    auto& positions = context->graphLayouts[path].nodePositions;
                    // 元々座標を持っていなかったノードは「未配置」へ戻す。
                    // 0,0 を書き戻すと、Undo するたび左上へ寄る挙動になる。
                    if (hadPosition) {
                        positions[stateName] = before;
                    } else {
                        positions.erase(stateName);
                    }
                });
            return result;
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "animator.controller.create";
        op.label    = "Create Animator Controller From Current";
        op.category = "Animation";
        op.desc     = "Creates a .animcontroller in Assets/Animation from the current settings of an Animator that has no Controller, and assigns it to that Animator.";
        op.caution  = "Creates a file. Undo does not delete the file.";
        op.kind     = OpKind::Action;
        OpParam nodeParam;
        nodeParam.name     = "node";
        nodeParam.type     = OpParamType::NodeId;
        nodeParam.desc     = "GameObject that has the target Animator. Defaults to the selection";
        nodeParam.required = false;
        nodeParam.defaultValue = std::string{};
        op.params = { nodeParam };
        op.poll = [](const OpContext& c, const OpArgs& args) {
            scene::GameObject* owner = ResolveAnimatorOwner(c, args);
            const auto* animator = owner ? owner->GetComponent<scene::AnimatorComponent>() : nullptr;
            return animator != nullptr && animator->controllerPath.empty();
        };
        op.exec = CreateControllerFromCurrent;
        registry.Register(std::move(op));
    }

    // AI バスの animation.* / avatarMask.write が呼ぶ、Animator 編集の Operator 群。
    RegisterAnimatorGraphOperators(registry);
    RegisterAnimatorLayerOperators(registry);
    RegisterAnimatorDriveOperators(registry);
    RegisterAvatarMaskWriteOperator(registry);
}

void RegisterAssetOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id       = "asset.save";
    op.label    = "Save Asset";
    op.category = "File";
    op.desc     = "Saves one unsaved asset. If path is omitted,"
                  "saves the Controller open in the Animation Graph."
                  "It goes through the same save function as the Editor's Save button,"
                  "so information written only at save time, such as the Animator canvas layout, is not lost.";
    // ファイル I/O は Undo に載せない (Undo で保存が巻き戻る事故になる)
    op.kind     = OpKind::Action;

    OpParam pathParam;
    pathParam.name     = "path";
    pathParam.type     = OpParamType::String;
    pathParam.desc     = "Path of the asset to save. Defaults to the open Animator Controller";
    pathParam.required = false;
    op.params = { pathParam };

    // 保存対象が 1 つも無いときに「押せるのに何も起きない」を作らない。
    op.poll = [](const OpContext& context, const OpArgs& args) {
        const std::string path = args.GetString("path");
        // path を指定した AI 呼び出しは、そのアセットだけを可否判定する。別アセットが dirty
        // なら対象外の path も available になると、dry-run と実行結果の意味がずれる。
        return path.empty() ? AssetDirtyRegistry::HasAny()
                            : AssetDirtyRegistry::IsDirty(path);
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        std::string path = args.GetString("path");
        if (path.empty()) {
            path = c.ctx.animationControllerEditorPath;
        }
        if (path.empty())
            return OpResult::Err("BAD_ARG",
                                 "Specify path, or open an asset in the Animation Graph.");

        if (!AssetDirtyRegistry::IsDirty(path)) {
            // 「保存できない」と「保存するものが無い」は別。後者はエラーにしない。
            OpResult result;
            result.message = "No unsaved changes: " + path;
            return result;
        }
        if (!AssetDirtyRegistry::Save(path)) {
            return OpResult::Err("SAVE_FAILED", "Save failed: " + path);
        }

        if (path == c.ctx.animationControllerEditorPath) {
            c.ctx.animationControllerDirty = false;
        }
        c.ctx.requests.Post(request::RefreshAssetBrowser{});

        OpResult result;
        result.message = "Saved: " + path;
        return result;
    };
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
