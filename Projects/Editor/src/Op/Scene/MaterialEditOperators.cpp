/// @file    MaterialEditOperators.cpp
/// @brief   GameObject のマテリアル割り当て・パラメーター上書きと、.mat のシェーダー差し替えの Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの material.assign / material.override / material.asset.setShader が持っていた編集の実体をここへ寄せた。
/// @note どれも適用前の command を返す (deferredApply)。パラメーター上書きは Shader 反射の検証を exec で済ませてから command を返す。
/// @see Docs/design/editor-operator-model.md
#include "SceneEditInternal.hpp"

#include "Op/Asset/ProjectFileResolve.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Material/MaterialAuthoringEditing.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

using scene::GameObject;
using scene_edit::DirtyNotifier;
using scene_edit::NodeNotFound;
using scene_edit::NoScene;
using scene_edit::Param;

/// @brief value 配列の要素数の上限。
constexpr std::size_t MAX_OVERRIDE_ELEMENTS = 16384;

/// @brief projectRoot 配下の .mat を解決する。
/// @return 解決でき、通常ファイルの .mat なら true。
bool ResolveMaterialFile(const EditorContext& ctx, const std::string& requested, std::filesystem::path& file, std::string& relative)
{
    return ResolveProjectFile(ctx, requested, file, relative)
        && asset::ClassifyAssetExtension(util::path_util::ToUtf8(file.extension())) == asset::AssetKind::Material
        && std::filesystem::is_regular_file(file);
}

