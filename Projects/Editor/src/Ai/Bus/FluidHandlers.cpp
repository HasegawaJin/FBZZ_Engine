/// @file    FluidHandlers.cpp
/// @brief   .fluid レシピの編集と焼きジョブ (fluid.*)。編集・焼きの Command は Operator を呼ぶだけで、ここには照会 (fluid.get / schema / jobStatus) の実体だけを置く。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "OperatorBacked.hpp"
#include "Op/Effects/FluidAssetSupport.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @name 流体 (.fluid)
/// @note レシピの読み書きは ReflectFluidRecipe 1 本に通す。キー名は .fluid (TOML) と同じなので、
/// @note fluid.get で読んだ形をそのまま fluid.set へ返せる。焼き・プレビューは FluidBakeService のジョブで受け付ける。
/// @note id を返すだけにし、バスの drain をベイクで止めない。

JsonValue FluidRecipeToJson(fluid::FluidRecipe recipe)
{
    JsonReadReflector reader(true);
    asset::ReflectFluidRecipe(recipe, reader);
    return reader.Result();
}

JsonValue FluidStringArray(const std::vector<std::string>& items)
{
    JsonValue array = JsonValue::MakeArray();
    for (const std::string& item : items) {
        array.Push(JsonValue(item));
    }
    return array;
}

bool ReadFluidJobId(const JsonValue& payload, std::uint32_t& outId, OpResult& err)
{
    const JsonValue* value = payload.Find("job");
    if (value == nullptr || !value->IsNumber() || value->AsNumber() < 1.0
        || value->AsNumber() > 4294967295.0 || std::floor(value->AsNumber()) != value->AsNumber()) {
        err = OpResult::Err("BAD_ARG", "job (1 以上の整数) が必要です");
        return false;
    }
    outId = static_cast<std::uint32_t>(value->AsNumber());
    return true;
}

JsonValue FluidCatalog(fluid::FluidRecipe recipe)
{
    JsonCatalogReflector catalog;
    asset::ReflectFluidRecipe(recipe, catalog);
    return catalog.Result();
}

const JsonValue* FindFluidCatalogField(const JsonValue* fields, std::string_view name)
{
    if (fields == nullptr || !fields->IsArray()) {
        return nullptr;
    }
    for (const JsonValue& field : fields->AsArray()) {
        const JsonValue* fieldName = field.Find("name");
        if (fieldName != nullptr && fieldName->IsString() && fieldName->AsString() == name) {
            return &field;
        }
    }
    return nullptr;
}

const JsonValue* FluidOperatorElementFields(const JsonValue& catalog, std::string_view list)
{
    const JsonValue* listField = FindFluidCatalogField(&catalog, list);
    return listField != nullptr ? listField->Find("elementFields") : nullptr;
}

/// @brief 部品 1 つぶんの «効いている» 項目名。
/// @note JsonCatalogReflector は FieldIf で隠れた項目も落とさず visible=false で載せる
/// @note 保存は種類によらず全項目で、どれが効くかは種類ごとの要素を反射しないと分からない。
/// @note 見え方は kind (気体 / 液体) でも変わりうるので、両方で見えた項目の和を返す。
JsonValue VisibleFluidOperatorFields(fluid::FluidRecipe recipe, std::string_view list)
{
    std::vector<std::string> names;
    for (const fluid::FluidKind kind : { fluid::FluidKind::Gas, fluid::FluidKind::Liquid }) {
        recipe.kind = kind;
        const JsonValue catalog = FluidCatalog(recipe);
        const JsonValue* elementFields = FluidOperatorElementFields(catalog, list);
        if (elementFields == nullptr || !elementFields->IsArray()) {
            continue;
        }
        for (const JsonValue& field : elementFields->AsArray()) {
            const JsonValue* name = field.Find("name");
            const JsonValue* visible = field.Find("visible");
            if (name == nullptr || !name->IsString()) {
                continue;
            }
            if (visible != nullptr && visible->IsBool() && !visible->AsBool()) {
                continue;
            }
            if (std::find(names.begin(), names.end(), name->AsString()) == names.end()) {
                names.push_back(name->AsString());
            }
        }
    }
    return FluidStringArray(names);
}

