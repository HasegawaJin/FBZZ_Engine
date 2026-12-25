/// @file    VfxAssetSummary.cpp
/// @brief   `.vfx` を一時シーンへ展開して構成を読み取り、Inspector へ表示する。
/// @author  Hasegawa Jin
/// @date    2026-09-12
#include <Editor/VFX/VfxAssetSummary.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXElement.hpp>
#include <Engine/Scene/Components/VFX/VFXScreenEffect.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fbzz::editor {

namespace {

/// @note 配下に何も窓を持たないときに VFXSystem が使う既定の尺 (VFXSystem.cpp と同値)。
constexpr float kVfxFallbackDuration = 1.0f;

std::filesystem::file_time_type ReadVfxWriteTime(const std::string& path)
{
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(util::path_util::FromUtf8(path), ec);
    return ec ? std::filesystem::file_time_type{} : time;
}

/// @note .mat の [particle] は GPU 判定に効く (フリップブック補間・モーションベクター・自己影)。
/// @note 解決できないときは null を渡す — その 3 つが判定から外れるだけで、残りは同じ答えになる。
std::shared_ptr<const asset::ParticleMaterialSettings> ResolveVfxParticleMaterial(const std::string& materialPath)
{
    if (materialPath.empty()) {
        return nullptr;
    }
    const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(NormalizeAssetPath(materialPath));
    const auto material = asset::ReadMaterialAuthoring(handle);
    return material ? std::shared_ptr<const asset::ParticleMaterialSettings>(material, &material->Data().particle) : nullptr;
}

std::string CollectVfxScriptNames(scene::GameObject& gameObject)
{
    auto* component = gameObject.GetComponent<scene::ScriptComponent>();
    if (component == nullptr) {
        return {};
    }

    std::string names;
    for (const scene::ScriptEntry& entry : component->scripts) {
        std::string type;
        if (entry.script) {
            type = entry.script->GetTypeName();
        } else if (entry.serialized) {
            type = entry.serialized->type;
        }
        if (type.empty()) {
            continue;
        }
        if (!names.empty()) {
            names += ", ";
        }
        names += scene::ScriptFactory::DisplayName(type);
    }
    return names;
}

/// @brief 1 オブジェクトを 1 行に畳む。窓の式は VFXSystem::ObjectEndTime と同じものを写す (VFXSystem.cpp:77)。
/// @note あちらはシーンの GameObject に対する評価、ここはアセットを開く前の読み取り。共有すると
/// @note VFXSystem がエディタ都合の引数を持つことになるため、式だけを揃える。
VfxSummaryEntry MakeVfxEntry(scene::GameObject& gameObject, int depth)
{
    VfxSummaryEntry entry;
    entry.name  = gameObject.name;
    entry.depth = depth;

    if (auto* emitter = gameObject.GetComponent<scene::ParticleEmitter>()) {
        const scene::ParticleEmitterSettings& s = emitter->settings;
        entry.kind         = "Particle";
        entry.materialPath = s.materialPath;
        entry.hasWindow    = true;
        entry.start        = s.startDelay;
        entry.loop         = s.loop;
        if (!s.loop) {
            const float lifetime = s.lifetime * (1.0f + (std::max)(s.lifetimeRandom, 0.0f));
            entry.end = s.startDelay + s.duration + lifetime;
        }

        entry.gpuRequested = s.simulationMode == scene::ParticleSimulationMode::Gpu;
        if (entry.gpuRequested) {
            const auto reason = scene::GetParticleGpuFallbackReason(s, ResolveVfxParticleMaterial(s.materialPath).get());
            entry.gpuActive = reason == scene::ParticleGpuFallbackReason::None;
            if (!entry.gpuActive) {
                entry.gpuFallbackField = scene::ParticleGpuFallbackFieldName(reason);
            }
        }
    } else if (auto* element = gameObject.GetComponent<scene::VFXElement>()) {
        entry.hasWindow = true;
        entry.start     = element->startDelay;
        entry.loop      = element->loop;
        entry.trigger   = element->trigger;
        if (!element->loop && element->duration > 0.0f) {
            entry.end = element->startDelay + element->duration;
        }
    }

    if (auto* trail = gameObject.GetComponent<scene::TrailComponent>()) {
        if (entry.kind.empty()) {
            entry.kind = "Trail";
        }
        entry.hasWindow = true;
        entry.end       = (std::max)(entry.end, trail->duration);
    }
    if (auto* decal = gameObject.GetComponent<scene::DecalComponent>()) {
        if (entry.kind.empty()) {
            entry.kind = "Decal";
        }
        entry.hasWindow = true;
        if (decal->lifetime < 0.0f) {
            entry.loop = true;
        } else {
            entry.end  = (std::max)(entry.end, decal->lifetime);
        }
    }

    if (entry.kind.empty()) {
        if (gameObject.GetComponent<scene::VFXComponent>()) {
            entry.kind = LOCT("VFX (nested)");
        } else if (gameObject.GetComponent<scene::LightComponent>()) {
            entry.kind = "Light";
        } else if (gameObject.GetComponent<scene::FlowField>()) {
            entry.kind = "Flow Field";
        } else if (gameObject.GetComponent<scene::VFXScreenEffect>()) {
            entry.kind = "Screen Effect";
        } else if (gameObject.GetComponent<scene::VFXCameraShake>()) {
            entry.kind = "Camera Shake";
        } else if (gameObject.GetComponent<scene::VFXTimeScale>()) {
            entry.kind = "Time Scale";
        } else if (gameObject.GetComponent<scene::AudioSourceComponent>()) {
            entry.kind = "Audio";
        } else if (gameObject.GetComponent<scene::MeshRenderer>()) {
            entry.kind = "Mesh";
        }
    }

    const std::string scripts = CollectVfxScriptNames(gameObject);
    if (!scripts.empty())
        entry.kind = entry.kind.empty() ? scripts : entry.kind + " + " + scripts;
    if (entry.kind.empty()) {
        entry.kind = "Group";
    }

    return entry;
}

void CollectVfxEntries(scene::GameObject& parent, int depth, VfxAssetSummary& summary)
{
    const int childCount = parent.GetChildCount();
    for (int index = 0; index < childCount; ++index) {
        scene::GameObject* child = parent.GetChild(index);
        if (child == nullptr) {
            continue;
        }

        VfxSummaryEntry entry = MakeVfxEntry(*child, depth);
        if (entry.loop && entry.trigger.empty()) {
            summary.endless = true;
        }
        summary.effectiveDuration = (std::max)(summary.effectiveDuration, entry.end);
        summary.entries.push_back(std::move(entry));

        // 入れ子 VFX の内側は自前の時間軸を持つので降りない (VFXTimelinePanel と同じ規約)。
        if (child->GetComponent<scene::VFXComponent>() == nullptr) {
            CollectVfxEntries(*child, depth + 1, summary);
        }
    }
}

VfxAssetSummary BuildVfxSummary(const std::string& diskPath)
{
    VfxAssetSummary summary;

    // 一時シーンはこの関数から出さない。ParticleEmitter の runtime は空のままで、
    // 生かしたまま持ち回ると ParticlePass が GPU ハンドルを掴んで取り残す。
    scene::Scene scene;
    std::vector<scene::EntityID> roots;
    if (!PrefabSerializer::Instantiate(scene, diskPath, roots) || roots.empty()) {
        summary.error = "Cannot expand this .vfx (a script build may be being applied)";
        return summary;
    }

    for (const scene::EntityID id : roots) {
        scene::GameObject* root = scene.GetGameObject(id);
        if (root == nullptr) {
            continue;
        }

        if (auto* vfx = root->GetComponent<scene::VFXComponent>(); vfx != nullptr && !summary.hasRoot) {
            summary.hasRoot         = true;
            summary.rootLoop        = vfx->loop;
            summary.rootPlayOnAwake = vfx->playOnAwake;
            summary.rootAutoDestroy = vfx->autoDestroy;
            summary.rootSpeed       = vfx->speed;
            summary.authoredDuration = vfx->duration;
            if (vfx->loop) {
                summary.endless = true;
            }
        }
        CollectVfxEntries(*root, 0, summary);
    }

    if (summary.authoredDuration > 0.0f) {
        // 尺を明示した VFX は配下がループしていてもその長さで終わる。
        // VFXSystem が配下から算出するのは duration <= 0 のときだけ (VFXSystem.cpp:112)。
        summary.effectiveDuration = summary.authoredDuration;
        summary.endless           = summary.rootLoop;
    } else if (summary.effectiveDuration <= 0.0f) {
        summary.effectiveDuration = kVfxFallbackDuration;
    }

    summary.valid = true;
    return summary;
}

/// @note 展開に失敗した .vfx を選んでいる間、引き直しを空ける間隔 [秒]。
constexpr double kVfxSummaryRetryInterval = 0.5;

struct VfxSummaryCache {
    std::string                     path; ///< 要約した .vfx のパス。
    std::filesystem::file_time_type writeTime{}; ///< 最後に読み込んだときのファイルの更新時刻。
    double                          nextRetryTime = 0.0; ///< 次に読み直してよい時刻 [s]。展開に失敗したときの再試行を空ける。
    VfxAssetSummary                 summary; ///< 展開した要約。
};

VfxSummaryCache g_vfxSummaryCache;
const VfxAssetSummary g_emptyVfxSummary;

std::string FormatVfxSeconds(float seconds)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2fs", seconds);
    return buffer;
}

} // namespace