void RegisterMaterialAssign(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("material.assign", "Assign Material", "Material",
        "Assigns a .mat to slot 0 of a GameObject. Adds a MaterialComponent if there is none.", "Assign Material");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("path", OpParamType::String, "Path of the .mat to assign (relative to projectRoot)", true),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        std::filesystem::path materialFile;
        std::string materialPath;
        if (!ResolveMaterialFile(c.ctx, args.GetString("path"), materialFile, materialPath)) {
            return OpResult::Err("MATERIAL_NOT_FOUND", "Specify a .mat under projectRoot");
        }

        scene::MaterialComponent* existing = go->GetComponent<scene::MaterialComponent>();
        const bool wasPresent = existing != nullptr;
        const std::string oldPath = existing != nullptr ? existing->GetMaterialPath() : std::string{};
        const auto markDirty = DirtyNotifier(c.ctx);
        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Assign Material"),
            [context = &c.ctx, scene, id, materialPath, markDirty]() {
                GameObject* target = scene->FindByGuid(id);
                if (target == nullptr) {
                    return;
                }
                scene::MaterialComponent* material = target->GetComponent<scene::MaterialComponent>();
                if (material == nullptr) {
                    material = &target->AddComponent<scene::MaterialComponent>(scene::MaterialComponent{});
                }
                const auto result = material_edit_detail::AssignSlotReference(
                    material_edit_detail::SlotTarget(*context, *target, 0), materialPath);
                if (result == asset::detail::MaterialAuthoringCommitResult::COMMITTED) {
                    markDirty();
                }
            },
            [context = &c.ctx, scene, id, wasPresent, oldPath, markDirty]() {
                GameObject* target = scene->FindByGuid(id);
                if (target == nullptr) {
                    return;
                }
                if (!wasPresent) {
                    target->RemoveComponent<scene::MaterialComponent>();
                } else if (auto* material = target->GetComponent<scene::MaterialComponent>()) {
                    (void)material_edit_detail::AssignSlotReference(
                        material_edit_detail::SlotTarget(*context, *target, 0), oldPath);
                }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

/// @brief OpData の数値 (整数・小数) を double で読む。
/// @return 数値でなければ false。
bool ReadNumber(const OpData& value, double& out)
{
    if (value.IsInt()) {
        out = static_cast<double>(value.AsInt64());
        return true;
    }
    if (value.IsFloat()) {
        out = value.AsDouble();
        return true;
    }
    return false;
}

void RegisterMaterialSetOverride(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("material.set_override", "Set Material Parameter Override", "Material",
        "Overrides a shader parameter of the GameObject's material. The name, type, element count and value range are validated through Shader reflection.",
        "Override Material Parameter");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("parameter", OpParamType::String, "Shader variable name (check with shader.inspect)", true),
        Param("value", OpParamType::Data, "Numeric array of 1 to 16384 elements (required; BAD_ARG if missing)", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        EditorContext& ctx = c.ctx;
        scene::Scene* scene = ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        const std::string parameter = args.GetString("parameter");
        const OpData* value = args.GetData("value");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        auto* material = go->GetComponent<scene::MaterialComponent>();
        if (material == nullptr) {
            return OpResult::Err("NOT_PRESENT", "MaterialComponent is not attached");
        }
        if (parameter.empty() || value == nullptr || !value->IsArray() || value->AsArray().empty()
            || value->AsArray().size() > MAX_OVERRIDE_ELEMENTS) {
            return OpResult::Err("BAD_ARG", "parameter and a value of 1 to 16384 elements are required");
        }
        std::vector<double> newValue;
        for (const OpData& element : value->AsArray()) {
            double number = 0.0;
            if (!ReadNumber(element, number)) {
                return OpResult::Err("BAD_ARG", "value must be a numeric array");
            }
            newValue.push_back(number);
        }

        // 以降は Shader 反射で検証する。解決の途中で Material・Shader・シーンが入れ替わったら CONFLICT で拒否する。
        const uint64_t sourceGeneration = scene->GetRenderSceneGeneration();
        const auto sourceAuthoring = material->ReadAuthoring();
        auto* resources = ctx.resources;
        if (!resources) {
            return OpResult::Err("REFLECTION_UNAVAILABLE", "Material and Shader must be loaded");
        }
        const uint64_t resourceInstance = resources->GetInstanceId();
        const renderer::ResourceEpoch resourceEpoch = resources->Lifetime().CurrentEpoch();
        const auto resolveSource = [&]() -> scene::MaterialComponent* {
            if (ctx.activeScene != scene || scene->GetRenderSceneGeneration() != sourceGeneration
                || ctx.resources != resources || resources->GetInstanceId() != resourceInstance
                || !resourceEpoch.IsCurrent(*resources)) {
                return nullptr;
            }
            auto* owner = scene->FindByGuid(id);
            auto* current = owner ? owner->GetComponent<scene::MaterialComponent>() : nullptr;
            return current && current->ReadAuthoring() == sourceAuthoring ? current : nullptr;
        };
        const bool resolved = material->SyncMaterialAsset();
        material = resolveSource();
        if (!material) {
            return OpResult::Err("CONFLICT", "Material authoring owner changed while resolving its asset");
        }
        if (!resolved) {
            return OpResult::Err("REFLECTION_UNAVAILABLE", "Material and Shader must be loaded");
        }
        const auto assetHandle = material->GetMaterialAsset();
        const auto assetSnapshot = asset::ReadMaterialAuthoring(assetHandle);
        const std::string shaderPath = assetSnapshot ? assetSnapshot->Data().shaderPath : std::string{};
        if (!assetSnapshot) {
            return OpResult::Err("REFLECTION_UNAVAILABLE", "Material authoring snapshot is unavailable");
        }
        material = resolveSource();
        if (!material || material->GetMaterialAsset() != assetHandle) {
            return OpResult::Err("CONFLICT", "Material asset binding changed before shader resolution");
        }
        const auto handle = resources->Shaders().Load(shaderPath);
        material = resolveSource();
        if (!material || material->GetMaterialAsset() != assetHandle) {
            return OpResult::Err("CONFLICT", "Material source changed during shader creation");
        }
        const uint64_t shaderVersion = resources->Shaders().Version();
        const auto descriptor = [&]() -> std::optional<renderer::ShaderDescriptor> {
            if (const auto* shader = resources->Get(handle)) {
                return shader->GetDescriptor();
            }
            return std::nullopt;
        }();
        const auto hasCurrentShaderSource = [&]() {
            const auto currentAsset = asset::ReadMaterialAuthoring(assetHandle);
            auto* current = resolveSource();
            return current && current->GetMaterialAsset() == assetHandle && currentAsset == assetSnapshot
                && resources->Shaders().Version() == shaderVersion;
        };
        if (!hasCurrentShaderSource()) {
            return OpResult::Err("CONFLICT", "Material or shader changed while resolving parameter reflection");
        }
        const auto* variable = descriptor ? descriptor->FindVar(parameter) : nullptr;
        if (!variable || !asset::ValidateMaterialValues(*variable, newValue)) {
            return OpResult::Err("MATERIAL_TYPE_MISMATCH", "Check writable/type/components and the value range in shader.inspect");
        }
        const bool integer = variable->varType != renderer::ShaderVarType::Float;
        if (!hasCurrentShaderSource()) {
            return OpResult::Err("CONFLICT", "Material authoring changed while validating parameter values");
        }

        const auto authoring = sourceAuthoring;
        const auto oldFloat = authoring->Data().paramOverrides.find(parameter);
        const auto oldInteger = authoring->Data().integerParamOverrides.find(parameter);
        const bool hadFloat = oldFloat != authoring->Data().paramOverrides.end();
        const bool hadInteger = oldInteger != authoring->Data().integerParamOverrides.end();
        const auto floatValue = hadFloat ? oldFloat->second : std::vector<float>{};
        const auto integerValue = hadInteger ? oldInteger->second : std::vector<int64_t>{};
        const auto markDirty = DirtyNotifier(ctx);
        auto apply = [scene, id, parameter, markDirty](auto&& update) {
            if (GameObject* target = scene->FindByGuid(id)) {
                if (auto* component = target->GetComponent<scene::MaterialComponent>()) {
                    auto edit = component->BeginAuthoringEdit();
                    update(edit.Draft());
                    const auto result = edit.Commit(*component);
                    if (result == asset::detail::MaterialAuthoringCommitResult::COMMITTED) {
                        markDirty();
                    } else if (result == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
                        FBZZ_LOG_WARN("AI material override edit conflicted with another authoring edit");
                    }
                }
            }
        };
        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Override Material Parameter"),
            [apply, parameter, newValue, integer]() {
                apply([&](scene::MaterialSlotAuthoring& draft) {
                    draft.paramOverrides.erase(parameter);
                    draft.integerParamOverrides.erase(parameter);
                    if (integer) {
                        auto& values = draft.integerParamOverrides[parameter];
                        for (const double element : newValue) {
                            values.push_back(static_cast<int64_t>(element));
                        }
                    } else {
                        auto& values = draft.paramOverrides[parameter];
                        for (const double element : newValue) {
                            values.push_back(static_cast<float>(element));
                        }
                    }
                });
            },
            [apply, parameter, hadFloat, hadInteger, floatValue, integerValue]() {
                apply([&](scene::MaterialSlotAuthoring& draft) {
                    if (hadFloat) {
                        draft.paramOverrides[parameter] = floatValue;
                    } else {
                        draft.paramOverrides.erase(parameter);
                    }
                    if (hadInteger) {
                        draft.integerParamOverrides[parameter] = integerValue;
                    } else {
                        draft.integerParamOverrides.erase(parameter);
                    }
                });
            }));
    };
    registry.Register(std::move(op));
}