/// @brief 種類の一覧は enum のラベル (= TOML の綴り) から採る。
/// @param[in] makeElement makeElement(recipe, typeIndex) はその種類の要素を 1 つだけ持つレシピへ整える。
template <typename MakeElement>
JsonValue FluidOperatorSchema(const JsonValue& baseCatalog, std::string_view list, std::string_view typeField,
                              int limit, MakeElement makeElement)
{
    JsonValue types = JsonValue::MakeArray();
    JsonValue fields = JsonValue::MakeObject();
    const JsonValue* typeDescriptor = FindFluidCatalogField(FluidOperatorElementFields(baseCatalog, list), typeField);
    const JsonValue* labels = typeDescriptor != nullptr ? typeDescriptor->Find("enumLabels") : nullptr;
    if (labels != nullptr && labels->IsArray()) {
        int typeIndex = 0;
        for (const JsonValue& label : labels->AsArray()) {
            fluid::FluidRecipe recipe;
            makeElement(recipe, typeIndex++);
            if (!label.IsString()) {
                continue;
            }
            types.Push(label);
            fields.Set(label.AsString(), VisibleFluidOperatorFields(std::move(recipe), list));
        }
    }
    JsonValue section = JsonValue::MakeObject();
    section.Set("typeField", JsonValue(std::string(typeField)));
    section.Set("limit", JsonValue(limit));
    section.Set("types", std::move(types));
    section.Set("fields", std::move(fields));
    return section;
}