const VfxAssetSummary& GetVfxAssetSummary(const std::string& diskPath)
{
    if (diskPath.empty()) {
        return g_emptyVfxSummary;
    }

    const auto writeTime = ReadVfxWriteTime(diskPath);
    const bool sameAsset = g_vfxSummaryCache.path == diskPath && g_vfxSummaryCache.writeTime == writeTime;
    if (sameAsset && g_vfxSummaryCache.summary.valid) {
        return g_vfxSummaryCache.summary;
    }

    // 失敗は覚えない。ホットリロードで型が戻ってもファイルは変わらないので、覚えると
    // «壊れた .vfx» の表示から抜け出せなくなる。ただし毎フレーム引き直すと展開と
    // ログを延々と繰り返すので、間隔だけ空ける。
    if (sameAsset && ImGui::GetTime() < g_vfxSummaryCache.nextRetryTime) {
        return g_vfxSummaryCache.summary;
    }

    g_vfxSummaryCache.path          = diskPath;
    g_vfxSummaryCache.writeTime     = writeTime;
    g_vfxSummaryCache.summary       = BuildVfxSummary(diskPath);
    g_vfxSummaryCache.nextRetryTime = ImGui::GetTime() + kVfxSummaryRetryInterval;
    return g_vfxSummaryCache.summary;
}

