/// @file    BehaviorTreeDocument.cpp
/// @brief   .behaviortree の読み込み・フィールド目録・修復ヒント・テンプレート探索と、Undo 付きの保存 command の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 目録と探索は旧 AI バスのハンドラー (BehaviorTreeHandlers.cpp) の中にあった。Operator と照会が同じ表を読むようここへ移した。
#include <Editor/Op/Graph/BehaviorTreeDocument.hpp>

#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>

#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>

namespace fbzz::editor::btdoc {

namespace {

const FieldSpec kFieldSpecs[] = {
    { "name", "string", "表示名。空ならノード種別名が使われる", "", 0.0f, 0.0f },
    { "editorX", "float", "エディタ Canvas 上の X 座標 (実行には影響しない)", "", 0.0f, 0.0f },
    { "editorY", "float", "エディタ Canvas 上の Y 座標 (実行には影響しない)", "", 0.0f, 0.0f },
    { "abortMode", "enum",
      "Running 中の枝を中断する条件。lowerPriority が BT の中断機構の本体",
      "none|self|lowerPriority|both", 0.0f, 0.0f },
    { "duration", "float", "待機 / クールダウン / 制限時間 [s]", "", 0.0f, 600.0f },
    { "durationRandom", "float",
      "duration へ加える ±ランダム幅 [s]。0 だと同時スポーンした個体の待機が完全に同期する",
      "", 0.0f, 60.0f },
    { "repeatCount", "int", "繰り返し回数。0 = 無限", "", 0.0f, 0.0f },
    { "repeatUntilFailure", "bool", "Failure が返るまで繰り返す", "", 0.0f, 0.0f },
    { "successPolicy", "enum", "Parallel の成功条件", "requireOne|requireAll", 0.0f, 0.0f },
    { "keyName", "string", "参照する Blackboard キー名 (bt.tree の blackboard に実在するもの)",
      "", 0.0f, 0.0f },
    { "compareOp", "enum", "比較演算子", "==|!=|<|<=|>|>=", 0.0f, 0.0f },
    { "withinSeconds", "float", "「N 秒以内に書かれた値か」も条件に加える。0 = 時間条件なし",
      "", 0.0f, 60.0f },
    { "valueBool", "bool", "比較 / 代入する値 (Bool キー)", "", 0.0f, 0.0f },
    { "valueInt", "int", "比較 / 代入する値 (Int キー)", "", 0.0f, 0.0f },
    { "valueFloat", "float", "比較 / 代入する値 (Float キー)", "", 0.0f, 0.0f },
    { "valueString", "string", "比較 / 代入する値 (String キー)", "", 0.0f, 0.0f },
    { "moveTargetKey", "string", "移動目標を持つ Blackboard キー (Vector3 か Entity)",
      "", 0.0f, 0.0f },
    { "acceptanceRadius", "float", "到達とみなす距離 [m]", "", 0.0f, 20.0f },
    { "chaseEntity", "bool",
      "true なら Entity を追跡し続ける。false なら一度だけ目的地へ向かう", "", 0.0f, 0.0f },
    { "repathInterval", "float", "経路再計算の間隔 [s]", "", 0.0f, 5.0f },
    { "range", "float", "範囲内とみなす距離 [m]", "", 0.0f, 200.0f },
    { "turnSpeedDeg", "float", "旋回速度 [deg/s]", "", 0.0f, 3600.0f },
    { "animatorTrigger", "string", "Animator へ送るトリガー名", "", 0.0f, 0.0f },
    { "waitForAnimation", "bool", "再生完了まで Running を維持する (段階 3 では未対応)",
      "", 0.0f, 0.0f },
    { "soundPath", "string", "再生する音声アセットのパス", "", 0.0f, 0.0f },
    { "volume", "float", "音量", "", 0.0f, 2.0f },
    { "scriptMethod", "string", "呼び出すスクリプトのメソッド名", "", 0.0f, 0.0f },
    { "threshold01", "float", "HP 閾値 [0,1]", "", 0.0f, 1.0f },
};

/// @brief 保存と取り消しの command。履歴へ載せたときに初めて書く。
std::unique_ptr<ICommand> MakeSaveCommand(EditorContext& ctx, std::string label, std::string target,
                                          fbzz::ai::BehaviorTreeAsset before, fbzz::ai::BehaviorTreeAsset after)
{
    EditorContext* context = &ctx;
    return std::make_unique<LambdaCommand>(std::move(label),
        [context, target, after]() {
            if (fbzz::ai::SaveBehaviorTreeAsset(target, after)) {
                context->requests.Post(request::RefreshAssetBrowser{});
            }
        },
        [context, target, before]() {
            if (fbzz::ai::SaveBehaviorTreeAsset(target, before)) {
                context->requests.Post(request::RefreshAssetBrowser{});
            }
        });
}

} // namespace

std::span<const FieldSpec> FieldSpecs()
{
    return kFieldSpecs;
}

const FieldSpec* FindFieldSpec(std::string_view field)
{
    for (const FieldSpec& spec : kFieldSpecs)
        if (field == spec.name) {
            return &spec;
        }
    return nullptr;
}

bool FieldAppliesTo(std::string_view field, fbzz::ai::BTNodeType type)
{
    using T = fbzz::ai::BTNodeType;
    if (field == "name" || field == "editorX" || field == "editorY") {
        return true;
    }
    if (field == "abortMode") {
        return fbzz::ai::BTNodeIsPureCondition(type) || type == T::BlackboardCondition;
    }
    if (field == "duration" || field == "durationRandom") {
        return type == T::Wait || type == T::Cooldown || type == T::TimeLimit;
    }
    if (field == "repeatCount" || field == "repeatUntilFailure") {
        return type == T::Repeat;
    }
    if (field == "successPolicy") {
        return type == T::Parallel;
    }
    if (field == "keyName" || field == "compareOp" || field == "withinSeconds"
        || field == "valueBool" || field == "valueInt" || field == "valueFloat"
        || field == "valueString")
        return type == T::BlackboardCondition || type == T::BlackboardCompare
            || type == T::SetBlackboard;
    if (field == "moveTargetKey" || field == "acceptanceRadius" || field == "chaseEntity"
        || field == "repathInterval") {
        return type == T::MoveTo;
    }
    if (field == "range") {
        return type == T::IsTargetInRange;
    }
    if (field == "turnSpeedDeg") {
        return type == T::LookAt;
    }
    if (field == "animatorTrigger" || field == "waitForAnimation") {
        return type == T::PlayAnimation;
    }
    if (field == "soundPath" || field == "volume") {
        return type == T::PlayAudio;
    }
    if (field == "scriptMethod") {
        return type == T::RunScript;
    }
    if (field == "threshold01") {
        return type == T::IsHealthBelow;
    }
    return false;
}

const FixHint* FindFixHint(std::string_view code)
{
    static constexpr FixHint kHints[] = {
        { "no-lower-priority-abort", "error", true,
          "bt_repair(fixAborts=true) で、その条件の abortMode を lowerPriority にする。"
          "意図的に割り込ませたくない枝なら、その枝を Selector の最後へ回す (bt_node_set_order)。",
          "lowerPriority を付けると、下位の枝が Running 中でも条件が真に立った瞬間に中断される。"
          "中断されたくない不可分な行動 (再生中の攻撃モーション等) を含む枝には付けない。" },
        { "unreachable-sibling", "error", false,
          "後続の枝を活かすなら、塞いでいる子を bt_node_set_order で最後へ回すか、"
          "無限 Repeat なら repeatCount を有限にする / repeatUntilFailure=true にする。"
          "塞ぐのが意図なら、後続の枝は bt_node_remove で消す。",
          "どちらが意図かは機械的に決められない。木に残っているだけで実行されない枝は、"
          "読んだ人に「動いているはず」と誤解させ続ける。" },
        { "empty-composite", "error", false,
          "bt_node_add(parentId=<この id>) で子を足すか、まだ作らないなら "
          "AlwaysSucceed / AlwaysFail で栓をする。", "" },
        { "empty-decorator", "error", false,
          "bt_node_add(parentId=<この id>) で子を 1 つ足す。Decorator は子が無いと何も修飾しない。", "" },
        { "unresolved-key", "error", true,
          "bt_repair(fixKeys=true) で、綴りの近い既存キーへ張り替える。"
          "新しいキーが要るなら bt_blackboard_add で先に作る。",
          "自動置換は名前の近さだけで選ぶため、置換後に bt_tree の該当ノードでキーを確認すること。" },
        { "missing-key", "error", false,
          "bt_node_set_field(field=\"keyName\") で参照先を設定する。"
          "候補は bt_tree の blackboard にあるものだけ。", "" },
        { "zero-cooldown", "warning", true,
          "bt_repair(fixDurations=true) で duration を 1.0 秒にする。", "" },
        { "zero-duration-wait", "warning", true,
          "bt_repair(fixDurations=true) で duration を 1.0 秒にする。"
          "「1 tick だけ譲る」意図なら Wait ではなく AlwaysSucceed を使う。", "" },
        { "zero-weights", "warning", true,
          "bt_repair(fixWeights=true) で全ての重みを 1 (等確率) へ戻す。",
          "偏らせたい意図があった場合、その意図は復元できない。" },
        { "empty-script-method", "warning", false,
          "bt_node_set_field(field=\"scriptMethod\") でスクリプトのメソッド名を設定する。", "" },
        { "empty-animator-trigger", "warning", false,
          "bt_node_set_field(field=\"animatorTrigger\") でトリガー名を設定する。"
          "実在するトリガー名は animation_get_graph の parameters で確認する。", "" },
        { "empty-sound-path", "warning", false,
          "bt_node_set_field(field=\"soundPath\") で音声アセットのパスを設定する。"
          "実在パスは asset_list で調べる。", "" },
    };
    for (const auto& hint : kHints)
        if (code == hint.code) {
            return &hint;
        }
    return nullptr;
}

std::vector<std::filesystem::path> TemplateRoots(const EditorContext& ctx)
{
    namespace fs = std::filesystem;
    constexpr const char* kRelative = "Assets/AI/Templates";
    std::vector<fs::path> roots;
    if (!ctx.projectRoot.empty()) {
        roots.push_back(fs::path(ctx.projectRoot) / kRelative);
    }
    if (!ctx.engineRoot.empty()) {
        roots.push_back(fs::path(ctx.engineRoot) / kRelative);
    }
    const fs::path executableDirectory = util::FileSystem::GetExecutableDirectory();
    roots.push_back(executableDirectory / "assets/AI/Templates");
    roots.push_back(executableDirectory / kRelative);
    return roots;
}

bool ResolveProjectFile(const EditorContext& ctx, const std::string& requested,
                        std::filesystem::path& outPath, std::string& outRelative)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty() || requested.empty()) {
        return false;
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    if (ec || root.empty()) {
        FBZZ_LOG_WARN("Project path resolution failed: root=%s error=%s", ctx.projectRoot.c_str(), ec.message().c_str());
        return false;
    }
    const fs::path candidate = fs::weakly_canonical(root / fs::path(requested), ec);
    if (ec || candidate.empty()) {
        FBZZ_LOG_WARN("Project path resolution failed: requested=%s error=%s", requested.c_str(), ec.message().c_str());
        return false;
    }
    // 既存リンクは解決済み。未作成の出力先を再び filesystem へ問い合わせない。
    const fs::path relative = candidate.lexically_relative(root);
    if (relative.empty() || relative.is_absolute() || relative.begin()->generic_string() == "..") {
        FBZZ_LOG_WARN("Project path is outside root: root=%s candidate=%s relative=%s", root.generic_string().c_str(), candidate.generic_string().c_str(), relative.generic_string().c_str());
        return false;
    }
    outPath = candidate;
    outRelative = relative.generic_string();
    return true;
}

