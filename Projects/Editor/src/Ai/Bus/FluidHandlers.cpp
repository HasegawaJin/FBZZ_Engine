/// @file    FluidHandlers.cpp
/// @brief   .fluid レシピの編集と焼きジョブ (fluid.*)。編集・焼きの Command は Operator を呼ぶだけで、ここには照会 (fluid.get / schema / jobStatus) の実体だけを置く。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "PayloadArgs.hpp"
#include "OperatorBacked.hpp"
#include "Op/Effects/FluidAssetSupport.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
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
        err = OpResult::Err("BAD_ARG", "job (an integer of 1 or more) is required.");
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
        "A fluid is built from parts: three lists, source (emitters; gas pours density, temperature and fuel, liquid shoots particles; at most 16), "
        "force (forces acting on the flow; at most 8) and collider (obstacles, shapes the fluid cannot enter; at most 8). "
        "Add parts with fluid_add_operator (type is the label of the shape / force kind), and remove or reorder them with fluid_remove_operator / fluid_move_operator. "
        "The fields that take effect for each kind are operators.<source|force|collider>.fields.<kind> (other fields are also saved, but have no effect for that kind). "
        "source / force / collider in fields are catalogs taken with the default kinds (sphere / wind / sphere), and visible also refers to those kinds. "
        "motion.key of a part is an array of {time, offset} (at most 8, ascending by time) that moves the center of the part over time "
        "(motion.inherit_velocity adds the speed of the motion to the flow). "
        "The shape of a collider is sphere (size.x = radius) / box (size = half of each axis; no rotation) / plane (a surface through center whose normal is direction; "
        "everything on the opposite side of the normal is solid, which makes walls and sloped floors) / capsule (a line segment through center along direction, thickened; "
        "size.x = radius, size.y = half the length of the core, with hemispherical ends; arms, legs, sticks, pipes) / cylinder (a column with flat ends, same size). "
        "A moving collider (motion.key) pushes the fluid aside. "
        "friction is the slowdown when a liquid slides along the surface, and start_time / duration limit the time it exists. "
        "The floor is not a collider; as before it is held separately by gas.floor / liquid.floor. "
        "The source shape \"texture\" emits in the shape of an image (text, logos, magic circles): it puts a texture on a plate whose normal is direction "
        "(an image path relative to projectRoot, e.g. \"Assets/Textures/Logo.png\") and pours more strongly where the image is white and opaque (luminance x alpha). "
        "size.x / size.y are the half width / half height of the plate, and size.z is half the thickness. If the image is not found the write still succeeds and it is listed in warnings of the response."
        "The source shape \"capsule\" is a line segment along direction, thickened (size.x = radius, size.y = half the length of the core; hemispherical ends. "
        "smoke from arms, legs and sticks), and \"cylinder\" is a column with flat ends (smoke rising in a column from a chimney or vent; cone spreads out and ring forms a ring). "
        "fields of fluid_set has the same shape as recipe of fluid_get (partial specification is allowed; omitted keys keep their existing values). "
        "Nesting can be written either as {\"gas\":{\"buoyancy\":2}} or as \"gas.buoyancy\". "
        "If you pass an object array as a whole, the element count becomes its length (anything over the limit is truncated and reported in clamped), "
        "and for a single element use \"source.0.density\". "
        "An enum is either the numeric index or the label string (case-insensitive; e.g. \"source.0.shape\": \"cone\" / \"force.0.type\": \"vortex\" / "
        "\"collider.0.shape\": \"plane\"), "
        "and the bake mode is \"bake.mode\": \"2d\" | \"3d\". "
        "To change the color per emitter, set render.use_albedo_ramp=true, line up colors in render.albedo_ramp (a fixed 4-point array of "
        "{color: linear RGB, position: ascending 0 to 1}), and choose which color each source uses with its color_key (0 to 1) "
        "(e.g. \"source.1.color_key\": 1). For gas the color is carried by the smoke, and when smoke from several emitters mixes, the colors mix too. "
        "Liquid keeps the color of the emitter that shot each particle (water and blood can be baked separately into one sheet). "
        "If use_albedo_ramp is false, color_key has no effect and the single color smoke_color / liquid_color is used. "
        "Even in 3d, loops (output.loop) and distortion (render.shading=\"distortion\") can be baked, and all presets can be baked in 3d. "
        "bake.solver is one of three: \"auto\" (default; solves on the GPU and falls back to the CPU if unavailable) / \"gpu\" (fails instead of falling back; "
        "when you always want the same picture from the same .fluid) / \"cpu\" (always CPU, up to 96^3). "
        "Which one solved it appears in solverUsed of fluid_job_status. "
        "Bake and preview solve through the same path, so frame of fluid_preview and the frames of fluid_bake are the same picture. "
        "Whether the picture changed can be judged by whether the fingerprint (16 digits) matches.")));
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
        return OpResult::Err("FLUID_JOB_NOT_FOUND", "Job not found: " + std::to_string(id)
                            + " (only the last 32 finished jobs are kept)");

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
        if (util::file_io::ReadBinary(util::path_util::FromUtf8(status->previewPngPath), bytes)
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
/// @note 引数は省略可で宣言してある。欠落・型違いの符号と文言は Operator の exec が返すので、ここでは検証しない。
bool ReadFluidArguments(const editor::EditorContext&, const EditorOperator& op, const JsonValue& payload,
                        OpArgs& args, OpResult&)
{
    CopyDeclaredArguments(op, payload, args);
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