void DrawVfxAssetInspector(EditorContext& ctx, const std::string& diskPath)
{
    ImGui::TextDisabled("%s", LOCT("Type: VFX (Prefab)"));

    const bool inPrefabEdit = ctx.InPrefabEditMode();
    const bool playing      = ctx.playMode != nullptr && !ctx.playMode->IsInEditor();

    ImGui::BeginDisabled(playing);
    if (ImGui::Button(LOC("Open in Prefab Mode"), { -1.0f, 0.0f })) {
        OpArgs args;
        args.Set("path", diskPath);
        RunOperator(ctx, "asset.open", args);
    }
    ImGui::EndDisabled();

    if (playing) {
        widgets::NoteText(LOCT("Cannot be opened during Play (stop first)."));
    } else if (inPrefabEdit)
        // 編集中でも切り替えられる。今のプレハブは保存してから閉じる。
        widgets::NoteText(LOCT("Saves the current prefab and switches to this one."));
    else {
        widgets::NoteText(LOCT("Temporarily sets the current scene aside and plays this one. Tune the duration in VFX Timeline."));
    }

    const VfxAssetSummary& summary = GetVfxAssetSummary(diskPath);
    if (!summary.valid) {
        ImGui::Separator();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", loc::RuntimeText(summary.error.c_str()));
        return;
    }

    ImGui::SeparatorText(LOC("Playback"));
    if (summary.hasRoot) {
        ImGui::TextDisabled(LOCT("speed x%.2f / %s%s%s"), summary.rootSpeed,
                            summary.rootLoop ? LOCT("loop") : LOCT("one-shot"),
                            summary.rootPlayOnAwake ? LOCT(" / play on awake") : "",
                            summary.rootAutoDestroy ? LOCT(" / auto destroy") : "");
        if (summary.endless) {
            widgets::NoteText(LOCT("Duration: infinite (contains looping elements)"));
        } else
            ImGui::TextDisabled(LOCT("Duration: %s%s"), FormatVfxSeconds(summary.effectiveDuration).c_str(),
                                summary.authoredDuration > 0.0f ? LOCT(" (specified)") : LOCT(" (computed from children)"));
    } else {
        // ルートに VFXComponent が無いと VFXSystem が時刻を配らず、何も鳴らない。
        widgets::NoteText(LOCT("The root has no VFX component."), EditorTheme::Color(ThemeColor::Warning));
    }

    ImGui::SeparatorText(LOC("Layers"));
    if (summary.entries.empty()) {
        widgets::NoteText(LOCT("There are no child objects."));
        return;
    }

    constexpr ImGuiTableFlags kFlags =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("##VfxLayers", 3, kFlags)) {
        return;
    }

    ImGui::TableSetupColumn(LOC("Object"), ImGuiTableColumnFlags_WidthStretch, 0.45f);
    ImGui::TableSetupColumn(LOC("Type"), ImGuiTableColumnFlags_WidthStretch, 0.32f);
    ImGui::TableSetupColumn(LOC("Window"), ImGuiTableColumnFlags_WidthStretch, 0.23f);
    ImGui::TableHeadersRow();

    for (const VfxSummaryEntry& entry : summary.entries) {
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        if (entry.depth > 0) {
            ImGui::Indent(static_cast<float>(entry.depth) * 10.0f);
        }
        ImGui::TextUnformatted(entry.name.c_str());
        if (entry.depth > 0) {
            ImGui::Unindent(static_cast<float>(entry.depth) * 10.0f);
        }
        if (!entry.materialPath.empty() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", entry.materialPath.c_str());
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(entry.kind.c_str());
        if (entry.gpuRequested) {
            ImGui::SameLine();
            if (entry.gpuActive) {
                ImGui::TextDisabled("[GPU]");
            } else {
                // 黙って CPU へ落ちるのが GPU シミュレーションの主な事故なので、
                // 開く前に «どの設定で落ちたか» まで出す (ParticleGpuSimulation.hpp の趣旨)。
                ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "[CPU]");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(LOCT("GPU is requested but it runs on the CPU because of %s"),
                                      entry.gpuFallbackField.c_str());
            }
        }

        ImGui::TableSetColumnIndex(2);
        if (!entry.trigger.empty()) {
            ImGui::TextDisabled(LOCT("trigger: %s"), entry.trigger.c_str());
        } else if (entry.loop) {
            ImGui::TextDisabled(LOCT("%s - loop"), FormatVfxSeconds(entry.start).c_str());
        } else if (entry.hasWindow && entry.end > entry.start)
            ImGui::TextDisabled("%s - %s", FormatVfxSeconds(entry.start).c_str(),
                                FormatVfxSeconds(entry.end).c_str());
        else if (entry.hasWindow)
            // VFXElement の duration <= 0 は「ルートが終わるまで開いたまま」。
            ImGui::TextDisabled(LOCT("%s - root ends"), FormatVfxSeconds(entry.start).c_str());
        else {
            ImGui::TextDisabled("-");
        }
    }

    ImGui::EndTable();
}

} // namespace fbzz::editor
