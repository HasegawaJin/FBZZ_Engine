/// @file    FluidAssetOperators.cpp
/// @brief   .fluid アセットを作る・fields を書く・部品 (発生源 / 力 / 障害物) を増減して並べ替える Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの fluid.create / fluid.set / fluid.addOperator / fluid.removeOperator / fluid.moveOperator の編集の実体は、ここの Operator が持つ。バスは payload を引数へ写して呼ぶだけ。
/// @note 5 つとも適用前の command を返す (deferredApply)。バスの transaction が複数の編集を 1 つの履歴へ束ねるため、適用は呼び出し側が行う。
/// @note Fluid Editor が開いている未保存の文書を扱う fluid.editor.* とは別物。こちらはディスク上の .fluid を直接書く。
/// @see Docs/design/editor-operator-model.md
#include "FluidAssetSupport.hpp"
#include "Op/OperatorSupport.hpp"

#include <Editor/EditorContext.hpp>
#include <Core/Util/StringUtils.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

/// @brief 適用前の command を返す。応答は detail 本体 (path / changed / warnings など)。
/// @param[in] busType dryRun の応答の would に載せる AI バスの型名。
/// @note dryRun のときは command を返さず、AI バスの応答の形 (dryRun / would / detail) の data だけを返す。何も書かない。
OpResult DeferredFluidEdit(const OpArgs& args, const char* busType, std::unique_ptr<ICommand> command, OpData detail)
{
    OpResult result;
    if (args.GetBool("dryRun")) {
        result.data.Set("dryRun", OpData(true));
        result.data.Set("would", OpData(busType));
        result.data.Set("detail", std::move(detail));
        return result;
    }
    result.command = std::move(command);
    result.commandApplied = false;
    result.data = std::move(detail);
    return result;
}

/// @brief 部品リスト。name は ReflectFluidRecipe の配列キー、typeField は種類を決める enum のキー。
struct FluidPartList {
    std::string name; ///< ReflectFluidRecipe の配列キー。
    std::string typeField; ///< 種類を決める enum のキー。
    std::size_t limit = 0; ///< 部品の数の上限。
    const char* noun = "";  ///< 履歴の名前 ("Add Fluid Collider")。
};

bool ReadFluidPartList(const OpArgs& args, FluidPartList& out, OpResult& err)
{
    const std::string list = util::StringUtils::ToLowerCopy(args.GetString("list"));
    if (list == "source") {
        out = { list, "shape", static_cast<std::size_t>(fluid::kMaxFluidSources), "Source" };
        return true;
    }
    if (list == "force") {
        out = { list, "type", static_cast<std::size_t>(fluid::kMaxFluidForces), "Force" };
        return true;
    }
    if (list == "collider") {
        out = { list, "shape", static_cast<std::size_t>(fluid::kMaxFluidColliders), "Collider" };
        return true;
    }
    err = OpResult::Err("BAD_ARG", "list must be one of \"source\" (emitter) / \"force\" (force) / \"collider\" (obstacle): "
                       + args.GetString("list"));
    return false;
}

/// @brief 部品の配列は種類ごとに要素の型が違う。list の名前で 1 本選んで fn へ渡す。
/// @pre list は ReadFluidPartList を通った名前であること。
template <typename Fn>
auto WithFluidPartList(fluid::FluidRecipe& recipe, const std::string& list, Fn&& fn)
{
    if (list == "source") {
        return fn(recipe.sources);
    }
    if (list == "force") {
        return fn(recipe.forces);
    }
    return fn(recipe.colliders);
}

/// @brief 省略なら hasValue=false で成功。数値でない・整数でない・[0, maxInclusive] の外は BAD_ARG。
bool ReadFluidPartIndex(const OpArgs& args, const char* key, std::size_t maxInclusive,
                        std::size_t& out, bool& hasValue, OpResult& err)
{
    const OpData* value = PresentFluidArg(args, key);
    hasValue = value != nullptr;
    if (!hasValue) {
        return true;
    }
    double number = 0.0;
    const bool integral = FluidNumber(*value, number) && number >= 0.0
        && std::floor(number) == number
        && number <= static_cast<double>(maxInclusive);
    if (!integral) {
        err = OpResult::Err("BAD_ARG", std::string(key) + " must be an integer from 0 to " + std::to_string(maxInclusive)
                           + ".");
        return false;
    }
    out = static_cast<std::size_t>(number);
    return true;
}