OpResult DoFluidSchema()
{
    fluid::FluidRecipe recipe;
    // 配列のスキーマは先頭要素から採る (JsonCatalogReflector)。空のままだと要素の項目が 1 つも出ない。
// motion.key / amount.key も配列なので、部品ごとに 1 キーを持たせる (障害物に amount は無い)。
    recipe.sources.emplace_back();
    recipe.sources.back().motion.keys.emplace_back();
    recipe.sources.back().amount.keys.emplace_back();
    recipe.forces.emplace_back();
    recipe.forces.back().motion.keys.emplace_back();
    recipe.forces.back().amount.keys.emplace_back();
    recipe.colliders.emplace_back();
    recipe.colliders.back().motion.keys.emplace_back();
    const JsonValue catalog = FluidCatalog(recipe);

    JsonValue operators = JsonValue::MakeObject();
    operators.Set("source", FluidOperatorSchema(catalog, "source", "shape", fluid::kMaxFluidSources,
        [](fluid::FluidRecipe& target, int typeIndex) {
            target.sources.emplace_back();
            target.sources.back().shape = static_cast<fluid::FluidSourceShape>(typeIndex);
        }));
    operators.Set("force", FluidOperatorSchema(catalog, "force", "type", fluid::kMaxFluidForces,
        [](fluid::FluidRecipe& target, int typeIndex) {
            target.forces.emplace_back();
            target.forces.back().type = static_cast<fluid::FluidForceType>(typeIndex);
        }));
    operators.Set("collider", FluidOperatorSchema(catalog, "collider", "shape", fluid::kMaxFluidColliders,
        [](fluid::FluidRecipe& target, int typeIndex) {
            target.colliders.emplace_back();
            target.colliders.back().shape = static_cast<fluid::FluidColliderShape>(typeIndex);
        }));
    JsonValue limits = JsonValue::MakeObject();
    limits.Set("source", JsonValue(fluid::kMaxFluidSources));
    limits.Set("force", JsonValue(fluid::kMaxFluidForces));
    limits.Set("collider", JsonValue(fluid::kMaxFluidColliders));
    limits.Set("motionKey", JsonValue(fluid::kMaxFluidMotionKeys));

    JsonValue presets = JsonValue::MakeArray();
    JsonValue presetLabels = JsonValue::MakeArray();
    for (const FluidPresetEntry& entry : FluidPresetEntries()) {
        presets.Push(JsonValue(entry.id));
        presetLabels.Push(JsonValue(asset::FluidPresetName(entry.preset)));
    }
    JsonValue bakeModes = JsonValue::MakeArray();
    bakeModes.Push(JsonValue("2d"));
    bakeModes.Push(JsonValue("3d"));

    JsonValue result = JsonValue::MakeObject();
    result.Set("fields", catalog);
    result.Set("operators", std::move(operators));
    result.Set("limits", std::move(limits));
    result.Set("presets", std::move(presets));
    result.Set("presetLabels", std::move(presetLabels));
    result.Set("bakeModes", std::move(bakeModes));
    result.Set("hint", JsonValue(std::string(
        "流体は部品の組み合わせで作ります: source (発生源。気体は密度・温度・燃料を注ぎ、液体は粒子を撃ち出す。最大 16)、"
        "force (流れにかかる力。最大 8)、collider (障害物。流体が入り込めない形。最大 8) の 3 つのリスト。"
        "部品は fluid_add_operator で足し (type に形 / 力の種類のラベル)、fluid_remove_operator / fluid_move_operator で消す・並べ替えます。"
        "種類ごとに効く項目は operators.<source|force|collider>.fields.<種類> です (他の項目も保存はされますが、その種類では効きません)。"
        "fields の source / force / collider は既定の種類 (sphere / wind / sphere) で採った目録で、visible もその種類のものです。"
        "部品の motion.key は {time, offset} の配列 (最大 8、time の昇順) で、部品の中心を時間で動かします "
        "(motion.inherit_velocity で動きの速さを流れに足す)。"
        "collider の shape は sphere (size.x = 半径) / box (size = 各軸の半分。回転なし) / plane (center を通り direction を法線とする面。"
        "法線の反対側がすべて固体で、壁や斜めの床になる) / capsule (center を通り direction を軸とする線分に肉を付けた形。"
        "size.x = 半径、size.y = 芯の半分の長さで両端は半球。腕・脚・棒・パイプ) / cylinder (同じ size で両端が平らな柱)。"
        "動く collider (motion.key) は流体を押しのけます。"
        "friction は液体が表面を滑るときの減速、start_time / duration で居る時間を区切れます。"
        "床は collider ではなく今までどおり gas.floor / liquid.floor で別に持ちます。"
        "source の shape \"texture\" は画像の形に湧きます (文字・ロゴ・魔法陣): direction を法線とする板に texture "
        "(projectRoot 相対の画像パス。例 \"Assets/Textures/Logo.png\") を貼り、白く不透明なところほど強く注ぎます (輝度 × α)。"
        "size.x / size.y が板の半幅 / 半高さ、size.z が厚みの半分。画像が見つからなくても書き込みは通り、応答の warnings に載ります。"
        "source の shape \"capsule\" は direction を軸とする線分に肉を付けた形 (size.x = 半径、size.y = 芯の半分の長さ。両端は半球。"
        "腕・脚・棒から湧く煙)、\"cylinder\" は両端が平らな柱 (煙突・通気口から柱状に立ち上る煙。cone は広がり、ring は輪になる)。"
        "fluid_set の fields は fluid_get の recipe と同じ形です (部分指定可・省いたキーは既存値のまま)。"
        "入れ子は {\"gas\":{\"buoyancy\":2}} でも \"gas.buoyancy\" でも書けます。"
        "オブジェクト配列は配列ごと渡すと要素数がその長さになり (上限を超えた分は切り詰めて clamped で返す)、"
        "1 要素だけなら \"source.0.density\"。"
        "enum は添字の数値かラベル文字列 (大文字小文字は問わない。例 \"source.0.shape\": \"cone\" / \"force.0.type\": \"vortex\" / "
        "\"collider.0.shape\": \"plane\")、"
        "焼き方は \"bake.mode\": \"2d\" | \"3d\"。"
        "発生源ごとに色を変えるには render.use_albedo_ramp=true にし、render.albedo_ramp (4 点固定の "
        "{color: リニア RGB, position: 0〜1 の昇順} の配列) に色を並べて、各 source の color_key (0〜1) でどの色かを選びます "
        "(例 \"source.1.color_key\": 1)。気体は色が煙に乗って運ばれ、複数の発生源の煙が混ざると色も混ざります。"
        "液体は粒子ごとに撃ち出した発生源の色を持ちます (水と血を 1 枚に焼き分けられる)。"
        "use_albedo_ramp が false なら color_key は効かず、smoke_color / liquid_color の 1 色です。"
        "3d でもループ (output.loop) と歪み (render.shading=\"distortion\") を焼け、全プリセットが 3d で焼けます。"
        "bake.solver は \"auto\" (既定。GPU で解き、使えなければ CPU へ落ちる) / \"gpu\" (落とさず失敗させる。"
        "同じ .fluid から必ず同じ絵が欲しいとき) / \"cpu\" (常に CPU・96³ まで) の 3 つです。"
        "どれで解いたかは fluid_job_status の solverUsed に出ます。"
        "焼きとプレビューは同じ経路で解くので、fluid_preview の frame と fluid_bake のコマは同じ絵です。"
        "絵が変わったかどうかは fingerprint (16 桁) の一致で判定できます。")));
    return OkJson(std::move(result));
}

