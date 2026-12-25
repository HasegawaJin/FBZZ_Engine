/// @file    InspectorPanel_AssetAudio.cpp
/// @brief   音声ファイルと .synth 用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <optional>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Panels/Preview/CurveAssetPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Authoring/FluidInspector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Material/MaterialInspectorWidgets.hpp>
#include <Editor/VFX/ParticleMaterialInspector.hpp>
#include <Editor/Inspector/Widgets/PostProcessInspectorWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/VFX/VfxAssetSummary.hpp>
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Synthesis/Synth.hpp>
#include <Engine/Application.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/UI/Localization.hpp>
#include <Tools/TerrainPaintLibrary.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Asset/Terrain/TerrainAsset.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

void InspectorPanel::DrawAudioClipAssetInspector(const std::string& absPath, AssetInspectorState& inspectorState)
{
    // 録音素材の試聴。テクスチャにプレビューがあって音だけ無いと、どんな音かは
    // ゲームを走らせるまで分からず探す手間が桁違いになる。
    auto& s_audioPath = inspectorState.audio.path;
    auto& s_audioWave = inspectorState.audio.wave;
    auto& s_audioVoice = inspectorState.audio.voice;
    auto& s_audioLoop = inspectorState.audio.loop;
    auto& s_audioDecoded = inspectorState.audio.decoded;
    auto& s_audioSeconds = inspectorState.audio.seconds;
    auto& s_audioFormat = inspectorState.audio.format;

    const std::string relPath = NormalizeAssetPath(absPath);
    auto* manager = core::Application::Get().GetAudioManager();

    if (s_audioPath != absPath) {
        // 別のアセットへ移ったら試聴も止める。裏で鳴り続けると、どのファイルの
        // 音を聞いているのか分からなくなる。
        if (manager && s_audioVoice != 0) {
            manager->StopVoice(s_audioVoice);
        }
        s_audioVoice = 0;
        s_audioPath  = absPath;
        s_audioWave.clear();
        s_audioDecoded = false;
        s_audioSeconds = 0.0f;
        s_audioFormat.clear();
    }

    std::error_code sizeError;
    const auto fileBytes =
        std::filesystem::file_size(util::path_util::FromUtf8(absPath), sizeError);
    const uintmax_t sizeOnDisk = sizeError ? 0 : fileBytes;
    ImGui::Text(LOCT("File: %.1f KB"), static_cast<double>(sizeOnDisk) / 1024.0);

    // 大きいファイルを自動デコードしないのは、デコード結果が AudioManager のキャッシュに
    // 載り Shutdown まで解放されないため。数分の BGM フォルダを見て回るだけで数百 MB 積み上がる。
    constexpr uintmax_t kAutoDecodeLimit = 2u * 1024u * 1024u;
    const bool wantDecode = s_audioDecoded || sizeOnDisk <= kAutoDecodeLimit;

    if (!manager) {
        widgets::NoteText(LOCT("The audio device is not initialized"));
    } else {
        if (!s_audioDecoded && !wantDecode) {
            if (ImGui::Button(LOC("Load Preview")))
                // 次のフレームで復号する
                s_audioDecoded = true;
            ImGui::SameLine();
            ImGui::TextDisabled(LOCT("(Over 2 MB; click to load)"));
        }

        if (wantDecode && s_audioWave.empty()) {
            const auto clip = manager->AcquireClip(relPath);
            audio::AudioManager::ClipInfo info;
            if (clip != 0 && manager->DescribeClip(clip, info)) {
                s_audioDecoded = true;
                s_audioSeconds = info.durationSeconds;

                char formatText[96];
                std::snprintf(formatText, sizeof(formatText), "%u Hz  %u ch  %u bit",
                              info.fmt.sampleRate, info.fmt.channels, info.fmt.bitsPerSample);
                s_audioFormat = formatText;

                // 16bit 以外は波形描画を諦める (再生はできる)。
                if (info.fmt.bitsPerSample == 16 && info.fmt.channels > 0) {
                    const size_t frames =
                        info.bytes / (2u * static_cast<size_t>(info.fmt.channels));
                    const size_t buckets = (std::min)(static_cast<size_t>(512), frames);
                    s_audioWave.assign((std::max)(buckets, static_cast<size_t>(1)), 0.0f);
                    const size_t stride = static_cast<size_t>(info.fmt.channels) * 2u;
                    for (size_t i = 0; i < buckets; ++i) {
                        const size_t begin = i * frames / buckets;
                        const size_t end = (std::max)(begin + 1, (i + 1) * frames / buckets);
                        int peak = 0;
                        int peakMagnitude = 0;
                        for (size_t f = begin; f < end && f < frames; ++f) {
                            // 先頭チャンネルのみ。左右差より「どこで鳴っているか」が知りたい。
                            const size_t at = f * stride;
                            const auto lo = static_cast<uint16_t>(info.pcm[at]);
                            const auto hi = static_cast<uint16_t>(info.pcm[at + 1]);
                            const int value = static_cast<int16_t>(
                                static_cast<uint16_t>(lo | (hi << 8)));
                            const int magnitude = value < 0 ? -value : value;
                            if (magnitude > peakMagnitude) {
                                peakMagnitude = magnitude;
                                peak = value;
                            }
                        }
                        s_audioWave[i] = static_cast<float>(peak) / 32768.0f;
                    }
                }
            } else if (wantDecode) {
                ImGui::TextColored({ 1.0f, 0.4f, 0.4f, 1.0f }, LOCT("Cannot decode"));
            }
        }

        if (s_audioDecoded) {
            ImGui::Text("%s  /  %.2f s", s_audioFormat.c_str(), s_audioSeconds);
            if (!s_audioWave.empty()) {
                ImGui::PlotLines("##audiowave", s_audioWave.data(),
                                 static_cast<int>(s_audioWave.size()), 0, nullptr,
                                 -1.0f, 1.0f, ImVec2(-1.0f, 60.0f));
            }

            const bool playing = s_audioVoice != 0 && manager->IsVoicePlaying(s_audioVoice);
            if (!playing) {
                s_audioVoice = 0;
            }

            if (ImGui::Button(playing ? LOC("Stop") : LOC("Play"))) {
                if (playing) {
                    manager->StopVoice(s_audioVoice);
                    s_audioVoice = 0;
                } else {
                    s_audioVoice = manager->PlayVoice(relPath, s_audioLoop,
                                                      manager->FindBus("UI"));
                }
            }
            ImGui::SameLine();
            if (ImGui::Checkbox(LOC("Loop"), &s_audioLoop) && s_audioVoice != 0) {
                // ループ指定は voice 生成時にしか渡せないため、鳴らし直す。
                manager->StopVoice(s_audioVoice);
                s_audioVoice = manager->PlayVoice(relPath, s_audioLoop,
                                                  manager->FindBus("UI"));
            }
        }
    }
}

