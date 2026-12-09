/// @file    FlipbookBakeOperators.cpp
/// @brief   連番アトラスと手続きVFX画像を生成して材質へ適用する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include "MotionVectorOperatorsInternal.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Fluid/Preview/FlipbookInspector.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookAtlasBaker.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/VFX/Textures/ProceduralVFXTextures.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <cmath>
#include <filesystem>
namespace fbzz::editor {
namespace {
std::string Path(const EditorContext& ctx, std::string value, const char* extension)
{
    if (ctx.projectRoot.empty() || value.empty() || value.find('\0') != std::string::npos) {
        return {};
    }
    if (value.starts_with("guid:")) {
        value = asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(value));
    }
    if (value.empty()) {
        return {};
    }
    auto file = util::path_util::FromUtf8(value);
    const auto root = util::path_util::FromUtf8(ctx.projectRoot);
    if (file.is_relative()) {
        file = root / file;
    }
    std::error_code error;
    file = std::filesystem::weakly_canonical(file, error);
    const auto assets = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(root), error);
    const auto relative = file.lexically_relative(assets);
    if (error || relative.empty() || relative.is_absolute() || *relative.begin() == ".." || (*extension && file.extension() != extension)) {
        return {};
    }
    return util::path_util::ToUtf8(file);
}
} // namespace
void RegisterFlipbookBakeOperators(OperatorRegistry& registry)
{
    RegisterMotionVectorOperators(registry);
    for (const char* action : {"scan_sequence", "bake_atlas", "generate"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "asset.flipbook." + name;
        op.label = op.id;
        op.category = "Assets";
        op.kind = name == "scan_sequence" ? OpKind::Query : OpKind::Action;
        op.desc = "Queries image sequences, merges them into an atlas and generates procedural images, using the same image processing as the Flipbook Inspector. If material is omitted only the image is generated; if given, the settings are saved too. Material connections are recorded in the common Undo.";
        if (name == "scan_sequence") {
            OpParam p;
            p.name = "firstFrame";
            op.params.push_back(p);
        } else {
            OpParam p;
            p.name = "settings";
            p.type = OpParamType::Data;
            op.params.push_back(p);
            p = {};
            p.name = "material";
            p.required = false;
            op.params.push_back(p);
        }
        op.poll = [name](const OpContext& context, const OpArgs&) { return name == "scan_sequence" || !context.ctx.playMode || context.ctx.playMode->IsInEditor(); };
        op.exec = [name](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            if (name == "scan_sequence") {
                const auto first = Path(ctx, args.GetString("firstFrame"), "");
                std::string error;
                if (first.empty()) {
                    return OpResult::Err("BAD_PATH", "Specify an image sequence inside Assets.");
                }
                const auto frames = CollectFlipbookSequenceFrames(first, error);
                if (!error.empty() || frames.size() > 1024) {
                    return OpResult::Err("SEQUENCE_NOT_FOUND", error.empty() ? "A sequence can have at most 1024 images." : error);
                }
                OpData data = OpData::MakeObject(), list = OpData::MakeArray();
                for (const auto& frame : frames) {
                    if (Path(ctx, frame, "").empty()) {
                        return OpResult::Err("BAD_PATH", "The sequence contains images outside Assets.");
                    }
                    list.Push(OpData(frame));
                }
                data.Set("frames", std::move(list));
                data.Set("frameCount", OpData(static_cast<std::int64_t>(frames.size())));
                return OpResult::Data(std::move(data));
            }
            const auto* patch = args.GetData("settings");
            if (!patch || !patch->IsObject()) {
                return OpResult::Err("BAD_ARG", "settings");
            }
            const auto requestedMaterial = args.GetString("material");
            const auto materialPath = requestedMaterial.empty() ? "" : Path(ctx, requestedMaterial, ".mat");
            asset::MaterialAssetAuthoring material;
            std::string before;
            if (!requestedMaterial.empty() && (materialPath.empty() || AssetDirtyRegistry::IsDirty(materialPath)
                || !asset::LoadMaterialAssetFromFile(materialPath, material) || !util::file_io::ReadText(materialPath, before))) {
                return OpResult::Err("MATERIAL_NOT_READY", "Specify a saved material inside Assets.");
            }
            std::string output;
            int columns = 0, rows = 0, frameCount = 0;
            if (name == "bake_atlas") {
                asset::FlipbookAtlasBakeSettings settings;
                for (const auto& [key, value] : patch->AsObject()) {
                    if (key == "frames" && value.IsArray() && value.AsArray().size() >= 2 && value.AsArray().size() <= 1024) {
                        for (const auto& frame : value.AsArray()) {
                            if (!frame.IsString()) {
                                return OpResult::Err("BAD_ARG", key);
                            }
                            const auto file = Path(ctx, frame.AsString(), "");
                            if (file.empty()) {
                                return OpResult::Err("BAD_PATH", "frames");
                            }
                            settings.framePaths.push_back(file);
                        }
                    } else if (key == "output" && value.IsString()) {
                        settings.outputPath = Path(ctx, value.AsString(), ".png");
                    } else if (key == "columns" && value.IsInt() && value.AsInt64() >= 0 && value.AsInt64() <= 64) {
                        settings.columns = static_cast<int>(value.AsInt64());
                    } else if (key == "overwrite" && value.IsBool()) {
                        settings.overwrite = value.AsBool();
                    } else {
                        return OpResult::Err("BAD_ARG", key);
                    }
                }
                if (settings.framePaths.size() < 2 || settings.outputPath.empty()) {
                    return OpResult::Err("BAD_ARG", "frames/output is required.");
                }
                const auto result = asset::BakeFlipbookAtlas(settings);
                if (!result.success) {
                    return OpResult::Err("BAKE_FAILED", result.message);
                }
                output = result.outputPath;
                columns = result.columns;
                rows = result.rows;
                frameCount = result.frameCount;
                auto& flipbook = material.particle.flipbook;
                flipbook.spriteColumns = columns;
                flipbook.spriteRows = rows;
                flipbook.spriteStartFrame = 0;
                flipbook.spriteEndFrame = 0;
                flipbook.spriteRandomRow = false;
            } else {
                asset::ProceduralFlipbookSettings settings;
                std::string directory = Path(ctx, "Assets/Textures/Generated/VFX", "");
                for (const auto& [key, value] : patch->AsObject()) {
                    if (key == "preset" && value.IsString()) {
                        bool found = false;
                        for (int i = 0; i < 4; ++i) {
                            const auto preset = static_cast<asset::ProceduralFlipbookPreset>(i);
                            if (value.AsString() == asset::ProceduralFlipbookPresetName(preset)) {
                                settings.preset = preset;
                                found = true;
                            }
                        }
                        if (!found) {
                            return OpResult::Err("BAD_ARG", key);
                        }
                    } else if (key == "outputDirectory" && value.IsString()) {
                        directory = Path(ctx, value.AsString(), "");
                    } else if (key == "frameSize" && value.IsInt() && value.AsInt64() >= 32 && value.AsInt64() <= 512) {
                        settings.frameSize = static_cast<int>(value.AsInt64());
                    } else if (key == "columns" && value.IsInt() && value.AsInt64() >= 2 && value.AsInt64() <= 32) {
                        settings.columns = static_cast<int>(value.AsInt64());
                    } else if (key == "rows" && value.IsInt() && value.AsInt64() >= 1 && value.AsInt64() <= 16) {
                        settings.rows = static_cast<int>(value.AsInt64());
                    } else if (key == "seed" && value.IsInt() && value.AsInt64() >= 0 && value.AsInt64() <= 1000000) {
                        settings.seed = static_cast<std::uint32_t>(value.AsInt64());
                    } else if ((key == "noiseScale" || key == "warpStrength") && (value.IsFloat() || value.IsInt())) {
                        const double number = value.IsFloat() ? value.AsDouble() : static_cast<double>(value.AsInt64());
                        if (!std::isfinite(number) || (key == "noiseScale" && (number < 0.25 || number > 32)) || (key == "warpStrength" && (number < 0 || number > 3))) {
                            return OpResult::Err("BAD_ARG", key);
                        }
                        if (key == "noiseScale") {
                            settings.noiseScale = static_cast<float>(number);
                        } else {
                            settings.warpStrength = static_cast<float>(number);
                        }
                    } else {
                        return OpResult::Err("BAD_ARG", key);
                    }
                }
                if (directory.empty()) {
                    return OpResult::Err("BAD_PATH", "outputDirectory must be inside Assets.");
                }
                const auto result = asset::GenerateProceduralFlipbook(directory, settings);
                if (!result.success) {
                    return OpResult::Err("GENERATE_FAILED", result.message);
                }
                output = result.albedoPath;
                columns = settings.columns;
                rows = settings.rows;
                frameCount = columns * rows;
                auto& flipbook = material.particle.flipbook;
                flipbook.spriteColumns = columns;
                flipbook.spriteRows = rows;
                flipbook.spriteStartFrame = 0;
                flipbook.spriteEndFrame = frameCount - 1;
                flipbook.flipbookFrameBlending = true;
                flipbook.spriteRandomStartFrame = false;
                flipbook.spriteRandomRow = rows > 1;
                flipbook.motionVectorFlipbook = false;
                material.textures["tex5"].clear();
                const bool distortion = settings.preset == asset::ProceduralFlipbookPreset::Distortion;
                material.particle.distortion = distortion;
                flipbook.flipbookMode = distortion ? scene::ParticleFlipbookMode::FramesPerSecond : scene::ParticleFlipbookMode::Lifetime;
                if (distortion) {
                    flipbook.flipbookFramesPerSecond = 24;
                }
                material.blendMode = settings.preset == asset::ProceduralFlipbookPreset::Fire ? renderer::BlendMode::ADDITIVE
                    : settings.preset == asset::ProceduralFlipbookPreset::Explosion ? renderer::BlendMode::PREMULTIPLIED : renderer::BlendMode::ALPHA_BLEND;
            }
            const auto guid = asset::AssetDatabase::GuidFromPath(output);
            if (guid.empty()) {
                return OpResult::Err("META_FAILED", "The image was generated, but its .meta could not be registered: " + output);
            }
            const auto resolvedPath = asset::AssetDatabase::PathFromGuid(guid);
            std::error_code referenceError;
            // 重複した GUID の索引は先に登録された画像を指すため、材質の保存前に実体を照合する。
            if (resolvedPath.empty() || !std::filesystem::equivalent(util::path_util::FromUtf8(output),
                    util::path_util::FromUtf8(resolvedPath), referenceError)) {
                return OpResult::Err("META_FAILED", "The image was generated, but its GUID does not resolve to the output location: " + output);
            }

            OpResult result = OpResult::Ok();
            result.data = OpData::MakeObject();
            const auto reference = "guid:" + guid;
            result.data.Set("path", OpData(output));
            result.data.Set("reference", OpData(reference));
            result.data.Set("columns", OpData(columns));
            result.data.Set("rows", OpData(rows));
            result.data.Set("frameCount", OpData(frameCount));
            if (!materialPath.empty()) {
                material.renderPath = asset::RenderPath::Particle;
                material.textures["albedo"] = reference;
                if (!asset::SaveMaterialAssetToFile(materialPath, material)) {
                    result.ok = false;
                    result.errorCode = "MATERIAL_SAVE_FAILED";
                    result.message = "The image was generated, but the material could not be saved.";
                    return result;
                }
                std::string after;
                if (!util::file_io::ReadText(materialPath, after)) {
                    return OpResult::Err("READ_FAILED", "Cannot verify the saved material.");
                }
                const std::string project = ctx.projectRoot;
                const auto apply = [&ctx, project, materialPath](const std::string& expected, const std::string& text, std::string& reason) {
                    std::string current;
                    if (ctx.projectRoot != project || !util::file_io::ReadText(materialPath, current) || current != expected) {
                        reason = "Material changed.";
                        return false;
                    }
                    if (!util::file_io::WriteTextAtomic(materialPath, text)) {
                        reason = "Material write failed.";
                        return false;
                    }
                    asset::AssetManager::ReloadPath(materialPath);
                    return true;
                };
                result.command = std::make_unique<CheckedLambdaCommand>("Apply Generated Flipbook", [apply, before, after](std::string& reason) { return apply(before, after, reason); }, [apply, before, after](std::string& reason) { return apply(after, before, reason); });
                asset::AssetManager::ReloadPath(materialPath);
            }
            if (ctx.flipbookInspector != nullptr) {
                InvalidateFlipbookAtlasPreview(*ctx.flipbookInspector);
            }
            ctx.requests.Post(request::RefreshAssetBrowser{});
            return result;
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
