/// @file    TerrainPaintAssetOperators.cpp
/// @brief   専用 Paint 素材の作成・更新と検証付きファイル Undo。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#include "Tools/TerrainPaintEditing.hpp"
#include "Tools/TerrainInstancePaint.hpp"
#include "Tools/TerrainTool.hpp"
#include "Panels/Authoring/MapToolCommon.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <filesystem>
#include <bit>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

struct PlacementField {
    const char* name; ///< フィールド名。
    float asset::TerrainPaintPlacement::* value; ///< TerrainPaintPlacement の対応するメンバーへのポインター。
};
constexpr PlacementField PLACEMENT_FIELDS[]{
    {"spacing", &asset::TerrainPaintPlacement::spacing}, {"density", &asset::TerrainPaintPlacement::density},
    {"minScale", &asset::TerrainPaintPlacement::minScale}, {"maxScale", &asset::TerrainPaintPlacement::maxScale},
    {"minYaw", &asset::TerrainPaintPlacement::minYaw}, {"maxYaw", &asset::TerrainPaintPlacement::maxYaw},
    {"minSlope", &asset::TerrainPaintPlacement::minSlope}, {"maxSlope", &asset::TerrainPaintPlacement::maxSlope},
    {"downslopeJitter", &asset::TerrainPaintPlacement::downslopeJitter}, {"embedDepth", &asset::TerrainPaintPlacement::embedDepth},
    {"waterClearance", &asset::TerrainPaintPlacement::waterClearance}, {"pathClearance", &asset::TerrainPaintPlacement::pathClearance}};
constexpr const char* CATEGORIES[]{"grass", "tree", "rock", "other"};

OpParam Parameter(const char* name, OpParamType type, OpValue value = {})
{
    OpParam result;
    result.name = name;
    result.type = type;
    result.required = std::holds_alternative<std::monostate>(value);
    result.defaultValue = std::move(value);
    return result;
}

/// @brief 整数でも小数でも渡せる数値を float で読む。
bool ReadNumber(const OpData& value, float& output)
{
    if (value.IsInt()) {
        output = static_cast<float>(value.AsInt64());
        return true;
    }
    return value.TryGetFloat(output);
}

/// @brief 部品の色の倍率を、線形 RGB の数値 3 つの配列から読む。
bool ReadTint(const OpData& value, math::Vector3& tint)
{
    if (!value.IsArray() || value.AsArray().size() != 3) {
        return false;
    }
    const auto& channels = value.AsArray();
    return ReadNumber(channels[0], tint.x) && ReadNumber(channels[1], tint.y) && ReadNumber(channels[2], tint.z);
}

bool ReadDefinition(const OpArgs& args, asset::TerrainPaintAsset& out)
{
    out.name = args.GetString("name");
    const auto category = args.GetString("category", "other");
    const auto match = std::find(std::begin(CATEGORIES), std::end(CATEGORIES), category);
    if (match == std::end(CATEGORIES)) {
        return false;
    }
    out.category = static_cast<asset::TerrainPaintCategory>(match - std::begin(CATEGORIES));
    // 部品配列と LOD ごとの高さを、定義が扱える件数に制限する。
    const auto* parts = args.GetData("parts");
    const auto* lods = args.GetData("lodHeights");
    if (!parts || !parts->IsArray() || parts->AsArray().empty() || parts->AsArray().size() > 64) {
        return false;
    }
    if (!lods || !lods->IsArray() || lods->AsArray().empty() || lods->AsArray().size() > 4) {
        return false;
    }


    std::vector<asset::InstanceMeshPart> meshParts;
    std::vector<float> heights;
    for (const auto& part : parts->AsArray()) {
        const auto* mesh = part.Find("mesh");
        const auto* material = part.Find("material");
        const auto* lod = part.Find("lod");
        if (!mesh || !mesh->IsString() || !material || !material->IsString()) {
            return false;
        }
        if (!lod || !lod->IsInt() || lod->AsInt64() < 0 || lod->AsInt64() > 3) {
            return false;
        }
        asset::InstanceMeshPart meshPart{mesh->AsString(), material->AsString(), static_cast<uint32_t>(lod->AsInt64())};
        if (const auto* tint = part.Find("tint"); tint && !ReadTint(*tint, meshPart.tint)) {
            return false;
        }
        meshParts.push_back(std::move(meshPart));
    }
    for (const auto& lod : lods->AsArray()) {
        float height = 0;
        if (!ReadNumber(lod, height)) {
            return false;
        }
        heights.push_back(height);
    }
    if (!out.definition.Replace(meshParts, heights, {})) {
        return false;
    }
    for (const auto& field : PLACEMENT_FIELDS) {
        out.placement.*field.value = args.GetFloat(field.name, out.placement.*field.value);
    }
    out.placement.alignToNormal = args.GetBool("alignToNormal");
    out.placement.alignDownslope = args.GetBool("alignDownslope");
    return asset::ValidateTerrainPaintAsset(out);
}