OpResult DoFluidGet(editor::EditorContext& ctx, const JsonValue& payload)
{
    std::filesystem::path file;
    std::string relative;
    OpResult err;
    if (!ResolveFluidPath(ctx, StringField(payload, "path"), file, relative, err)) {
        return err;
    }
    fluid::FluidRecipe recipe;
    if (!LoadFluidAt(file, relative, recipe, err)) {
        return err;
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("bakeMode", JsonValue(recipe.bake.mode == fluid::FluidBakeMode::Volume3D ? "3d" : "2d"));
    result.Set("recipe", FluidRecipeToJson(recipe));
    return OkJson(std::move(result));
}

OpResult DoFluidJobStatus(editor::EditorContext& ctx, const JsonValue& payload)
{
    std::uint32_t id = 0;
    OpResult err;
    if (!ReadFluidJobId(payload, id, err)) {
        return err;
    }
    // サービスが無ければジョブも存在し得ない。区別すると AI が «待てば出る» と誤読する。
    const editor::FluidJobStatus* status = ctx.fluidBake != nullptr ? ctx.fluidBake->Find(id) : nullptr;
    if (status == nullptr)
        return OpResult::Err("FLUID_JOB_NOT_FOUND", "ジョブが見つかりません: " + std::to_string(id)
                            + " (終わったジョブは直近 32 件だけ残ります)");

    JsonValue outputs = JsonValue::MakeArray();
    for (const std::string& output : status->outputs) {
        outputs.Push(JsonValue(FluidProjectRelative(ctx, output)));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("job", JsonValue(static_cast<std::int64_t>(status->id)));
    result.Set("kind", JsonValue(status->kind == editor::FluidJobKind::Preview ? "preview" : "bake"));
    result.Set("state", JsonValue(editor::FLUID_JOB_STATE_TABLE.ToCString(status->state, "failed")));
    result.Set("finished", JsonValue(status->Finished()));
    result.Set("progress", JsonValue(static_cast<double>(status->progress)));
    result.Set("simulationSeconds", JsonValue(static_cast<double>(status->simulationSeconds)));
    result.Set("renderSeconds", JsonValue(static_cast<double>(status->renderSeconds)));
    result.Set("outputSeconds", JsonValue(static_cast<double>(status->outputSeconds)));
    result.Set("elapsedSeconds", JsonValue(static_cast<double>(status->elapsedSeconds)));
    result.Set("remainingSeconds", JsonValue(static_cast<double>(status->remainingSeconds)));
    result.Set("slowestSimulationFrame", JsonValue(static_cast<std::int64_t>(status->slowestSimulationFrame)));
    result.Set("slowestSimulationFrameSeconds", JsonValue(static_cast<double>(status->slowestSimulationFrameSeconds)));
    result.Set("slowestRenderFrame", JsonValue(static_cast<std::int64_t>(status->slowestRenderFrame)));
    result.Set("slowestRenderFrameSeconds", JsonValue(static_cast<double>(status->slowestRenderFrameSeconds)));
    result.Set("colorEncodeSeconds", JsonValue(static_cast<double>(status->colorEncodeSeconds)));
    result.Set("motionEncodeSeconds", JsonValue(static_cast<double>(status->motionEncodeSeconds)));
    result.Set("sixWayEncodeSeconds", JsonValue(static_cast<double>(status->sixWayEncodeSeconds)));
    result.Set("fluidPath", JsonValue(FluidProjectRelative(ctx, status->fluidPath)));
    result.Set("message", JsonValue(status->message));
    result.Set("outputs", std::move(outputs));
    result.Set("materialPath", JsonValue(FluidProjectRelative(ctx, status->materialPath)));
    result.Set("vfxPath", JsonValue(FluidProjectRelative(ctx, status->vfxPath)));
    result.Set("previewPngPath", JsonValue(FluidProjectRelative(ctx, status->previewPngPath)));
    // 指紋は «前と同じ絵か» を画像を見比べずに決めるための値。ソルバーとフォールバックの理由も返し、
// «同じレシピなのに絵が違う» の原因 (GPU が使えず CPU で解かれた) を AI 側で切り分けられるようにする。
    if (!status->fingerprint.empty()) {
        result.Set("fingerprint", JsonValue(status->fingerprint));
    }
    if (!status->solverUsed.empty()) {
        result.Set("solverUsed", JsonValue(status->solverUsed));
    }
    if (!status->fallbackReason.empty()) {
        result.Set("fallbackReason", JsonValue(status->fallbackReason));
    }
    result.Set("seed", JsonValue(static_cast<std::int64_t>(status->seed)));
    if (status->kind == editor::FluidJobKind::Preview) {
        result.Set("frame", JsonValue(static_cast<std::int64_t>(status->previewFrame)));
    }

    const JsonValue* includeValue = payload.Find("includeImage");
    const bool includeImage = includeValue == nullptr || includeValue->AsBool(true);
    if (includeImage && status->kind == editor::FluidJobKind::Preview
        && status->state == editor::FluidJobState::Done && !status->previewPngPath.empty()) {
        std::vector<std::uint8_t> bytes;
        if (util::FileSystem::ReadBinary(util::FileSystem::PathFromUtf8(status->previewPngPath), bytes)
            && !bytes.empty() && bytes.size() <= 16u * 1024u * 1024u) {
            // asset.thumbnail と同じ形。MCP 側はこれをそのまま image content へ移す。
            JsonValue image = JsonValue::MakeObject();
            image.Set("mimeType", JsonValue("image/png"));
            image.Set("base64", JsonValue(Base64Encode(bytes)));
            image.Set("path", JsonValue(FluidProjectRelative(ctx, status->previewPngPath)));
            result.Set("image", std::move(image));
        }
    }
    return OkJson(std::move(result));
}

} // namespace

namespace {

/// @brief payload を Operator の引数へ写す。宣言された引数と同じ名前のキーを、型が合うものだけ写す。
/// @note 引数は省略可で宣言してある。欠落・型違いの符号と文言は Operator の exec が従来どおり返すので、ここでは検証しない。
bool ReadFluidArguments(const editor::EditorContext&, const EditorOperator& op, const JsonValue& payload,
                        OpArgs& args, OpResult&)
{
    for (const OpParam& param : op.params) {
        const JsonValue* value = payload.Find(param.name.c_str());
        if (value == nullptr || (param.type != OpParamType::Data && value->IsNull())) {
            continue;
        }
        if (param.type == OpParamType::Data) {
            args.Set(param.name, JsonToOpData(*value));
        } else if (param.type == OpParamType::String && value->IsString()) {
            args.Set(param.name, value->AsString());
        } else if (param.type == OpParamType::Bool && value->IsBool()) {
            args.Set(param.name, value->AsBool());
        }
    }
    return true;
}

/// @brief .fluid の作成・編集。Undo でき、editor.transaction にも混ぜられる (transactional)。
constexpr OperatorBinding FLUID_ASSET_BINDINGS[] = {
    {"fluid.create",         "fluid.asset.create",          {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments, false, true},
    {"fluid.set",            "fluid.asset.set",             {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments, false, true},
    {"fluid.addOperator",    "fluid.asset.add_operator",    {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments, false, true},
    {"fluid.removeOperator", "fluid.asset.remove_operator", {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments, false, true},
    {"fluid.moveOperator",   "fluid.asset.move_operator",   {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments, false, true},
};

/// @brief 焼き系。ジョブを積むだけで Undo できないため transaction へ混ぜさせない。
constexpr OperatorBinding FLUID_JOB_BINDINGS[] = {
    {"fluid.preview",      "fluid.bake.preview",         {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments},
    {"fluid.bake",         "fluid.bake.start",           {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments},
    {"fluid.cancel",       "fluid.bake.cancel",          {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments},
    {"fluid.createEffect", "fluid.asset.create_effect",  {}, &RegisterWaterfallFluidOperators, nullptr, nullptr, &ReadFluidArguments},
};

} // namespace

void RegisterFluidHandlers(BusHandlerTable& table)
{
    table.AddQuery("fluid.schema", [](BusCall&) { return DoFluidSchema(); });
    table.AddQuery("fluid.get", [](BusCall& call) { return DoFluidGet(call.ctx, call.payload); });
    table.AddQuery("fluid.jobStatus", [](BusCall& call) { return DoFluidJobStatus(call.ctx, call.payload); });

    AddOperatorCommands(table, FLUID_ASSET_BINDINGS);
    AddOperatorCommands(table, FLUID_JOB_BINDINGS);
}

} // namespace fbzz::editor::ai::bus