/// @brief ReflectFluidRecipe の ReflectList (Inspector の並べ替え) と同じ «取り出して差し込む» 意味にそろえる。
template <typename T>
void MoveFluidPart(std::vector<T>& items, std::size_t from, std::size_t to)
{
    if (from == to) {
        return;
    }
    T moved = std::move(items[from]);
    items.erase(items.begin() + static_cast<std::ptrdiff_t>(from));
    items.insert(items.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
}

/// @brief 部品を編集する 3 つの Operator が共有する前半。パスを解決して .fluid を読み、list を決める。
struct FluidPartEdit {
    std::filesystem::path file;     ///< 書き込む .fluid の絶対パス。
    std::string           relative; ///< projectRoot 相対のパス。
    fluid::FluidRecipe    recipe;   ///< 読んだレシピ。
    FluidPartList         list;     ///< 編集する部品リスト。
    std::size_t           count = 0; ///< 編集前の部品数。
    OpData                detail = OpData::MakeObject(); ///< 応答の detail。path と list を先に載せる。
};

bool PrepareFluidPartEdit(const OpContext& context, const OpArgs& args, FluidPartEdit& edit, OpResult& err)
{
    if (!ResolveFluidPath(context.ctx, args.GetString("path"), edit.file, edit.relative, err)) {
        return false;
    }
    if (!LoadFluidAt(edit.file, edit.relative, edit.recipe, err)) {
        return false;
    }
    if (!ReadFluidPartList(args, edit.list, err)) {
        return false;
    }
    edit.count = WithFluidPartList(edit.recipe, edit.list.name, [](const auto& items) { return items.size(); });
    edit.detail.Set("path", OpData(edit.relative));
    edit.detail.Set("list", OpData(edit.list.name));
    return true;
}

/// @brief fluid.asset.create。プリセットから新しい .fluid を作る。
OpResult CreateFluidAsset(OpContext& context, const OpArgs& args)
{
    namespace fs = std::filesystem;
    EditorContext& ctx = context.ctx;
    fs::path file;
    std::string relative;
    OpResult err;
    if (!ResolveFluidPath(ctx, args.GetString("path"), file, relative, err)) {
        return err;
    }

    std::string presetName = args.GetString("preset");
    if (presetName.empty()) {
        presetName = "Smoke";
    }
    asset::FluidPreset preset = asset::FluidPreset::Smoke;
    if (!FindFluidPreset(presetName, preset)) {
        return OpResult::Err("UNKNOWN_PRESET", "Unknown preset: " + presetName + " (" + FluidPresetIdList() + ")");
    }
    const bool overwrite = args.GetBool("overwrite");
    std::error_code ec;
    const bool exists = fs::exists(file, ec);
    if (exists && !overwrite) {
        return OpResult::Err("FLUID_EXISTS", "Already exists: " + relative + " (use overwrite=true to replace)");
    }

    OpData detail = OpData::MakeObject();
    detail.Set("path", OpData(relative));
    detail.Set("preset", OpData(presetName));
    detail.Set("overwrote", OpData(exists));
    std::vector<std::string> warnings;
    AppendFluidEditorWarning(file, warnings);
    if (!warnings.empty()) {
        detail.Set("warnings", FluidStringList(warnings));
    }
    return DeferredFluidEdit(args, "fluid.create", MakeFluidReplaceCommand(ctx, HistoryLabel(context, "Create Fluid"), file,
                                                     asset::MakeFluidPreset(preset), args.GetString("path")),
                             std::move(detail));
}

/// @brief fluid.asset.set。fields の項目を .fluid へ書く。1 つでも書けないキーがあれば何も書かない。
OpResult SetFluidAssetFields(OpContext& context, const OpArgs& args)
{
    EditorContext& ctx = context.ctx;
    std::filesystem::path file;
    std::string relative;
    OpResult err;
    if (!ResolveFluidPath(ctx, args.GetString("path"), file, relative, err)) {
        return err;
    }
    fluid::FluidRecipe recipe;
    if (!LoadFluidAt(file, relative, recipe, err)) {
        return err;
    }
    const OpData* fields = args.GetData("fields");
    if (fields == nullptr || !fields->IsObject() || fields->AsObject().empty()) {
        return OpResult::Err("BAD_ARG", "fields must be an object with at least one item.");
    }
    std::vector<std::string> changed;
    std::vector<std::string> clamped;
    if (!ApplyFluidFields(recipe, *fields, changed, err, &clamped)) {
        return err;
    }
    std::vector<std::string> warnings;
    if (!CheckFluidTextureSources(ctx, recipe, changed, warnings, err)) {
        return err;
    }
    AppendFluidEditorWarning(file, warnings);

    OpData detail = OpData::MakeObject();
    detail.Set("path", OpData(relative));
    detail.Set("changed", FluidStringList(changed));
    if (!clamped.empty()) {
        detail.Set("clamped", FluidStringList(clamped));
    }
    if (!warnings.empty()) {
        detail.Set("warnings", FluidStringList(warnings));
    }
    // 書き込む内容は組み立て時に決めない。transaction で同じ .fluid を続けて編集しても、2 回目が 1 回目を上書きしないよう、実行時に読み直したレシピへ同じ fields を適用する。
    FluidRecipeEdit edit = [fieldsCopy = *fields](fluid::FluidRecipe& target, std::string& reason) {
        std::vector<std::string> appliedKeys;
        OpResult applyError;
        if (!ApplyFluidFields(target, fieldsCopy, appliedKeys, applyError)) {
            reason = applyError.message;
            return false;
        }
        return true;
    };
    return DeferredFluidEdit(args, "fluid.set",
                             MakeFluidWriteCommand(ctx, HistoryLabel(context, "Set Fluid Fields"), file, std::move(edit), true,
                                                   args.GetString("path")),
                             std::move(detail));
}

/// @brief 部品を 1 つ差し込む編集。組み立て時の検証と、実行時の読み直しへの適用が同じ関数を通る。
struct FluidPartAdd {
    FluidPartList        list;                 ///< 差し込む先のリスト。
    bool                 hasIndex = false;     ///< 位置の指定があるか。無ければ実行時の末尾。
    std::size_t          index = 0;            ///< 指定された位置。実行時の部品数を超えるときは末尾へ寄せる。
    std::optional<OpData> type;                ///< 部品の種類 (ラベルか添字)。
    std::optional<OpData> fields;              ///< 新しい部品 1 つぶんの部分指定。
};

/// @param[out] outIndex 差し込んだ位置。
/// @param[out] err 失敗時のエラー。
bool ApplyFluidPartAdd(const FluidPartAdd& add, fluid::FluidRecipe& recipe, std::size_t& outIndex,
                       std::vector<std::string>& changed, std::vector<std::string>& clamped, OpResult& err)
{
    const FluidPartList& list = add.list;
    const std::size_t count = WithFluidPartList(recipe, list.name, [](const auto& items) { return items.size(); });
    if (count >= list.limit) {
        err = OpResult::Err("OPERATOR_LIMIT", list.name + " allows at most " + std::to_string(list.limit)
                           + " operators (currently " + std::to_string(count) + "). Remove unneeded operators with fluid_remove_operator.");
        return false;
    }
    const std::size_t index = add.hasIndex ? (std::min)(add.index, count) : count;
    WithFluidPartList(recipe, list.name, [index](auto& items) {
        using Item = typename std::decay_t<decltype(items)>::value_type;
        items.insert(items.begin() + static_cast<std::ptrdiff_t>(index), Item{});
    });
    outIndex = index;
    const std::string elementPath = list.name + "." + std::to_string(index);

    if (add.type.has_value()) {
        if (!add.type->IsString() && !add.type->IsInt() && !add.type->IsFloat()) {
            err = OpResult::Err("BAD_ARG", "type must be a label string (see operators." + list.name + ".types in fluid_schema).");
            return false;
        }
        FluidFieldReport report;
        ApplyFluidValue(recipe, elementPath + "." + list.typeField, *add.type, report);
        if (!report.errors.empty() || report.applied.empty()) {
            err = OpResult::Err("BAD_ARG", "Unknown type."
                               + (report.errors.empty() ? std::string{} : ": " + report.errors.front()));
            return false;
        }
    }
    if (add.fields.has_value()) {
        if (!add.fields->IsObject()) {
            err = OpResult::Err("BAD_ARG", "fields must be an object (a partial specification for one new operator).");
            return false;
        }
        if (!ApplyFluidFields(recipe, *add.fields, changed, err, &clamped, elementPath)) {
            return false;
        }
    }
    return true;
}

/// @brief 部品を 1 つ消す編集。
bool ApplyFluidPartRemove(const std::string& listName, std::size_t index, fluid::FluidRecipe& recipe, std::string& reason)
{
    const std::size_t count = WithFluidPartList(recipe, listName, [](const auto& items) { return items.size(); });
    if (index >= count) {
        reason = listName + " operator index is out of range: " + std::to_string(index);
        return false;
    }
    WithFluidPartList(recipe, listName, [index](auto& items) {
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(index));
    });
    return true;
}

