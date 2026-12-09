/// @file    DocumentOperators.cpp
/// @brief   アセットを「開く」操作 (エディター面の切り替え) と Prefab 編集モードの出入り。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// AI は .animcontroller / .prefab / .behaviortree の中身を編集できても、開く手段が
/// AssetBrowser のダブルクリックだけだと、パネルが開いている前提の操作 (bt.auto_layout 等) が
/// 無反応になる。「開く = 編集面を出す」「置く = prefab_instantiate」で全拡張子を通す。
/// @see Docs/design/editor-operator-model.md §7
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/StringUtils.hpp>

#include <string>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

namespace {

OpParam PathParam(const char* description)
{
    OpParam param;
    param.name     = "path";
    param.type     = OpParamType::String;
    param.desc     = description;
    param.required = true;
    return param;
}

/// @brief 絶対パス / Assets 起点パスのどちらで来ても実ファイルを指すように解決する。
/// @note AssetBrowser とコマンドパレットは絶対パスを、AI と保存済みアセット参照は Assets 起点パスを
///       持つ。片方しか受けないと、呼び出し元によって「ファイルが無い」と言われてしまう。
std::string ResolveExistingPath(const EditorContext& context, const std::string& path)
{
    if (util::file_io::Exists(path)) {
        return path;
    }

    const std::string assetPath = NormalizeAssetPath(path);
    const std::string diskPath  = ToProjectAssetDiskPath(context.projectRoot, assetPath);
    if (util::file_io::Exists(diskPath)) {
        return diskPath;
    }

    return {};
}

} // namespace

void RegisterDocumentOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op;
        op.id = "fluid.effect_template.create";
        op.label = "Create Fluid Effect Template";
        op.category = "VFX";
        op.desc = "Creates material recipes in a new folder and bakes them in order to build a multi-layer VFX with staggered timing.";
        op.kind = OpKind::Action;
        OpParam preset;
        preset.name = "preset";
        preset.desc = "Effect template";
        preset.enumValues = { "landing", "charge_release", "magic_eruption" };
        op.params = { preset, PathParam("Not-yet-created folder under Assets. Example: Assets/VFX/MyLanding") };
        op.poll = [](const OpContext& context, const OpArgs&) { return context.ctx.fluidBake != nullptr; };
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            if (context.ctx.fluidBake == nullptr) {
                return OpResult::Err("NO_SERVICE", "FluidBakeService is not available");
            }
            const std::string name = args.GetString("preset");
            const auto preset = name == "landing" ? FluidEffectTemplate::LANDING
                : name == "charge_release" ? FluidEffectTemplate::CHARGE_RELEASE
                : name == "magic_eruption" ? FluidEffectTemplate::MAGIC_ERUPTION : FluidEffectTemplate::COUNT;
            FluidJobError error;
            const auto id = context.ctx.fluidBake->EnqueueEffectTemplate(context.ctx, preset, args.GetString("path"), error);
            if (id == 0) {
                return OpResult::Err(error.code, error.message);
            }
            context.ctx.requests.Post(request::RefreshAssetBrowser{});
            OpResult result;
            result.message = "Creating the materials and the effect template";
            result.data.Set("jobId", static_cast<int>(id));
            return result;
        };
        registry.Register(std::move(op));
    }

    // アセットを開く
    {
        EditorOperator op;
        op.id       = "asset.open";
        op.label    = "Open Asset";
        op.category = "File";
        op.desc     = "Opens the asset in the matching editor surface. "
                      ".scene switches the scene, .animcontroller opens the Animation Graph, "
                      ".behaviortree opens the Behavior Tree, .synth opens the SFX Editor, "
                      ".sequence opens Sequence, .fluid opens the Fluid Editor, "
                      "and .prefab / .vfx are passed to Prefab edit mode. "
                      "Anything else becomes the Inspector target. "
                      "Placing an asset into a scene is not done by this operation (use prefab_instantiate).";
        op.caution  = "Opening a .scene closes the current scene (unsaved changes show a confirmation modal). "
                      "To switch without a modal from the AI, use scene_open. "
                      "Opening a .prefab / .vfx stashes the current scene (use prefab.close to leave).";
        op.kind     = OpKind::Action;
        op.params   = { PathParam("Absolute path, or asset path relative to Assets") };

        op.poll = [](const OpContext& context, const OpArgs& args) {
            // 引数なしの評価 (パレット) では可否を伏せない
            if (!args.Has("path")) {
                return true;
            }
            return !ResolveExistingPath(context.ctx, args.GetString("path")).empty();
        };

        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            EditorContext&    ctx  = context.ctx;
            const std::string path = ResolveExistingPath(ctx, args.GetString("path"));
            if (path.empty()) {
                return OpResult::Err("ASSET_NOT_FOUND",
                                     "Asset not found: " + args.GetString("path"));
            }

            const asset::AssetKind kind = asset::ClassifyAssetPath(path);

            OpResult result;
            if (kind == asset::AssetKind::Scene) {
                // 未保存確認は requestOpenScene (人の導線) が持つ。
                if (!ctx.requestOpenScene) {
                    return OpResult::Err("NO_HANDLER", "The route for opening a scene is not connected");
                }
                ctx.requestOpenScene(path);
                result.message = "Opening the scene";
            } else if (kind == asset::AssetKind::AnimatorController) {
                // 開くドキュメントを先に渡してから窓を出す (AssetBrowser と同じ順)。
                // 逆にすると、パネルは前回のドキュメントを 1 フレーム描いてしまう。
                if (ctx.openAnimationGraph) {
                    ctx.openAnimationGraph(path);
                }
                ctx.requests.Post(request::OpenAnimationGraph{});
                result.message = "Opening in Animation Graph";
            } else if (kind == asset::AssetKind::BehaviorTree) {
                if (ctx.openBehaviorTree) {
                    ctx.openBehaviorTree(path);
                }
                ctx.requests.Post(request::OpenBehaviorTree{});
                result.message = "Opening in Behavior Tree";
            } else if (kind == asset::AssetKind::Synth) {
                if (ctx.openSfxEditor) {
                    ctx.openSfxEditor(path);
                }
                ctx.requests.Post(request::OpenSfxEditor{});
                result.message = "Opening in SFX Editor";
            } else if (kind == asset::AssetKind::Sequence) {
                if (ctx.openSequence) {
                    ctx.openSequence(path);
                }
                ctx.requests.Post(request::OpenSequence{});
                result.message = "Opening in Sequence";
            } else if (kind == asset::AssetKind::Fluid) {
                // 読んで消すのは Fluid Editor パネル (未保存の確認もパネルが持つ)。閉じていれば EditorApp が開く。
                ctx.requests.Post(request::OpenFluidEditor{ path });
                result.message = "Opening in Fluid Editor";
            } else if (kind == asset::AssetKind::Vfx || kind == asset::AssetKind::Prefab) {
                // どちらも同じプレハブ形式。中身は Prefab 編集モードで開く (Hierarchy / Inspector /
                // ギズモがそのまま使える)。
                // .prefab だけ «シーンへ置く» にすると拡張子ごとに操作の意味が変わるため «配置»
                // にはしない。全拡張子を通して «編集面で開く» に統一し、配置は prefab_instantiate が持つ。
                // AssetBrowser のダブルクリックは別既定 (シーン編集中の .prefab = 配置 /
                // Alt+ダブルクリック = 編集) を持つ。使われ方の違いによる意図した非対称。
                // 編集中でも受け付ける。EnterPrefabEditMode は編集中なら保存して閉じてから開き
                // 直すため (EditorApp_Prefab.cpp:64)、弾くと «プレハブ間を移る» 手段が無くなる。
                ctx.requests.Post(request::OpenPrefabEdit{ NormalizeAssetPath(path) });
                result.message = ctx.InPrefabEditMode()
                    ? "Saving the current prefab and switching"
                    : "Opening in Prefab edit mode";
            } else {
                // 既定は Inspector の表示対象にする (.mat / .physmat / テクスチャなど)。
                SelectAsset(ctx, path);
                result.message = "Showing in the Inspector";
            }
            return result;
        };
        registry.Register(std::move(op));
    }

    // Prefab 編集モードへ入る
    // asset.open は「拡張子から開き方を決める」汎用入口で、.scene かもしれないパスをそのまま渡す。
    // こちらは «プレハブを編集する» という意図そのもので、他拡張子は弾く。asset.open は
    // .prefab / .vfx をここへ委譲する。
    {
        EditorOperator op;
        op.id       = "prefab.edit";
        op.label    = "Edit Prefab";
        op.category = "File";
        op.desc     = "Stashes the scene being edited and opens only the contents of the .prefab. "
                      "This can also fix a Prefab that is not placed in any scene.";
        op.caution  = "The current scene is stashed. Use prefab.close to leave (use scene.save to save). "
                      "If a prefab is already being edited, it is saved and closed before switching.";
        op.kind     = OpKind::Action;
        op.params   = { PathParam("Absolute path of the .prefab, or path relative to Assets") };

        op.poll = [](const OpContext& context, const OpArgs& args) {
            // 編集中でも呼べる。EnterPrefabEditMode が保存して閉じてから開き直す。
            if (context.ctx.activeScene == nullptr) {
                return false;
            }
            if (!args.Has("path")) {
                return true;
            }
            return !ResolveExistingPath(context.ctx, args.GetString("path")).empty();
        };

        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            const std::string path = ResolveExistingPath(context.ctx, args.GetString("path"));
            if (path.empty()) {
                return OpResult::Err("ASSET_NOT_FOUND",
                                     "Asset not found: " + args.GetString("path"));
            }
            // .vfx もプレハブ形式なので同じ経路で開ける (旧 DAG 形式は除く)。
            const asset::AssetKind kind = asset::ClassifyAssetPath(path);
            if (kind != asset::AssetKind::Prefab && kind != asset::AssetKind::Vfx)
                return OpResult::Err("BAD_ARG",
                                     "prefab.edit can only open .prefab / .vfx: " + path);

            // 要求だけを立てる。実際の差し替えは ProcessPrefabEditRequests が
            // フレーム先頭で行う (パネル描画の途中でシーンを入れ替えると、
            // 以降のパネルが破棄済みの GameObject を掴む)。
            context.ctx.requests.Post(request::OpenPrefabEdit{ NormalizeAssetPath(path) });
            return OpResult::Ok();
        };
        registry.Register(std::move(op));
    }

    // AI Command Bus
    // AI 設定、メニュー、パレットから同じ待受状態と次回起動時の設定を変更する。
    {
        EditorOperator op;
        op.id       = "ai.command_bus";
        op.label    = "AI Command Bus";
        op.category = "Tools";
        op.desc     = "Starts or stops listening for connections from the AI (MCP). Omitting enabled toggles the state.";
        op.caution  = "Stopping disconnects the AI (if this operation itself is called from the AI, "
                      "later requests will not arrive).";
        op.kind     = OpKind::Action;

        OpParam enabledParam;
        enabledParam.name     = "enabled";
        enabledParam.type     = OpParamType::Bool;
        enabledParam.desc     = "If omitted, toggles the current listening state";
        enabledParam.required = false;
        op.params = { enabledParam };

        op.poll = [](const OpContext& context, const OpArgs&) {
            return context.ctx.startAiCommandBus && context.ctx.stopAiCommandBus;
        };
        op.checked = [](const OpContext& context, const OpArgs&) {
            return context.ctx.aiCommandBusRunning;
        };
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            EditorContext& ctx  = context.ctx;
            const bool     next = args.Has("enabled") ? args.GetBool("enabled")
                                                      : !ctx.aiCommandBusRunning;
            if (next == ctx.aiCommandBusRunning && next == ctx.aiCommandBusEnabled) {
                OpResult result;
                result.noChange = true;
                return result;
            }

            OpResult result;
            if (next != ctx.aiCommandBusRunning) {
                if (next) {
                    if (!ctx.startAiCommandBus()) {
                        return OpResult::Err("BUS_START_FAILED",
                                             "Could not start listening (check the log)");
                    }
                    result.message = "Started listening";
                } else {
                    ctx.stopAiCommandBus();
                    result.message = "Stopped listening";
                }
            }
            ctx.aiCommandBusEnabled = next;
            ctx.requests.Post(request::SaveEditorSettings{});
            return result;
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