void RegisterMaterialSetShader(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("material.asset.set_shader", "Set Material Asset Shader", "Material",
        "Replaces the shader of a .mat asset and saves it to disk. Reloads the contents while keeping already loaded handles.",
        "Set Material Shader");
    op.caution = "Rewrites the .mat file. Undo writes the original contents back.";
    op.params = {
        Param("path", OpParamType::String, "Path of the target .mat (relative to projectRoot)", true),
        Param("shaderPath", OpParamType::String, "Path of the .hlsl to swap in (relative to projectRoot)", true),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        namespace fs = std::filesystem;
        EditorContext& ctx = c.ctx;
        if (ctx.activeScene == nullptr) {
            return NoScene();
        }
        fs::path materialFile;
        std::string materialPath;
        fs::path shaderFile;
        std::string shaderPath;
        if (!ResolveMaterialFile(ctx, args.GetString("path"), materialFile, materialPath)) {
            return OpResult::Err("MATERIAL_NOT_FOUND", "Specify a .mat under projectRoot");
        }
        if (!ResolveProjectFile(ctx, args.GetString("shaderPath"), shaderFile, shaderPath)
            || util::StringUtils::ToLowerCopy(shaderFile.extension().string()) != ".hlsl" || !fs::is_regular_file(shaderFile)) {
            return OpResult::Err("SHADER_NOT_FOUND", "Specify an .hlsl under projectRoot");
        }
        asset::MaterialAssetAuthoring oldAsset;
        if (!asset::LoadMaterialAssetFromFile(materialFile.generic_string(), oldAsset)) {
            return OpResult::Err("MATERIAL_READ_FAILED", "Cannot read the MaterialAsset: " + materialPath);
        }
        asset::MaterialAssetAuthoring newAsset = oldAsset;
        newAsset.shaderPath = shaderPath;

        EditorContext* context = &ctx;
        // Unload はスロットを解放して世代を進めるため、配ってある AssetHandle が一斉に死ぬ。ReloadPath はハンドルを保ったまま実体を差し替える。
        const auto applyToDisk = [context](const fs::path& file, const asset::MaterialAssetAuthoring& value) {
            if (!asset::SaveMaterialAssetToFile(file.generic_string(), value)) {
                return;
            }
            asset::AssetManager::ReloadPath(file.generic_string());
            context->requests.Post(request::RefreshAssetBrowser{});
        };
        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Set Material Shader"), [applyToDisk, materialFile, newAsset]() { applyToDisk(materialFile, newAsset); }, [applyToDisk, materialFile, oldAsset]() { applyToDisk(materialFile, oldAsset); }));
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterMaterialEditOperators(OperatorRegistry& registry)
{
    RegisterMaterialAssign(registry);
    RegisterMaterialSetOverride(registry);
    RegisterMaterialSetShader(registry);
}

} // namespace fbzz::editor