/// @brief 部品を from から to へ移す編集。
bool ApplyFluidPartMove(const std::string& listName, std::size_t from, std::size_t to, fluid::FluidRecipe& recipe,
                        std::string& reason)
{
    const std::size_t count = WithFluidPartList(recipe, listName, [](const auto& items) { return items.size(); });
    if (from >= count || to >= count) {
        reason = listName + " operator index is out of range: " + std::to_string(from) + " -> " + std::to_string(to);
        return false;
    }
    WithFluidPartList(recipe, listName, [from, to](auto& items) { MoveFluidPart(items, from, to); });
    return true;
}

/// @brief fluid.asset.add_operator。部品を 1 つ差し込み、種類と fields を設定する。
OpResult AddFluidPart(OpContext& context, const OpArgs& args)
{
    FluidPartEdit edit;
    OpResult err;
    if (!PrepareFluidPartEdit(context, args, edit, err)) {
        return err;
    }
    const FluidPartList& list = edit.list;
    const std::size_t count = edit.count;
    if (count >= list.limit) {
        return OpResult::Err("OPERATOR_LIMIT", list.name + " allows at most " + std::to_string(list.limit)
                            + " operators (currently " + std::to_string(count) + "). Remove unneeded operators with fluid_remove_operator.");
    }
    FluidPartAdd add;
    add.list = list;
    if (!ReadFluidPartIndex(args, "index", count, add.index, add.hasIndex, err)) {
        return err;
    }
    if (const OpData* typeValue = PresentFluidArg(args, "type")) {
        add.type = *typeValue;
    }
    if (const OpData* fields = PresentFluidArg(args, "fields")) {
        add.fields = *fields;
    }

    // 組み立て時は今のファイルで検証し、応答の detail を作る。書く内容は実行時に読み直して同じ編集を当てる。
    std::size_t index = 0;
    std::vector<std::string> changed;
    std::vector<std::string> clamped;
    if (!ApplyFluidPartAdd(add, edit.recipe, index, changed, clamped, err)) {
        return err;
    }
    std::vector<std::string> warnings;
    if (list.name == "source"
        && !CheckFluidTextureSources(context.ctx, edit.recipe, changed, warnings, err, index)) {
        return err;
    }
    edit.detail.Set("index", OpData(static_cast<int>(index)));
    edit.detail.Set("count", OpData(static_cast<int>(count + 1)));
    edit.detail.Set("changed", FluidStringList(changed));
    if (!clamped.empty()) {
        edit.detail.Set("clamped", FluidStringList(clamped));
    }
    if (!warnings.empty()) {
        edit.detail.Set("warnings", FluidStringList(warnings));
    }
    FluidRecipeEdit apply = [add](fluid::FluidRecipe& target, std::string& reason) {
        std::size_t appliedIndex = 0;
        std::vector<std::string> appliedKeys;
        std::vector<std::string> clampedKeys;
        OpResult applyError;
        if (!ApplyFluidPartAdd(add, target, appliedIndex, appliedKeys, clampedKeys, applyError)) {
            reason = applyError.message;
            return false;
        }
        return true;
    };
    return DeferredFluidEdit(args, "fluid.addOperator",
                             MakeFluidWriteCommand(context.ctx, HistoryLabel(context, (std::string("Add Fluid ") + list.noun).c_str()),
                                                   edit.file, std::move(apply), true, args.GetString("path")),
                             std::move(edit.detail));
}