bool ResolveTemplate(const EditorContext& ctx, const std::string& requested,
                                 std::filesystem::path& outPath)
{
    namespace fs = std::filesystem;
    if (requested.empty()) {
        return false;
    }
    std::error_code errorCode;
    // パス指定ならそのまま (projectRoot 配下に限る)。
    if (requested.find('/') != std::string::npos || requested.find('\\') != std::string::npos) {
        std::string relative;
        if (ResolveProjectFile(ctx, requested, outPath, relative)
            && fs::is_regular_file(outPath, errorCode)) {
            return true;
        }
    }
    for (const fs::path& root : TemplateRoots(ctx)) {
        if (!fs::is_directory(root, errorCode)) {
            errorCode.clear();
            continue;
        }
        for (fs::recursive_directory_iterator iterator(root, errorCode), end;
             iterator != end; iterator.increment(errorCode)) {
            if (errorCode) {
                errorCode.clear();
                break;
            }
            const fs::directory_entry& file = *iterator;
            if (!file.is_regular_file(errorCode)) {
                continue;
            }
            if (asset::ClassifyAssetExtension(util::FileSystem::PathToUtf8(file.path().extension())) != asset::AssetKind::BehaviorTree) {
                continue;
            }
            if (file.path().stem().generic_string() != requested) {
                continue;
            }
            outPath = file.path();
            return true;
        }
    }
    return false;
}

