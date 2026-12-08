/// @file    TerrainRecipeOperators.cpp
/// @brief   Terrain レシピ (TOML) の検証・層の再割り当て・保存と、自然地形 Operator の登録。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "TerrainOperatorsInternal.hpp"

#include <Editor/Op/OperatorGroups.hpp>
#include "TerrainBrushOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Inspector/Authoring/TerrainWaterDefaults.hpp>
#include <Tools/TerrainAssetFiles.hpp>
#include <Tools/TerrainAuthoring.hpp>
#include <Tools/TerrainBrush.hpp>
#include <Tools/TerrainHistory.hpp>
#include <Tools/TerrainPaintClearance.hpp>
#include <Tools/TerrainSnapshotCommand.hpp>
#include <Tools/WorldAuthoring.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Waterfall/Waterfall.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Geometry/MeshBuilder.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace fbzz::editor {

using namespace terrain_ops;

namespace {

template<class Container>
bool WriteTerrainRecipeValue(Container& target, std::string_view key, const OpData& source, int depth)
{
    if (depth > 5) {
        return false;
    }
    const auto add = [&]<class T>(T&& value) {
        if constexpr (std::is_same_v<Container, toml::table>) {
            target.insert(key, std::forward<T>(value));
        } else {
            target.push_back(std::forward<T>(value));
        }
        return true;
    };
    switch (source.GetType()) {
    case OpData::Type::Bool:
        return add(source.AsBool());
    case OpData::Type::Int:
        return add(source.AsInt64());
    case OpData::Type::Float:
        return std::isfinite(source.AsDouble()) && add(source.AsDouble());
    case OpData::Type::String:
        return source.AsString().size() < 512 && add(source.AsString());
    case OpData::Type::Array: {
        toml::array values;
        for (const auto& value : source.AsArray()) if (!WriteTerrainRecipeValue(values, {}, value, depth + 1)) return false;
        return add(std::move(values));
    }
    case OpData::Type::Object: {
        toml::table values;
        for (const auto& [name, value] : source.AsObject()) if (!WriteTerrainRecipeValue(values, name, value, depth + 1)) return false;
        return add(std::move(values));
    }
    default:
        return false;
    }
}

bool ReadTerrainRecipeValue(const toml::node& source, OpData& output, int depth)
{
    if (depth > 5) {
        return false;
    }
    if (const auto* table = source.as_table()) {
        output = OpData::MakeObject();
        for (const auto& [key, field] : *table) {
            OpData value;
            if (!ReadTerrainRecipeValue(field, value, depth + 1)) {
                return false;
            }
            output.Set(std::string(key.str()), std::move(value));
        }
    } else if (const auto* array = source.as_array()) {
        output = OpData::MakeArray();
        for (const auto& field : *array) {
            OpData value;
            if (!ReadTerrainRecipeValue(field, value, depth + 1)) {
                return false;
            }
            output.Push(std::move(value));
        }
    } else if (const auto* flag = source.as_boolean()) {
        output = flag->get();
    } else if (const auto* integer = source.as_integer()) {
        output = integer->get();
    } else if (const auto* number = source.as_floating_point(); number && std::isfinite(number->get())) {
        output = number->get();
    } else if (const auto* string = source.as_string(); string && string->get().size() < 512) {
        output = string->get();
    } else {
        return false;
    }
    return true;
}

bool RecipeLayerIndex(const OpData& value)
{
    int layer = -1;
    return value.TryGetInt32(layer) && layer >= -1 && layer < scene::TERRAIN_MAX_LAYERS;
}

/// @brief レシピのグループ名と、そのグループの引数を宣言している Operator の対応。
/// @note 引数の型・範囲・列挙は Operator の宣言 (OpParam) が正本。レシピの検証はそれを引くだけで、同じ規則をここへ書き写さない。
struct TerrainRecipeGroup {
    std::string_view group;      ///< レシピの中でのグループ名。
    const char*      operatorId; ///< そのグループの引数を宣言している Operator の ID。
};

constexpr TerrainRecipeGroup TERRAIN_RECIPE_GROUPS[] = {
    {"flow", "terrain.flow.network.preview"},
    {"materials", "terrain.maps.bake_materials"},
    {"habitat", "terrain.maps.preview"},
};

/// @brief レシピへ含めてはならないキー。対象の地形・保存先・期待値は読み込む側の環境で決まる。
constexpr std::string_view TERRAIN_RECIPE_FORBIDDEN_KEYS[] = {
    "node", "terrainTiles", "flowCenter", "expected", "path",
};

/// @brief グループをまたいで同じ値でなければならないキー。1 回の解析結果を共有するため。
constexpr std::string_view TERRAIN_RECIPE_SHARED_KEYS[] = {
    "includeNeighbors", "flowSize", "resolution", "radius", "flowFullArea",
};

/// @brief 保護レイヤー・マテリアルルールの数の上限。
constexpr std::size_t TERRAIN_RECIPE_MAX_RULES = 8;

/// @brief 材質ルールの重みの上限。
constexpr float TERRAIN_RECIPE_MAX_RULE_WEIGHT = 16.0f;

using TerrainRecipeSharedValues = std::map<std::string, double, std::less<>>;

const EditorOperator* FindTerrainRecipeOperator(const OperatorRegistry& registry, std::string_view group)
{
    for (const TerrainRecipeGroup& entry : TERRAIN_RECIPE_GROUPS) {
        if (entry.group == group) {
            return registry.Find(entry.operatorId);
        }
    }
    return nullptr;
}

bool IsTerrainRecipeKeyForbidden(std::string_view key)
{
    return std::find(std::begin(TERRAIN_RECIPE_FORBIDDEN_KEYS), std::end(TERRAIN_RECIPE_FORBIDDEN_KEYS), key)
        != std::end(TERRAIN_RECIPE_FORBIDDEN_KEYS);
}

/// @brief layerMaterials が、レイヤー数の上限以下の文字列配列か。
bool ValidateTerrainRecipeLayerMaterials(const OpData& values)
{
    if (!values.IsArray() || values.AsArray().size() > scene::TERRAIN_MAX_LAYERS) {
        return false;
    }
    for (const OpData& reference : values.AsArray()) {
        if (!reference.IsString()) {
            return false;
        }
    }
    return true;
}

/// @brief Operator の宣言だけでは表せない、レシピ固有の値の規則。
/// @param[in] key 引数名。
/// @param[in] param key の宣言。
/// @param[in] value 型の検査を通った値。
bool IsTerrainRecipeValueAllowed(std::string_view key, const OpParam& param, const OpData& value)
{
    if (param.type == OpParamType::Int) {
        if (key.ends_with("Layer") && !RecipeLayerIndex(value)) {
            return false;
        }
        return key != "patchSeed" || value.AsInt() >= 0;
    }
    if (param.type == OpParamType::String) {
        return key != "channel" || value.AsString() == "Density";
    }
    return true;
}

/// @brief 共有キーの値を記録し、別のグループが先に記録した値と食い違えば false を返す。
bool RecordTerrainRecipeSharedValue(std::string_view key, const OpData& value, TerrainRecipeSharedValues& shared)
{
    const bool isShared = std::find(std::begin(TERRAIN_RECIPE_SHARED_KEYS), std::end(TERRAIN_RECIPE_SHARED_KEYS), key)
        != std::end(TERRAIN_RECIPE_SHARED_KEYS);
    if (!isShared) {
        return true;
    }
    double number = value.AsDouble();
    if (value.IsBool()) {
        number = static_cast<double>(value.AsBool());
    } else if (value.IsInt()) {
        number = static_cast<double>(value.AsInt64());
    }
    const auto [entry, inserted] = shared.try_emplace(std::string(key), number);
    return inserted || entry->second == number;
}

/// @brief materials グループのルールと保護レイヤーが、実行時に読める範囲か。
/// @param[in] args グループの引数 (型の検査済み)。
/// @param[in] values レシピの materials 部分。
bool ValidateTerrainRecipeMaterials(const OpArgs& args, const OpData& values)
{
    const auto* rules = args.GetData("rules");
    if (rules && (!rules->IsArray() || !rules->AsArray().empty())) {
        TerrainMaterialBakeSettings settings;
        if (!ReadMaterialRules(args, settings)) {
            return false;
        }
        for (const auto& rule : settings.rules) {
            if (rule.layer < 0 || rule.layer >= scene::TERRAIN_MAX_LAYERS
                || rule.weight < 0.0f || rule.weight > TERRAIN_RECIPE_MAX_RULE_WEIGHT) {
                return false;
            }
            for (float preference : rule.preferences) {
                if (!std::isfinite(preference) || std::abs(preference) > 1.0f) {
                    return false;
                }
            }
        }
    }
    const auto* layers = values.Find("protectedLayers");
    if (layers == nullptr) {
        return true;
    }
    if (!layers->IsArray() || layers->AsArray().size() > TERRAIN_RECIPE_MAX_RULES) {
        return false;
    }
    for (const auto& layer : layers->AsArray()) {
        if (!RecipeLayerIndex(layer) || layer.AsInt() < 0) {
            return false;
        }
    }
    return true;
}

/// @brief レシピの 1 グループを、対応する Operator の引数宣言に照らして検証する。
/// @param[in] spec このグループの引数を宣言している Operator。
/// @param[in] group グループ名。
/// @param[in] values レシピの当該グループ (キー → 値のオブジェクト)。
/// @param[in,out] shared グループをまたいで一致が要るキーの値。
bool ValidateTerrainRecipeGroup(const EditorOperator& spec, std::string_view group, const OpData& values,
                                TerrainRecipeSharedValues& shared)
{
    if (!values.IsObject()) {
        return false;
    }
    const bool acceptsData = group == "materials";
    OpArgs args;
    for (const auto& [key, value] : values.AsObject()) {
        if (IsTerrainRecipeKeyForbidden(key)) {
            return false;
        }
        // 宣言に無いキー・型の合わない値は、Operator 呼び出しと同じ型検査 (ReadOpArg) で弾く。
        const OpParam* param = FindOpParam(spec, key);
        if (param == nullptr) {
            return false;
        }
        const bool isData = param->type == OpParamType::Data;
        const bool isScalar = param->type == OpParamType::Bool || param->type == OpParamType::Int
            || param->type == OpParamType::Float || param->type == OpParamType::String;
        if (!isScalar && !(isData && acceptsData)) {
            return false;
        }
        std::string error;
        if (!ReadOpArg(*param, value, args, error)) {
            return false;
        }
        if (!IsTerrainRecipeValueAllowed(key, *param, value)) {
            return false;
        }
        if (!RecordTerrainRecipeSharedValue(key, value, shared)) {
            return false;
        }
    }

    // 範囲・列挙は Operator の宣言を検問する ValidateArgs に任せる。必須引数 (対象の node など) は
    // 読み込み時に文脈から補われるので、レシピに無くてよい。
    if (!ValidateArgs(spec, args, false).ok) {
        return false;
    }
    return group != "materials" || ValidateTerrainRecipeMaterials(args, values);
}

bool ValidateTerrainRecipe(const OperatorRegistry& registry, const OpData& recipe)
{
    if (!recipe.IsObject() || recipe.AsObject().empty()) {
        return false;
    }
    TerrainRecipeSharedValues shared;
    for (const auto& [group, values] : recipe.AsObject()) {
        if (group == "layerMaterials") {
            if (!ValidateTerrainRecipeLayerMaterials(values)) {
                return false;
            }
            continue;
        }
        const EditorOperator* spec = FindTerrainRecipeOperator(registry, group);
        if (spec == nullptr || !ValidateTerrainRecipeGroup(*spec, group, values, shared)) {
            return false;
        }
    }
    return recipe.Find("flow") || recipe.Find("materials") || recipe.Find("habitat");
}

bool RemapTerrainRecipeLayers(OpData& recipe, const scene::TerrainComponent& terrain)
{
    const auto* references = recipe.Find("layerMaterials");
    const auto map = [&](int original, int& layer) {
        layer = original;
        if (original < 0) {
            return true;
        }
        if (!references) {
            return original < terrain.LayerCount();
        }
        if (original >= static_cast<int>(references->AsArray().size())) {
            return false;
        }
        const auto& reference = references->AsArray()[original].AsString();
        if (reference.empty()) {
            return original < terrain.LayerCount() && terrain.layerMaterials[original].empty();
        }
        const auto guid = asset::AssetDatabase::GuidFromRef(reference);
        const auto found = std::find_if(terrain.layerMaterials.begin(), terrain.layerMaterials.end(), [&](const auto& current) {
            return current == reference || (!guid.empty() && asset::AssetDatabase::GuidFromRef(current) == guid);
        });
        if (found == terrain.layerMaterials.end()) {
            return false;
        }
        layer = static_cast<int>(found - terrain.layerMaterials.begin());
        return true;
    };
    for (const auto* group : {"flow", "materials", "habitat"}) {
        const auto* stored = recipe.Find(group);
        if (!stored) {
            continue;
        }
        auto values = *stored;
        for (const auto* key : {"rockLayer", "gravelLayer", "protectedLayer", "pathLayer"}) {
            if (const auto* old = values.Find(key)) {
                int layer = -1;
                if (!map(old->AsInt(), layer)) {
                    return false;
                }
                values.Set(key, layer);
            }
        }
        if (const auto* rules = values.Find("rules")) {
            auto mapped = OpData::MakeArray();
            for (auto rule : rules->AsArray()) {
                int layer = -1;
                if (!map(rule.Find("layer")->AsInt(), layer)) {
                    return false;
                }
                rule.Set("layer", layer);
                mapped.Push(std::move(rule));
            }
            values.Set("rules", std::move(mapped));
        }
        if (const auto* layers = values.Find("protectedLayers")) {
            auto mapped = OpData::MakeArray();
            for (const auto& old : layers->AsArray()) {
                int layer = -1;
                if (!map(old.AsInt(), layer)) {
                    return false;
                }
                if (std::none_of(mapped.AsArray().begin(), mapped.AsArray().end(), [&](const auto& value) { return value.AsInt() == layer; })) {
                    mapped.Push(layer);
                }
            }
            values.Set("protectedLayers", std::move(mapped));
        }
        // layerMaterials は保存時にセクションのキーの後ろへ置かれ、ここでの Set は既存のキーだけを置き換える。
        recipe.Set(group, std::move(values));
    }
    if (references) {
        auto current = OpData::MakeArray();
        for (const auto& reference : terrain.layerMaterials) {
            current.Push(reference);
        }
        recipe.Set("layerMaterials", std::move(current));
    }
    return true;
}

OpResult RunTerrainRecipe(OpContext& context, const OpArgs& args, bool save)
{
    auto requested = args.GetString("path");
    if (!save && asset::AssetDatabase::IsGuidRef(requested)) {
        requested = asset::AssetManager::ResolveAssetPath(requested);
    }
    const auto file = TerrainAuthoringAssetPath(context.ctx, requested, ".terrainrecipe.toml", true);
    if (file.empty()) {
        return OpResult::Err("BAD_PATH", "Choose an Assets path ending in .terrainrecipe.toml.");
    }
    const auto path = util::path_util::ToUtf8(file);
    const auto node = args.GetString("node");
    const auto* owner = !node.empty() ? ResolveTerrainNode(context, node) : nullptr;
    const auto* terrain = owner ? owner->GetScene()->GetComponent<scene::TerrainComponent>(owner->GetID()) : nullptr;
    if (!node.empty() && !terrain) {
        return OpResult::Err("NO_TERRAIN", "The recipe target has no Terrain component.");
    }
    constexpr std::uintmax_t MAX_BYTES = 128 * 1024;
    OpData recipe;
    if (save) {
        const auto* input = args.GetData("recipe");
        if (!input || !input->IsObject()) {
            return OpResult::Err("BAD_RECIPE", "Supply a recipe object.");
        }
        recipe = *input;
        if (terrain) {
            auto references = OpData::MakeArray();
            for (const auto& reference : terrain->layerMaterials) {
                references.Push(reference);
            }
            recipe.Set("layerMaterials", std::move(references));
        }
    } else {
        std::string content;
        std::error_code error;
        const auto size = std::filesystem::file_size(file, error);
        if (error || size > MAX_BYTES || !util::file_io::ReadText(path, content)) {
            return OpResult::Err("READ_FAILED", "Could not read the recipe.");
        }
        const auto parsed = toml::parse(content, path);
        if (!parsed || parsed["format"].value<std::string>() != "fbzz.terrainrecipe" || parsed["version"].value<int>() != 1
            || !parsed["recipe"].node() || !ReadTerrainRecipeValue(*parsed["recipe"].node(), recipe, 0)) {
            return OpResult::Err("BAD_RECIPE", "Unsupported or malformed terrain recipe.");
        }
    }
    if (!context.ctx.operators || !ValidateTerrainRecipe(*context.ctx.operators, recipe)) {
        return OpResult::Err("BAD_RECIPE", "The recipe contains an unsupported or invalid operator argument.");
    }
    if (terrain && !RemapTerrainRecipeLayers(recipe, *terrain)) {
        return OpResult::Err("RECIPE_LAYER_MISSING", "Assign the recipe's materials to the selected terrain before loading it.");
    }
    if (save) {
        toml::table table{{"format", "fbzz.terrainrecipe"}, {"version", 1}};
        if (!WriteTerrainRecipeValue(table, "recipe", recipe, 0)) {
            return OpResult::Err("BAD_RECIPE", "A recipe value cannot be saved.");
        }
        std::ostringstream output;
        output << table;
        const auto content = output.str();
        if (content.size() > MAX_BYTES || !util::file_io::WriteTextAtomic(path, content)) {
            return OpResult::Err("WRITE_FAILED", "Could not save the terrain recipe.");
        }
        context.ctx.requests.Post(request::RefreshAssetBrowser{});
        if (asset::AssetDatabase::GuidFromPath(path).empty()) {
            return OpResult::Err("META_FAILED", "Recipe saved but its asset metadata could not be created: " + path);
        }
    }
    auto data = OpData::MakeObject();
    data.Set("path", NormalizeAssetPath(path));
    data.Set("recipe", std::move(recipe));
    auto result = OpResult::Data(std::move(data));
    result.message = save ? "Terrain recipe saved" : "Terrain recipe loaded";
    return result;
}

} // namespace