/// @brief fluid.asset.remove_operator。部品を 1 つ消す。
OpResult RemoveFluidPart(OpContext& context, const OpArgs& args)
{
    FluidPartEdit edit;
    OpResult err;
    if (!PrepareFluidPartEdit(context, args, edit, err)) {
        return err;
    }
    const FluidPartList& list = edit.list;
    const std::size_t count = edit.count;
    if (count == 0) {
        return OpResult::Err("BAD_ARG", list.name + " has no operators.");
    }
    std::size_t index = 0;
    bool hasIndex = false;
    if (!ReadFluidPartIndex(args, "index", count - 1, index, hasIndex, err)) {
        return err;
    }
    if (!hasIndex) {
        return OpResult::Err("BAD_ARG", "index (index of the operator to remove) is required.");
    }
    edit.detail.Set("removed", OpData(static_cast<int>(index)));
    edit.detail.Set("count", OpData(static_cast<int>(count - 1)));
    FluidRecipeEdit apply = [name = list.name, index](fluid::FluidRecipe& target, std::string& reason) {
        return ApplyFluidPartRemove(name, index, target, reason);
    };
    return DeferredFluidEdit(args, "fluid.removeOperator",
                             MakeFluidWriteCommand(context.ctx, HistoryLabel(context, (std::string("Remove Fluid ") + list.noun).c_str()),
                                                   edit.file, std::move(apply), true, args.GetString("path")),
                             std::move(edit.detail));
}