void InspectorPanel::DrawSynthAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    // ここでは編集させない。SFX Editor が同じファイルの内容をメモリに持って編集するため、
    // 両方から書けると片方の未保存の変更をもう片方が黙って上書きする。ここは「今どんな音か」
    // を確かめ、必要なら編集面へ移るための面に絞る。
    auto& s_synthPath = inspectorState.synth.path;
    auto& s_synth = inspectorState.synth.synth;
    auto& s_synthValid = inspectorState.synth.valid;
    if (s_synthPath != absPath) {
        s_synthPath  = absPath;
        s_synthValid = asset::LoadSynthAssetFromFile(absPath, s_synth);
    }
    if (!s_synthValid) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Failed to load .synth"));
        return;
    }

    const audio::SynthSpec& spec = s_synth.spec;
    ImGui::Text(LOCT("Preset : %s"),
                s_synth.presetName.empty() ? LOCT("(custom)") : s_synth.presetName.c_str());
    ImGui::Text(LOCT("Wave   : %s"), audio::WaveToString(spec.wave));
    ImGui::Text(LOCT("Length : %.3f s"), spec.attack + spec.sustain + spec.decay);
    ImGui::Text(LOCT("Pitch  : %.0f Hz (slide %+.2f oct/s)"), spec.startFrequency, spec.slide);
    ImGui::Separator();

    if (ImGui::Button(LOC("Play"))) {
        if (auto* manager = core::Application::Get().GetAudioManager()) {
            const auto clip = manager->AcquireGeneratedClip(spec);
            if (clip != 0) {
                (void)manager->PlayClipVoice(clip, false, manager->FindBus("UI"));
                manager->ReleaseClip(clip);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Open in SFX Editor"))) {
        SelectAsset(ctx, absPath);
        ctx.requests.Post(request::OpenSfxEditor{});
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Reload"))) {
        s_synthPath.clear();
    }
}

} // namespace fbzz::editor
