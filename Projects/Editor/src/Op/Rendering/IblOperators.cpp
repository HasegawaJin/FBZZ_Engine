/// @file    IblOperators.cpp
/// @brief   HDRIベイクの設定・要求・完了確認を直接APIへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include <Editor/Panels/Tools/IblBakePanel.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <Engine/Asset/References/AssetSidecarPath.hpp>

namespace fbzz::editor {
void IblBakePanel::OnUpdate(EditorContext& ctx, float dt)
{
    static_cast<void>(dt);
    if (m_bakeRequested) {
        m_bakeRequested = false;
        StartBake(ctx);
    }
    if (m_bake.valid() && m_bake.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        FinishBake(ctx, m_bake.get());
    }
}
void IblBakePanel::OnRegisterOperators(OperatorRegistry& registry)
{
    for (const char* action : {"inspect", "configure", "bake", "cancel"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "ibl." + name;
        op.label = op.id;
        op.category = "IBL Bake";
        op.kind = name == "inspect" ? OpKind::Query : OpKind::Action;
        op.desc = "Configures and runs an HDRI bake asynchronously. Use inspect to get progress, and cancel to abort before output.";
        if (name == "bake" || name == "configure") {
            OpParam settings;
            settings.name = "settings";
            settings.type = OpParamType::Data;
            settings.required = name == "configure";
            op.params.push_back(std::move(settings));
        }
        op.poll = [name](const OpContext& context, const OpArgs&) {
            return name == "inspect" || name == "cancel" || !context.ctx.playMode || context.ctx.playMode->IsInEditor();
        };
        op.exec = [this, name](OpContext& context, const OpArgs& args) {
            if (name == "cancel") {
                if (!CancelBake()) {
                    return OpResult::Err("IBL_NOT_CANCELLABLE", "No bake is being finalized or waiting to run.");
                }
            } else if (name != "inspect") {
                if (m_status == Status::Baking) {
                    return OpResult::Err("IBL_BUSY", "An IBL bake is already running.");
                }
                std::string source = m_hdriPath.data(), output = m_outputDir.data(), base = m_baseName.data();
                int env = m_envCubemapSize, irradiance = m_irradianceSize, prefiltered = m_prefilteredSize;
                int mips = m_prefilteredMips, brdf = m_brdfLutSize, samples = m_sampleCount;
                if (const OpData* patch = args.GetData("settings")) {
                    if (!patch->IsObject()) {
                        return OpResult::Err("BAD_ARG", "settings must be an object.");
                    }
                    for (const auto& [key, value] : patch->AsObject()) {
                        if (key == "source" || key == "outputDirectory" || key == "baseName") {
                            if (!value.IsString() || value.AsString().find('\0') != std::string::npos) {
                                return OpResult::Err("BAD_ARG", key);
                            }
                            if (key == "source") {
                                source = value.AsString();
                            } else if (key == "outputDirectory") {
                                output = value.AsString();
                            } else {
                                base = value.AsString();
                            }
                        } else {
                            int number = 0;
                            if (!value.TryGetInt32(number)) {
                                return OpResult::Err("BAD_ARG", key);
                            }
                            if (key == "envCubemapSize") {
                                env = number;
                            } else if (key == "irradianceSize") {
                                irradiance = number;
                            } else if (key == "prefilteredSize") {
                                prefiltered = number;
                            } else if (key == "prefilteredMips") {
                                mips = number;
                            } else if (key == "brdfLutSize") {
                                brdf = number;
                            } else if (key == "sampleCount") {
                                samples = number;
                            } else {
                                return OpResult::Err("BAD_ARG", key);
                            }
                        }
                    }
                }
                // 出力テクスチャの解像度とサンプリング数を、ベイクが扱える範囲に制限する。
                constexpr char INVALID_SETTING[] = "IBL settings are out of the allowed range.";
                const auto validCubeSize = [](int value) {
                    return value == 512 || value == 1024 || value == 2048 || value == 4096;
                };
                const bool validIrradianceSize = irradiance == 16 || irradiance == 32 || irradiance == 64;
                if (!validCubeSize(env) || !validCubeSize(prefiltered) || !validIrradianceSize) {
                    return OpResult::Err("BAD_ARG", INVALID_SETTING);
                }
                if (mips < 3 || mips > 8 || brdf < 128 || brdf > 512 || samples < 256 || samples > 4096) {
                    return OpResult::Err("BAD_ARG", INVALID_SETTING);
                }

                // 入力を UI の固定長バッファに収め、保存名には単一のファイル名だけを許可する。
                const bool pathsTooLong = source.size() >= m_hdriPath.size() || output.size() >= m_outputDir.size()
                    || base.size() >= m_baseName.size();
                if (pathsTooLong || base.find_first_of("/\\:*?\"<>|") != std::string::npos || base == "." || base == "..") {
                    return OpResult::Err("BAD_ARG", INVALID_SETTING);
                }

                if (name == "bake") {
                    if (!context.ctx.renderer) {
                        return OpResult::Err("NO_RENDERER", "No render device is available.");
                    }
                    if (source.empty() || output.empty() || base.empty()) {
                        return OpResult::Err("BAD_ARG", "source, outputDirectory and baseName are required.");
                    }
                    std::error_code error;
                    auto path = util::path_util::FromUtf8(source);
                    if (path.is_relative()) {
                        path = util::path_util::FromUtf8(context.ctx.projectRoot) / path;
                    }
                    if (!std::filesystem::is_regular_file(path, error)) {
                        return OpResult::Err("BAD_PATH", "HDRI not found.");
                    }
                    source = util::path_util::ToUtf8(path);
                    auto destination = util::path_util::FromUtf8(output);
                    if (destination.is_relative()) {
                        destination = util::path_util::FromUtf8(context.ctx.projectRoot) / destination;
                    }
                    if (context.source == OpInvocationSource::AUTOMATION) {
                        destination = std::filesystem::weakly_canonical(destination, error);
                        if (error) {
                            return OpResult::Err("BAD_PATH", "Cannot resolve the output destination.");
                        }
                        const auto root = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(context.ctx.projectRoot)), error);
                        const auto relative = destination.lexically_relative(root);
                        if (error || relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
                            return OpResult::Err("BAD_PATH", "The output destination must be under Assets.");
                        }
                    }
                    output = util::path_util::ToUtf8(destination);
                    if (source.size() >= m_hdriPath.size() || output.size() >= m_outputDir.size()) {
                        return OpResult::Err("BAD_PATH", "The path is too long.");
                    }
                }
                std::snprintf(m_hdriPath.data(), m_hdriPath.size(), "%s", source.c_str());
                std::snprintf(m_outputDir.data(), m_outputDir.size(), "%s", output.c_str());
                std::snprintf(m_baseName.data(), m_baseName.size(), "%s", base.c_str());
                m_envCubemapSize = env;
                m_irradianceSize = irradiance;
                m_prefilteredSize = prefiltered;
                m_prefilteredMips = mips;
                m_brdfLutSize = brdf;
                m_sampleCount = samples;
                if (name == "bake") {
                    ++m_job;
                    m_bakeRequested = true;
                    m_status = Status::Baking;
                    m_statusMsg = "Queued";
                    m_progress = 0;
                } else {
                    m_status = Status::Idle;
                    m_statusMsg.clear();
                }
            }
            OpData settings = OpData::MakeObject();
            settings.Set("source", OpData(std::string(m_hdriPath.data())));
            settings.Set("outputDirectory", OpData(std::string(m_outputDir.data())));
            settings.Set("baseName", OpData(std::string(m_baseName.data())));
            settings.Set("envCubemapSize", OpData(m_envCubemapSize));
            settings.Set("irradianceSize", OpData(m_irradianceSize));
            settings.Set("prefilteredSize", OpData(m_prefilteredSize));
            settings.Set("prefilteredMips", OpData(m_prefilteredMips));
            settings.Set("brdfLutSize", OpData(m_brdfLutSize));
            settings.Set("sampleCount", OpData(m_sampleCount));
            OpData data = OpData::MakeObject();
            data.Set("settings", std::move(settings));
            data.Set("job", OpData(m_job));
            constexpr const char* states[] = {"idle", "running", "done", "failed", "cancelled"};
            data.Set("state", OpData(m_bakeRequested ? "queued" : states[static_cast<int>(m_status)]));
            data.Set("progress", OpData(std::max(0, m_progress.load()) / 100.0f));
            data.Set("message", OpData(m_statusMsg));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