bool Store(const std::string& path, const asset::TerrainPaintAsset& value)
{
    if (!asset::SaveTerrainPaintAsset(path, value)) {
        return false;
    }
    (void)asset::AssetManager::ReloadPath(path);
    return true;
}

OpResult WriteAsset(OpContext& context, const OpArgs& args, bool create)
{
    const auto path = ToProjectAssetDiskPath(context.ctx.projectRoot, args.GetString("path"));
    const auto assets = util::path_util::ToUtf8(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(context.ctx.projectRoot)));
    if (path.empty() || !util::path_util::IsChildPathText(path, assets)
        || asset::ClassifyAssetPath(path) != asset::AssetKind::TerrainPaint) {
        return OpResult::Err("BAD_PATH", "Specify a .terrainpaint save location inside the project Assets.");
    }
    std::error_code error;
    const bool exists = std::filesystem::exists(util::path_util::FromUtf8(path), error);
    if (error || exists == create) {
        return OpResult::Err("BAD_PATH", create ? "An asset with the same name already exists. Specify a different save name." : "There is no asset to edit.");
    }
    asset::TerrainPaintAsset after;
    if (!ReadDefinition(args, after)) {
        return OpResult::Err("BAD_ARG", "The model, material, LOD or placement rule is invalid.");
    }
    asset::TerrainPaintAsset before;
    if (!create && !asset::LoadTerrainPaintAsset(path, before)) {
        return OpResult::Err("READ_FAILED", "Cannot load the original asset.");
    }
    if (!create && args.GetString("expected") != TerrainPaintAssetFingerprint(before)) {
        return OpResult::Err("CONFLICT", "The asset was changed by another operation. Reload it.");
    }
    if (!create && asset::TerrainPaintAssetsEqual(before, after)) {
        auto result = OpResult::Ok();
        result.noChange = true;
        return result;
    }
    if (!Store(path, after)) {
        return OpResult::Err("WRITE_FAILED", "Could not save the asset.");
    }
    const auto guid = asset::AssetDatabase::GuidFromPath(path);
    if (guid.empty()) {
        return OpResult::Err("META_FAILED", "Could not issue the .meta: " + path);
    }
    context.ctx.requests.Post(request::RefreshAssetBrowser{});
    AssetSearch::SetProjectRoot(context.ctx.projectRoot);
    AssetSearch::Rebuild();
    auto result = OpResult::Ok();
    result.data = OpData::MakeObject();
    result.data.Set("reference", OpData("guid:" + guid + "|" + NormalizeAssetPath(path)));
    result.message = create ? "Created the Paint asset." : "Saved the Paint asset.";
    if (!create) {
        const auto project = context.ctx.projectRoot;
        auto* owner = &context.ctx;
        const auto apply = [path, project, owner](const asset::TerrainPaintAsset& expected,
            const asset::TerrainPaintAsset& value, std::string& reason) {
            asset::TerrainPaintAsset current;
            if (owner->projectRoot != project || !asset::LoadTerrainPaintAsset(path, current)
                || !asset::TerrainPaintAssetsEqual(current, expected)) {
                reason = "The asset was changed by another operation.";
                return false;
            }
            if (!Store(path, value)) {
                reason = "Cannot save the asset.";
                return false;
            }
            reason.clear();
            return true;
        };
        result.command = std::make_unique<CheckedLambdaCommand>("Edit Terrain Paint Asset", [apply, before, after](std::string& reason) { return apply(before, after, reason); }, [apply, before, after](std::string& reason) { return apply(after, before, reason); });
    }
    return result;
}
} // namespace

OpArgs TerrainPaintAssetArguments(const std::string& path, const asset::TerrainPaintAsset& asset)
{
    OpArgs args;
    args.Set("path", path);
    args.Set("name", asset.name);
    args.Set("category", std::string(CATEGORIES[std::clamp(static_cast<int>(asset.category), 0, 3)]));
    auto parts = OpData::MakeArray(), lods = OpData::MakeArray();
    for (const auto& part : asset.definition.Parts()) {
        auto row = OpData::MakeObject();
        row.Set("mesh", OpData(part.meshPath));
        row.Set("material", OpData(part.materialPath));
        row.Set("lod", OpData(part.lod));
        if (part.tint != math::Vector3::ONE) {
            auto tint = OpData::MakeArray();
            tint.Push(OpData(part.tint.x));
            tint.Push(OpData(part.tint.y));
            tint.Push(OpData(part.tint.z));
            row.Set("tint", std::move(tint));
        }
        parts.Push(std::move(row));
    }
    for (float height : asset.definition.LodHeights()) {
        lods.Push(OpData(height));
    }
    args.Set("parts", std::move(parts));
    args.Set("lodHeights", std::move(lods));
    for (const auto& field : PLACEMENT_FIELDS) {
        args.Set(field.name, asset.placement.*field.value);
    }
    args.Set("alignToNormal", asset.placement.alignToNormal);
    args.Set("alignDownslope", asset.placement.alignDownslope);
    args.Set("expected", TerrainPaintAssetFingerprint(asset));
    return args;
}