/// @brief fluid.asset.move_operator。部品を from の位置から to の位置へ移す。
OpResult MoveFluidPartOperator(OpContext& context, const OpArgs& args)
{
    FluidPartEdit edit;
    OpResult err;
    if (!PrepareFluidPartEdit(context, args, edit, err)) {
        return err;
    }
    const FluidPartList& list = edit.list;
    const std::size_t count = edit.count;
    if (count == 0) {
        return OpResult::Err("BAD_ARG", list.name + " has no operators.");
    }
    std::size_t from = 0;
    std::size_t to = 0;
    bool hasFrom = false;
    bool hasTo = false;
    if (!ReadFluidPartIndex(args, "from", count - 1, from, hasFrom, err)) {
        return err;
    }
    if (!ReadFluidPartIndex(args, "to", count - 1, to, hasTo, err)) {
        return err;
    }
    if (!hasFrom || !hasTo) {
        return OpResult::Err("BAD_ARG", "from and to (operator indices) are required.");
    }
    edit.detail.Set("from", OpData(static_cast<int>(from)));
    edit.detail.Set("to", OpData(static_cast<int>(to)));
    FluidRecipeEdit apply = [name = list.name, from, to](fluid::FluidRecipe& target, std::string& reason) {
        return ApplyFluidPartMove(name, from, to, target, reason);
    };
    return DeferredFluidEdit(args, "fluid.moveOperator",
                             MakeFluidWriteCommand(context.ctx, HistoryLabel(context, (std::string("Move Fluid ") + list.noun).c_str()),
                                                   edit.file, std::move(apply), true, args.GetString("path")),
                             std::move(edit.detail));
}

/// @brief 5 つの Operator が共有する宣言。引数は省略可にして、欠けたときの符号と文言は exec が固定で返す。
EditorOperator MakeFluidAssetOperator(const char* id, const char* label, const char* description,
                                      std::vector<OpParam> params, OpExec exec)
{
    EditorOperator op;
    op.id = id;
    op.label = label;
    op.category = "Fluid";
    op.desc = description;
    op.caution = "Rewrites a .fluid under projectRoot. Undo restores the state before the write.";
    op.kind = OpKind::Action;
    op.dialog = OpDialog::NONE;
    op.deferredApply = true;
    params.push_back(MakeParam("dryRun", OpParamType::Bool, "Only validates without writing, and returns what would be done (would / detail) (AI bus dryRun)"));
    op.params = std::move(params);
    op.exec = std::move(exec);
    return op;
}

} // namespace

void RegisterFluidAssetOperators(OperatorRegistry& registry)
{
    const OpParam path = MakeParam("path", OpParamType::String, "projectRoot-relative path of the .fluid");
    const OpParam list = MakeParam("list", OpParamType::String, "Operator lists: source (emitter) / force (force) / collider (obstacle)");
    registry.Register(MakeFluidAssetOperator(
        "fluid.asset.create", "Create Fluid Asset", "Creates a .fluid from a preset. An existing file is replaced only when overwrite=true.",
        { path, MakeParam("preset", OpParamType::String, "Preset identifier (default Smoke)"), MakeParam("overwrite", OpParamType::Bool, "Replace an existing file") },
        CreateFluidAsset));
    registry.Register(MakeFluidAssetOperator(
        "fluid.asset.set", "Set Fluid Asset Fields", "Writes .fluid items given partially with the same key names as TOML. If any single key cannot be written, nothing is written.",
        { path, MakeParam("fields", OpParamType::Data, "Items to write. Dot-separated keys or nested objects") },
        SetFluidAssetFields));
    registry.Register(MakeFluidAssetOperator(
        "fluid.asset.add_operator", "Add Fluid Part", "Inserts one operator (emitter / force / obstacle) into a .fluid.",
        { path, list, MakeParam("type", OpParamType::Data, "Operator type (label or index)"), MakeParam("index", OpParamType::Data, "Insert position. Defaults to the end"),
          MakeParam("fields", OpParamType::Data, "Partial specification for one new operator") },
        AddFluidPart));
    registry.Register(MakeFluidAssetOperator(
        "fluid.asset.remove_operator", "Remove Fluid Part", "Removes one operator from a .fluid.",
        { path, list, MakeParam("index", OpParamType::Data, "Index of the operator to remove") },
        RemoveFluidPart));
    registry.Register(MakeFluidAssetOperator(
        "fluid.asset.move_operator", "Move Fluid Part", "Moves an operator of a .fluid to another position.",
        { path, list, MakeParam("from", OpParamType::Data, "Index of the operator to move"), MakeParam("to", OpParamType::Data, "Destination index") },
        MoveFluidPartOperator));
}

} // namespace fbzz::editor