OpResult LoadTree(const EditorContext& ctx, const std::string& path, LoadedTree& out)
{
    std::string relative;
    if (!ResolveProjectFile(ctx, path, out.absolute, relative) || !std::filesystem::is_regular_file(out.absolute)) {
        return OpResult::Err("BT_NOT_FOUND", "projectRoot 配下の .behaviortree を指定してください");
    }
    std::string error;
    if (!fbzz::ai::ParseBehaviorTreeAsset(out.absolute.generic_string(), out.tree, &error)) {
        return OpResult::Err("BT_PARSE_FAILED", error);
    }
    fbzz::ai::EnsureReservedBlackboardKeys(out.tree);
    return OpResult::Ok();
}

std::string HistoryLabel(const OpContext& context, const char* label)
{
    if (context.source == OpInvocationSource::AUTOMATION) {
        return std::string("AI: ") + label;
    }
    return label;
}

OpResult BuildTreeEdit(OpContext& context, const std::string& path, const char* label, const TreeEdit& edit)
{
    LoadedTree loaded;
    if (OpResult loadError = LoadTree(context.ctx, path, loaded); !loadError.ok) {
        return loadError;
    }
    fbzz::ai::BehaviorTreeAsset edited = loaded.tree;
    OpData detail = OpData::MakeObject();
    if (OpResult editError = edit(edited, detail); !editError.ok) {
        return editError;
    }

    // 保存前に検証する。壊れた木を書き出すと、次に開いたときに
    // 「AI が壊した」のか「元から壊れていた」のか区別できなくなる。
    std::string validateError;
    if (!fbzz::ai::ValidateBehaviorTreeAsset(edited, &validateError)) {
        return OpResult::Err("BT_INVALID", validateError);
    }

    OpResult result;
    result.command = MakeSaveCommand(context.ctx, HistoryLabel(context, label), loaded.absolute.generic_string(),
                                     std::move(loaded.tree), std::move(edited));
    result.commandApplied = false;
    if (!detail.AsObject().empty()) {
        result.data.Set("detail", std::move(detail));
    }
    return result;
}

} // namespace fbzz::editor::btdoc