namespace terrain_ops {

void RegisterNaturalTerrainOperators(OperatorRegistry& registry)
{
    auto materials = TerrainMutation("terrain.maps.bake_materials", "Bake Terrain Material Rules");
    materials.desc = "Blend multiple shape-based material rules in one operation with painted-area protection.";
    AddTerrainFlowParameters(materials, 0.0f);
    AddTerrainMapSamplingParameters(materials);
    materials.params.push_back(TerrainParameter("rules", OpParamType::Data, "1–8 rules: {layer, weight?, preferences?: [Height, Slope, Cavity, Flow, Roughness]}"));
    materials.params.push_back(TerrainParameter("protectedLayers", OpParamType::Data, "Existing layers to protect by combined weight", OpData{}));
    materials.params.push_back(TerrainParameter("protectionMask", OpParamType::String, "Optional linear image; white protects painted weights", std::string{}));
    AddRuleRange(materials, "strength", "Material blend strength", 1.0f, 0.0f, 1.0f);
    AddRuleRange(materials, "protectedThreshold", "Combined existing layer weight that prevents editing", 0.35f, 0.001f, 1.0f);
    materials.exec = RunTerrainMaterialBake;
    registry.Register(std::move(materials));

    auto carve = TerrainMutation("terrain.flow.carve", "Carve Terrain Flow Channels");
    carve.desc = "Carve the selected terrain's drainage channels, including tributaries and bank deposition.";
    AddTerrainFlowParameters(carve, 512.0f);
    AddRuleRange(carve, "minArea", "Minimum upstream area in square metres", 6000.0f, 1.0f, 1.0e12f);
    AddRuleRange(carve, "depthScale", "Channel depth multiplier", 0.65f, 0.01f, 4.0f);
    AddRuleRange(carve, "bankWidth", "Bank width in metres", 8.0f, 0.0f, 512.0f);
    AddRuleRange(carve, "maxCut", "Maximum allowed excavation in metres", 12.0f, 0.01f, 1000.0f);
    AddRuleRange(carve, "gentleGrade", "Maximum rise/run ratio for gentle banks", 0.08f, 0.0f, 1.0f);
    AddRuleRange(carve, "depositHeight", "Maximum addition on gentle, dry banks in metres", 0.0f, 0.0f, 10.0f);
    carve.params.push_back(TerrainParameter("rockLayer", OpParamType::Int, "Steep bank material layer, or -1", -1));
    carve.params.push_back(TerrainParameter("gravelLayer", OpParamType::Int, "Gentle bank material layer, or -1", -1));
    carve.params.push_back(TerrainParameter("protectedLayer", OpParamType::Int, "Road or authored layer to protect, or -1", -1));
    auto preview = carve;
    preview.id = "terrain.flow.carve.preview";
    preview.label = "Preview Terrain Flow Channels";
    preview.kind = OpKind::Query;
    preview.undoLabel.clear();
    preview.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainFlowCarve(context, args, true); };
    registry.Register(std::move(preview));
    auto network = carve;
    network.id = "terrain.flow.network.apply";
    network.label = "Apply Terrain Flow Network";
    network.undoLabel = "Build Terrain Flow Network";
    network.desc = "Apply matching channel beds and Spline Rivers across the selected terrain tiles.";
    network.params.push_back(TerrainParameter("waterMaterial", OpParamType::String, "Optional river material asset reference", std::string{}));
    network.params.push_back(TerrainParameter("buildWaterfalls", OpParamType::Bool, "Generate waterfalls below a Spline Lake outlet and a supported cliff", false));
    AddRuleRange(network, "waterfallMinDrop", "Minimum waterfall drop in metres", DEFAULT_WATERFALL_DROP, 0.5f, 1000.0f);
    AddRuleRange(network, "waterfallMinGrade", "Minimum waterfall grade (drop/run)", DEFAULT_WATERFALL_GRADE, 0.25f, 10.0f);
    auto networkPreview = network;
    networkPreview.id = "terrain.flow.network.preview";
    networkPreview.label = "Preview Terrain Flow Network";
    networkPreview.kind = OpKind::Query;
    networkPreview.undoLabel.clear();
    networkPreview.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainFlowNetwork(context, args, true); };
    registry.Register(std::move(networkPreview));
    network.params.push_back(TerrainParameter("expected", OpParamType::String, "Fresh expected token from terrain.flow.network.preview"));
    network.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainFlowNetwork(context, args, false); };
    registry.Register(std::move(network));
    carve.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainFlowCarve(context, args, false); };
    registry.Register(std::move(carve));
    for (const bool save : {true, false}) {
        EditorOperator recipe;
        recipe.id = save ? "terrain.recipe.save" : "terrain.recipe.load";
        recipe.label = save ? "Save Terrain Recipe" : "Load Terrain Recipe";
        recipe.category = "Terrain";
        recipe.desc = "Store or read portable flow, materials and habitat operator arguments.";
        recipe.kind = save ? OpKind::Action : OpKind::Query;
        recipe.params = {TerrainParameter("path", OpParamType::String, "Project Assets path ending in .terrainrecipe.toml"),
            TerrainParameter("node", OpParamType::NodeId, "Optional terrain for material reference mapping", std::string{})};
        if (save) {
            recipe.params.push_back(TerrainParameter("recipe", OpParamType::Data, "Object containing flow, materials and habitat operator settings"));
        }
        recipe.poll = [](const OpContext& context, const OpArgs&) { return !context.ctx.projectRoot.empty(); };
        recipe.exec = [save](OpContext& context, const OpArgs& args) { return RunTerrainRecipe(context, args, save); };
        registry.Register(std::move(recipe));
    }
}

} // namespace terrain_ops

} // namespace fbzz::editor