std::string TerrainPaintAssetFingerprint(const asset::TerrainPaintAsset& asset)
{
    uint64_t hash = util::FNV1A_64_OFFSET_BASIS;
    const auto add = [&](uint64_t value) { hash = (hash ^ value) * util::FNV1A_64_PRIME; };
    const auto text = [&](const std::string& value) { add(value.size()); for (unsigned char character : value) add(character); };
    text(asset.name);
    add(static_cast<uint64_t>(asset.category));
    for (const auto& part : asset.definition.Parts()) {
        text(part.meshPath);
        text(part.materialPath);
        add(part.lod);
        for (float channel : {part.tint.x, part.tint.y, part.tint.z}) {
            add(std::bit_cast<uint32_t>(channel));
        }
    }
    for (float height : asset.definition.LodHeights()) {
        add(std::bit_cast<uint32_t>(height));
    }
    for (const auto& field : PLACEMENT_FIELDS) {
        add(std::bit_cast<uint32_t>(asset.placement.*field.value));
    }
    add(asset.placement.alignToNormal);
    add(asset.placement.alignDownslope);
    return std::to_string(hash);
}

void RegisterTerrainPaintAssetOperators(OperatorRegistry& registry)
{
    EditorOperator open;
    open.id = "terrain.paint_asset.new";
    open.label = "New Terrain Paint Asset";
    open.category = "Terrain";
    open.kind = OpKind::Action;
    open.params = {Parameter("directory", OpParamType::String, std::string{"Assets/Terrain/Paint"})};
    open.poll = [](const OpContext& ctx, const OpArgs&) { return ctx.ctx.terrainTool && (!ctx.ctx.playMode || ctx.ctx.playMode->IsInEditor()); };
    open.exec = [](OpContext& ctx, const OpArgs& args) {
        ctx.ctx.terrainTool->InstancePaint().OpenAssetCreation(args.GetString("directory", "Assets/Terrain/Paint"));
        if (ctx.ctx.mapEditingMode) {
            ActivateMapTool(ctx.ctx, EditorContext::MapTool::TerrainPaint);
        } else {
            ctx.ctx.showTerrainTool = true;
        }
        OpArgs panel;
        panel.Set("panel", std::string{"Scene"});
        (void)InvokeOperator(ctx.ctx, "panel.focus", panel);
        return OpResult::Ok();
    };
    registry.Register(std::move(open));
    for (bool create : {true, false}) {
        EditorOperator op;
        op.id = create ? "terrain.paint_asset.create" : "terrain.paint_asset.save";
        op.label = create ? "Create Terrain Paint Asset" : "Save Terrain Paint Asset";
        op.category = "Terrain";
        op.kind = create ? OpKind::Action : OpKind::Mutation;
        op.undoLabel = "Edit Terrain Paint Asset";
        op.params = {Parameter("path", OpParamType::String), Parameter("name", OpParamType::String),
            Parameter("category", OpParamType::String, std::string{"other"}), Parameter("parts", OpParamType::Data), Parameter("lodHeights", OpParamType::Data)};
        op.params[2].enumValues = {"grass", "tree", "rock", "other"};
        auto expected = Parameter("expected", OpParamType::String, std::string{});
        expected.required = !create;
        expected.desc = "Fingerprint of the asset when editing started. Not needed when creating.";
        op.params.push_back(std::move(expected));
        const asset::TerrainPaintPlacement defaults;
        for (const auto& field : PLACEMENT_FIELDS) {
            op.params.push_back(Parameter(field.name, OpParamType::Float, defaults.*field.value));
        }
        op.params.push_back(Parameter("alignToNormal", OpParamType::Bool, false));
        op.params.push_back(Parameter("alignDownslope", OpParamType::Bool, false));
        op.poll = [](const OpContext& ctx, const OpArgs&) {
            return !ctx.ctx.projectRoot.empty() && (!ctx.ctx.playMode || ctx.ctx.playMode->IsInEditor());
        };
        op.exec = [create](OpContext& ctx, const OpArgs& args) { return WriteAsset(ctx, args, create); };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
