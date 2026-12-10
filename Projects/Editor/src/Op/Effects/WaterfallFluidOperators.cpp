/// @file    WaterfallFluidOperators.cpp
/// @brief   選んだ滝をワーカーで焼き、検証済みの結果を Undo つきで公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#include "FluidAssetSupport.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Water/WaterfallFluidClip.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Water/Waterfall/WaterfallFluid.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <chrono>
#include <filesystem>
#include <memory>

namespace fbzz::editor {
namespace {
/// @brief ワーカー (焼き) とメインスレッド (UI・Operator) が共有する、進捗と中止の状態。
/// @note shared_ptr で持つのは、BakeJob が置き換わっても、走っているワーカーが最後まで安全に書けるようにするため。
struct Progress {
    /// @note メインが true にし、ワーカーが焼きの途中で定期的に読む。どちらも同じ変数を同時に触る (データ競合になりうる: 2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込み) ので atomic にする。
    /// @note メモリオーダー (ある書き込みが他スレッドからいつ見えるかの約束) は既定の seq_cst。合図 1 つだけなので性能の差は無く、検討を省ける最も安全な選択にしている。
    std::atomic<bool> cancel = false; ///< 中止の要求。
    /// @note ワーカーが書き、メインの status 表示が読む。表示専用で、ずれても次のフレームで追いつく。
    std::atomic<int> percent = 0; ///< 進捗率 [%]。
};
/// @brief 実行中 (または直近) の焼き 1 件。
/// @note スレッド: result (future) と progress だけがワーカーと共有される。残りのメンバーはメインスレッドだけが読み書きする (Operator と Poll は同じメインスレッドで動く)。
/// @note ワーカーへは input と出力パスを値で渡し、BakeJob 自体は渡さない。
struct BakeJob {
    std::shared_ptr<Progress> progress; ///< 進捗と中止の共有状態。
    /// @note valid() は「ワーカーが起動済みで、まだ結果を受け取っていない」を表し、実行中かどうかの判定に使う。wait_for(0) で待たずに完了を調べ、完了したら 1 回だけ get() する。
    std::future<std::string> result; ///< 焼きの結果。成功ならアセットのパス、失敗ならエラーメッセージ。
    std::filesystem::path staged; ///< 仮出力のパス。
    std::string project; ///< プロジェクトルート。
    std::string node; ///< 対象ノードの GUID。
    std::string originalClip; ///< 元のクリップ名。
    std::string assetName; ///< 出力するアセット名。
    const scene::Scene* scene = nullptr; ///< 対象のシーン。所有しない。
    std::uint64_t generation = 0; ///< 計画時のシーン世代。
    std::uint64_t lifetime = 0; ///< 対象コンポーネントの寿命。
    std::uint64_t stamp = 0; ///< ジョブの識別用の連番。
    std::string status; ///< 状態メッセージ。
};
/// @note 焼きは同時に 1 件だけなので、単一のグローバルにしている。メインスレッド専用で、ロックは無い。
BakeJob g_bake;

/// @brief プロセス終了時 (静的変数の破棄) に、走っている焼きのワーカーを止めて終わるまで待つ番人。
/// @note g_bake の直後に定義する。静的変数は定義と逆の順に破棄されるので、この番人のデストラクターは g_bake より先に走り、g_bake の中身 (progress・result) がまだ生きている間に待てる。
/// @note BakeJob 自身のデストラクターにしないのは、BakeJob は g_bake = std::move(job) で移動されるため。デストラクターを足すと暗黙の move が消えてコンパイルできなくなる。
struct BakeJobShutdownGuard {
    ~BakeJobShutdownGuard()
    {
        // 呼ばれるスレッド: プロセス終了処理を行うスレッド (通常はメイン)。この時点でメインの UI・Operator はもう動かないので、g_bake を触るスレッドは他に無い。
        // TaskSystem::Submit が返す future は、破棄しても std::async と違ってワーカーの終了を待たない。何もしないと、ワーカーが BakeWaterfallFluidClip の途中で、終了処理に壊されていくグローバル (ログ・アロケーターなど) を触りうる。
        // そこで、先に cancel を立てて (ワーカーは定期的に読んで途中で抜ける)、結果が出るまで wait する。cancel は atomic なので、ワーカーが同時に読んでもデータ競合にならない。
        if (g_bake.progress != nullptr) {
            g_bake.progress->cancel.store(true);
        }
        if (g_bake.result.valid()) {
            g_bake.result.wait();
        }
    }
};
BakeJobShutdownGuard g_bakeShutdownGuard;

bool CanAuthor(const EditorContext& ctx)
{
    return ctx.activeScene && !ctx.projectRoot.empty() && (!ctx.playMode || ctx.playMode->IsInEditor());
}

scene::GameObject* ResolveNode(const EditorContext& ctx, const OpArgs& args)
{
    const auto node = args.GetString("node");
    return node.empty() ? ctx.GetSelectedGO() : ctx.activeScene->FindByGuid(node);
}

void RemoveStaged()
{
    std::error_code ignored;
    std::filesystem::remove(g_bake.staged, ignored);
}
} // namespace

std::string WaterfallFluidBakeStatus(std::string_view node)
{
    // WaterfallFluidBakeStatus: メインスレッド (Inspector の描画や status Operator) から呼ばれ、表示用の文言を返す。
    // ワーカーが書く percent を atomic で読むだけで、待たない。
    if (g_bake.node != node) {
        return {};
    }
    if (g_bake.result.valid())
        return g_bake.progress->cancel.load() ? "Canceling 3D fluid bake..."
            : "Baking 3D fluid: " + std::to_string(g_bake.progress->percent.load()) + "%";
    return g_bake.status;
}

void PollWaterfallFluidBake(EditorContext& ctx)
{
    // PollWaterfallFluidBake: メインスレッドで毎フレーム呼ばれ、ワーカーの完了を確かめて、完了していれば結果をシーンへ公開する。
    // ワーカーは仮出力 (Library/WaterfallBake) にだけ書く。最終出力・シーン・Undo に触るのは、完了を確かめた後のこの関数 (メイン) だけ。
    if (!g_bake.result.valid()) {
        return;
    }
    const bool sameScene = CanAuthor(ctx) && ctx.activeScene == g_bake.scene && ctx.projectRoot == g_bake.project
        && ctx.activeScene->GetRenderSceneGeneration() == g_bake.generation;
    if (!sameScene) {
        // 焼いている間にシーンやプロジェクトが切り替わったら、結果が使えないので、ワーカーへ中止を依頼する。依頼するだけで待たない (ワーカーが次に cancel を読んだときに止まる)。
        g_bake.progress->cancel.store(true);
    }
    // wait_for(0 秒) は待たずに状態だけを返す。まだ走っていれば次のフレームへ持ち越す (メインスレッドを止めない)。
    if (g_bake.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    // 完了済みなので get() はすぐ戻る。get() 以降、ワーカーの書き込み (仮出力ファイルを含む) はメインから見える。
    // ここでワーカーは終了しており、以降仮出力を触るスレッドはメインだけになる (rename・削除を安全にできる)。
    g_bake.status = g_bake.result.get();
    if (g_bake.progress->cancel.load() || !g_bake.status.empty()) {
        if (g_bake.status.empty()) {
            g_bake.status = "Bake canceled.";
        }
        RemoveStaged();
        return;
    }
    // 焼いている間にユーザーがウォーターフォールを編集していないかを確かめる。ワーカーは起動時のコピー (input) で焼いているので、シーンが変わっていると結果が合わない。
    auto* owner = ctx.activeScene->FindByGuid(g_bake.node);
    auto* waterfall = owner ? owner->GetComponent<scene::WaterfallComponent>() : nullptr;
    asset::WaterfallFluidBakeInput current;
    std::string error;
    scene::FlushWorldTransforms(*ctx.activeScene);
    if (!waterfall || ctx.activeScene->GetComponentLifetime<scene::WaterfallComponent>(owner->GetID()) != g_bake.lifetime
        || waterfall->fluidClip != g_bake.originalClip
        || !scene::CaptureWaterfallFluidBake(*ctx.activeScene, *owner, current, error) || current.stamp != g_bake.stamp) {
        g_bake.status = "Waterfall inputs changed during the bake. Bake again to use the new settings.";
        RemoveStaged();
        return;
    }
    const std::string relative = "Assets/Generated/Waterfalls/" + g_bake.assetName;
    const auto output = util::path_util::FromUtf8(ctx.projectRoot) / relative;
    if (!util::dir_util::EnsureDirectory(output.parent_path())) {
        g_bake.status = "Could not create Assets/Generated/Waterfalls.";
        RemoveStaged();
        return;
    }
    std::error_code moveError;
    // 仮出力を最終の場所へ移す。同じボリューム内の rename なので、読む側から見て「全部ある」か「無い」かのどちらかになる (書きかけは見えない)。
    std::filesystem::rename(g_bake.staged, output, moveError);
    if (moveError) {
        g_bake.status = "Could not publish the baked 3D fluid asset.";
        RemoveStaged();
        return;
    }
    const auto guid = asset::AssetDatabase::GuidFromPath(util::path_util::ToUtf8(output));
    if (guid.empty()) {
        g_bake.status = "Could not register the baked 3D fluid asset.";
        return;
    }
    const std::string next = "guid:" + guid + "|" + relative;
    const auto assign = [context = &ctx, generation = g_bake.generation, node = g_bake.node,
        lifetime = g_bake.lifetime](const std::string& value, std::string& reason) {
        auto* world = context->activeScene;
        auto* object = world && world->GetRenderSceneGeneration() == generation ? world->FindByGuid(node) : nullptr;
        auto* component = object ? object->GetComponent<scene::WaterfallComponent>() : nullptr;
        if (!component || world->GetComponentLifetime<scene::WaterfallComponent>(object->GetID()) != lifetime) {
            reason = "The waterfall is no longer available.";
            return false;
        }
        component->fluidClip = value;
        if (context->markSceneDirty) {
            context->markSceneDirty();
        }
        return true;
    };
    const auto previous = waterfall->fluidClip;
    if (ctx.undoStack) {
        auto command = std::make_unique<CheckedLambdaCommand>("Assign 3D Waterfall Fluid", [assign, next](std::string& reason) { return assign(next, reason); }, [assign, previous](std::string& reason) { return assign(previous, reason); });
        if (!ctx.undoStack->Execute(std::move(command))) {
            g_bake.status = "The asset was saved. Assign it in Fluid Clip.";
            return;
        }
    } else {
        static_cast<void>(assign(next, error));
    }
    g_bake.status = "3D fluid baked and assigned.";
}

void RegisterWaterfallFluidOperators(OperatorRegistry& registry)
{
    // .fluid アセットの編集・焼きの Operator。AI バスの fluid.* はこの登録関数を standalone の登録元にする。
    RegisterFluidAssetOperators(registry);
    RegisterFluidBakeOperators(registry);
    for (const std::string action : {"bake", "cancel", "status"}) {
        EditorOperator op;
        op.id = "waterfall.fluid." + action;
        op.label = action == "bake" ? "Bake Waterfall 3D Fluid" : "Waterfall Fluid " + action;
        op.category = "Terrain & Water";
        op.desc = "Bake, cancel or inspect the selected waterfall's local liquid surface.";
        op.kind = action == "status" ? OpKind::Query : OpKind::Action;
        OpParam node;
        node.name = "node";
        node.required = false;
        op.params.push_back(std::move(node));
        op.poll = [action](const OpContext& context, const OpArgs& args) {
            if (!context.ctx.activeScene || (action != "status" && !CanAuthor(context.ctx))) {
                return false;
            }
            auto* owner = ResolveNode(context.ctx, args);
            if (!owner || !owner->GetComponent<scene::WaterfallComponent>()) {
                return false;
            }
            if (action == "status") {
                return true;
            }
            if (action == "cancel") {
                return g_bake.result.valid() && g_bake.node == owner->instanceId;
            }
            return !g_bake.result.valid();
        };
        op.exec = [action](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            if (!ctx.activeScene || (action != "status" && !CanAuthor(ctx))) {
                return OpResult::Err("NO_EDIT_SCENE", "Open the edit scene before baking.");
            }
            auto* owner = ResolveNode(ctx, args);
            auto* waterfall = owner ? owner->GetComponent<scene::WaterfallComponent>() : nullptr;
            if (!waterfall) {
                return OpResult::Err("NO_WATERFALL", "Select a Waterfall component.");
            }
            if (action == "status") {
                OpData data = OpData::MakeObject();
                data.Set("bake", OpData(WaterfallFluidBakeStatus(owner->instanceId)));
                data.Set("playback", OpData(waterfall->fluidStatus));
                data.Set("clip", OpData(waterfall->fluidClip));
                return OpResult::Data(std::move(data));
            }
            if (action == "cancel") {
                if (g_bake.result.valid() && g_bake.node == owner->instanceId) {
                    g_bake.progress->cancel.store(true);
                }
                return OpResult{};
            }
            if (g_bake.result.valid()) {
                return OpResult::Err("WATERFALL_BUSY", "A waterfall bake is running.");
            }

            asset::WaterfallFluidBakeInput input;
            std::string error;
            scene::FlushWorldTransforms(*ctx.activeScene);
            if (!scene::CaptureWaterfallFluidBake(*ctx.activeScene, *owner, input, error)) {
                g_bake.node = owner->instanceId;
                g_bake.status = error;
                return OpResult::Err("WATERFALL_INPUT", error);
            }
            BakeJob job;
            job.progress = std::make_shared<Progress>();
            job.assetName = "Waterfall-" + asset::AssetDatabase::GenerateGuid() + ".wfall";
            const auto stage = util::path_util::FromUtf8(ctx.projectRoot) / "Library" / "WaterfallBake";
            if (!util::dir_util::EnsureDirectory(stage)) {
                return OpResult::Err("WATERFALL_STAGE", "Could not create the waterfall bake staging directory.");
            }
            job.staged = stage / job.assetName;
            job.project = ctx.projectRoot;
            job.node = owner->instanceId;
            job.scene = ctx.activeScene;
            job.generation = ctx.activeScene->GetRenderSceneGeneration();
            job.lifetime = ctx.activeScene->GetComponentLifetime<scene::WaterfallComponent>(owner->GetID());
            job.originalClip = waterfall->fluidClip;
            job.stamp = input.stamp;
            // ワーカーを起動する。渡すのは input (move)・出力パス・progress (shared_ptr) の値だけで、g_bake やシーンは渡さない。
            // ワーカーが progress->cancel を定期的に確認し、percent を更新する。結果 (空文字列なら成功、そうでなければエラー文) は future で返る。
            job.result = TaskSystem::Submit([input = std::move(input), path = util::path_util::ToUtf8(job.staged),
                progress = job.progress] {
                return asset::BakeWaterfallFluidClip(input, path, progress->cancel, progress->percent);
            });
            // 起動済みの job を g_bake に移す。先に g_bake.result.valid() が false であることを確かめているので、走っているワーカーの future を上書きして取りこぼすことはない。
            g_bake = std::move(job);
            return OpResult{};
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
