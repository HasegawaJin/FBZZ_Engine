/// @file    ParticleEmitterModules.cpp
/// @brief   ParticleEmitter のモジュールスタック UI (Emission / Shape / Flows ほか)。
/// @author  Hasegawa Jin
/// @date    2026-07-15

#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Editor/VFX/ParticleEmitterModules.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/VFX/ParticleEditWidgets.hpp>
#include <Editor/VFX/ParticleMaterialFactory.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterPresets.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <imgui.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <unordered_map>

namespace fbzz::editor {
namespace {

/// @brief チェックボックス付き折りたたみモジュールヘッダー。
/// @brief enabled == nullptr のモジュールは常時有効でチェックボックスを出さない。
/// @brief 開いている間は PushID(name) が生きているため、モジュール間でフィールドラベルが重複しても安全。
/// @brief 必ず true を返した場合のみ EndModule() を呼ぶこと。
bool BeginModule(const char* name, bool* enabled, bool defaultOpen, bool& changed)
{
    ImGui::PushID(name);
    if (enabled) {
        changed |= ImGui::Checkbox("##module_en", enabled);
        ImGui::SameLine();
    }
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_AllowOverlap;
    if (defaultOpen) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }
    // 無効モジュールはヘッダー文字を落として「使われていない」ことを見せる
    const bool disabled = enabled && !*enabled;
    if (disabled) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    }
    const bool open = ImGui::CollapsingHeader(LOC(name), flags);
    if (disabled) {
        ImGui::PopStyleColor();
    }
    if (!open) {
        ImGui::PopID();
        return false;
    }
    ImGui::Indent(8.0f);
    return true;
}

const char* GpuFallbackLabel(scene::ParticleGpuFallbackReason reason)
{
    switch (reason) {
    case scene::ParticleGpuFallbackReason::LocalSpace:
        return LOCT("Local simulation space");
    case scene::ParticleGpuFallbackReason::Collision:
        return LOCT("Scene / plane collisions");
    case scene::ParticleGpuFallbackReason::Prewarm:
        return "Prewarm";
    case scene::ParticleGpuFallbackReason::Trail:
        return LOCT("Particle trails");
    case scene::ParticleGpuFallbackReason::SubEmitter:
        return LOCT("Sub emitters");
    case scene::ParticleGpuFallbackReason::SelfShadow:
        return LOCT("Material self shadow");
    case scene::ParticleGpuFallbackReason::SpeedModule:
        return LOCT("Color / size by speed");
    case scene::ParticleGpuFallbackReason::Light:
        return LOCT("Particle lights");
    default:
        return LOCT("Selected features");
    }
}

void EndModule()
{
    ImGui::Unindent(8.0f);
    ImGui::Spacing();
    ImGui::PopID();
}

} // namespace

/// @brief 流れ 1 本ぶんの編集。型によって意味のある項目だけを出す。
/// @note シーン FlowField とエミッター内蔵の流れの両方から呼ばれる共通 UI。
/// @note 別々に実装すると欄の食い違いが起きる。
bool DrawFlowFieldSettings(scene::FlowFieldSettings& force, EditorContext& ctx,
                                    bool showSpace)
{
    using Type  = scene::FlowFieldType;
    using Space = scene::FlowFieldSpace;

    // 添字 = FlowFieldType の値。5 は欠番 (型を持たない) なので選択肢へ出さない。
    static const char* kTypeLabels[] = {
        "Uniform (constant flow)", "Sink", "Source", "Vortex", "Curl (turbulence)",
        "", "Baked Field"
    };
    static_assert(static_cast<int>(std::size(kTypeLabels)) == scene::kFlowFieldTypeMaxValue + 1,
                  "Add a label when adding a flow type");
    static const Type kSelectableTypes[] = {
        Type::Uniform, Type::Sink, Type::Source, Type::Vortex, Type::Curl, Type::Baked
    };

    bool changed = false;
    changed |= ImGui::Checkbox(LOC("Enabled"), &force.enabled);

    {
        const char* preview = LOCT(kTypeLabels[static_cast<int>(force.fieldType)]);
        if (ImGui::BeginCombo(LOC("Type"), preview)) {
            for (Type candidate : kSelectableTypes) {
                const bool selected = force.fieldType == candidate;
                if (ImGui::Selectable(LOC(kTypeLabels[static_cast<int>(candidate)]), selected)
                    && !selected) {
                    // direction は Uniform では流れの向き、Vortex では回転軸を兼ねる。既定の
                    // (1,0,0) は風にしか合わず、そのまま Vortex にすると軸が寝た «ローラー» になる。
                    if (candidate == Type::Vortex) {
                        force.direction = { 0.0f, 1.0f, 0.0f };
                    }
                    force.fieldType = candidate;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
    }
    const bool needsOrigin = force.fieldType == Type::Sink || force.fieldType == Type::Source
                          || force.fieldType == Type::Vortex  || force.fieldType == Type::Baked;
    if (showSpace && needsOrigin) {
        int spaceValue = static_cast<int>(force.space);
        static const char* kSpaceLabels[] = { "World", "Follow Emitter" };
        if (widgets::ItemCombo(LOC("Space"), &spaceValue, kSpaceLabels, 2)) {
            force.space = static_cast<Space>(spaceValue);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Follow Emitter = the origin and orientation follow the emitter.\n"
                              "Use it for vortices and suction. Leave turbulence as World."));
    }

    const char* speedLabel = force.fieldType == Type::Baked ? LOCT("Field Scale") : "Speed [m/s]";
    changed |= ImGui::DragFloat(speedLabel, &force.strength, 0.05f, -1000.0f, 1000.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(force.fieldType == Type::Baked
            ? LOCT("Dimensionless multiplier applied to the baked field values [m/s].")
            : LOCT("How the medium is moving at that point [m/s].\n"
              "How much particles ride along is decided by the emitter's Flow Coupling."));
    }

    if (force.fieldType == Type::Uniform || force.fieldType == Type::Vortex)
        changed |= widgets::DragVec3(force.fieldType == Type::Vortex ? "Axis" : "Direction",
                                     force.direction, 0.01f);
    if (!showSpace && force.fieldType == Type::Uniform) {
        changed |= ImGui::DragFloat(LOC("Water Swell Amplitude [m]"), &force.waterSwellAmplitude, 0.02f, 0.0f, 3.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("0 disables it. Adds a swell traveling in the XZ direction of Direction to the water surface within the radius."));
        }
        changed |= ImGui::DragFloat(LOC("Water Swell Wavelength [m]"), &force.waterSwellWavelength, 0.2f, 2.0f, 1000.0f);
    }
    if (force.fieldType == Type::Vortex) {
        if (!showSpace) {
            changed |= ImGui::DragFloat(LOC("Water Vortex Depth [m]"), &force.waterSwellAmplitude, 0.05f, 0.0f, 24.0f);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("0 is an ordinary vortex. Positive values create a depression and spiral waves on the water surface."));
            }
            changed |= ImGui::DragFloat(LOC("Water Spiral Spacing [m]"), &force.waterSwellWavelength, 0.2f, 2.0f, 1000.0f);
        }
        const float axisLength = force.direction.Length();
        const float upright = axisLength > 1.0e-4f ? std::abs(force.direction.y) / axisLength : 0.0f;
        if (upright < scene::kWaterVortexUprightDot)
            widgets::NoteText(LOCT("The axis is lying down. Only a nearly vertical vortex can carve a whirlpool (hole) in the water surface.\n"
                                "Set Axis to (0, 1, 0) to dig one (the GameObject rotation also counts)."));
    }

    if (force.fieldType != Type::Baked) {
        changed |= ImGui::DragFloat(LOC("Radius [m]"), &force.radius, 0.05f, 0.0f, 1000.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("0 = no falloff, affects everything.\n"
                              "The scene-wide \"ambient flow\" lives in Scene Environment."));
        if (force.radius > 0.0f) {
            changed |= ImGui::DragFloat(LOC("Falloff Power"), &force.falloffPower, 0.01f, 0.01f, 16.0f);
        }
    }

    if (force.fieldType == Type::Curl) {
        changed |= ImGui::DragFloat(LOC("Noise Frequency [1/m]"), &force.noiseFrequency, 0.01f, 0.001f, 100.0f);
        changed |= ImGui::DragFloat(LOC("Noise Scroll Speed"), &force.noiseSpeed, 0.01f, -100.0f, 100.0f);
    }

    if (force.fieldType == Type::Baked) {
        changed |= widgets::AssetPathField("Field", force.vectorFieldPath, ".png,.fga",
                                           ctx.projectRoot);
        changed |= widgets::DragVec3("Extents [m]", force.vectorFieldExtents, 0.05f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("World dimension (radius) onto which the baked field is mapped.\n"
                              "The same single field can be reused for a \"room-filling vortex\" and a \"palm-sized vortex\"."));
        if (force.vectorFieldPath.empty()) {
            widgets::NoteText(LOCT("No Baked Field is set, so this flow does nothing."));
        } else
            ImGui::TextDisabled(LOCT("Works in both CPU and GPU simulation\n"
                                "(up to %u resident fields)."),
                                asset::VelocityFieldAtlas::kMaxTiles);
    }
    return changed;
}

/// @brief 流れのリスト。追加・削除を持つ。エミッター内蔵の流れとシーンの場が共用する。
bool DrawFlowFieldList(std::vector<scene::FlowFieldSettings>& forces,
                               EditorContext& ctx, bool showSpace)
{
    using Type = scene::FlowFieldType;
    // 添字 = FlowFieldType の値。5 は欠番。
    static const char* kShortNames[] = {
        "Uniform (constant flow)", "Sink", "Outflow", "Vortex", "Curl (turbulence)", "", "Baked Field"
    };
    static const Type kAddableTypes[] = {
        Type::Uniform, Type::Sink, Type::Source, Type::Vortex, Type::Curl, Type::Baked
    };

    bool changed = false;
    int removeIndex = -1;
    for (std::size_t index = 0; index < forces.size(); ++index) {
        ImGui::PushID(static_cast<int>(index));
        auto& force = forces[index];
        char header[96];
        std::snprintf(header, sizeof(header), "%zu. %s###force", index,
                      LOCT(kShortNames[static_cast<int>(force.fieldType)]));
        const bool open = ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen
                                                  | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 18.0f);
        if (ImGui::SmallButton("x")) {
            removeIndex = static_cast<int>(index);
        }
        if (open) {
            changed |= DrawFlowFieldSettings(force, ctx, showSpace);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeIndex >= 0) {
        forces.erase(forces.begin() + removeIndex);
        changed = true;
    }

    if (ImGui::Button(LOC("Add Flow"))) {
        ImGui::OpenPopup("add_force");
    }
    if (ImGui::BeginPopup("add_force")) {
        for (Type type : kAddableTypes) {
            if (!ImGui::MenuItem(LOC(kShortNames[static_cast<int>(type)]))) {
                continue;
            }
            // EnsureLocalForce は «同じ型が既にあれば足さない»。ここでは «2 本目の Uniform» を
            // 作れる必要がある (別方向の流れ、別半径の吸い込み) ので直接足す。
            scene::FlowFieldSettings force;
            force.fieldType = type;
            force.radius = 0.0f;
            if (type == Type::Vortex) {
                force.direction = { 0.0f, 1.0f, 0.0f };
            }
            if (type == Type::Vortex || type == Type::Source || type == Type::Sink) {
                force.space = scene::FlowFieldSpace::Emitter;
            }
            forces.push_back(force);
            changed = true;
        }
        ImGui::EndPopup();
    }
    if (forces.empty()) {
        widgets::NoteText(LOCT("There is no flow. Particles fly only by initial velocity and gravity."));
    }
    return changed;
}

/// @brief シーン内の ParticleEmitter 持ち GameObject 名から選ぶ SubEmitter 用コンボ。
bool SubEmitterCombo(const char* label, std::string& target, EditorContext& ctx)
{
    bool changed = false;
    const char* preview = target.empty() ? "(None)" : target.c_str();
    if (!ImGui::BeginCombo(label, preview)) {
        return false;
    }
    if (ImGui::Selectable(LOC("(None)"), target.empty()) && !target.empty()) {
        target.clear();
        changed = true;
    }
    if (ctx.activeScene) {
        for (auto& go : ctx.activeScene->GameObjects()) {
            if (!go.GetComponent<scene::ParticleEmitter>()) {
                continue;
            }
            const bool selected = target == go.name;
            // 同名の GameObject は珍しくないので、名前ではなく実体で ID を分ける。
            ImGui::PushID(&go);
            if (ImGui::Selectable(go.name.c_str(), selected) && !selected) {
                target = go.name;
                changed = true;
            }
            ImGui::PopID();
        }
    }
    ImGui::EndCombo();
    return changed;
}

namespace {

/// @brief Shape のプレビュー付き 2D ギズモ。ドラッグで半径 / Extents を直接編集できる。
bool DrawShapeGizmo(scene::ParticleEmitterSettings& pe)
{
    bool changed = false;
    const ImVec2 gizmoSize(180.0f, 120.0f);
    ImGui::InvisibleButton("##shape_gizmo", gizmoSize);
    const ImVec2 gizmoMin = ImGui::GetItemRectMin();
    const ImVec2 gizmoMax = ImGui::GetItemRectMax();
    const ImVec2 center((gizmoMin.x + gizmoMax.x) * 0.5f, (gizmoMin.y + gizmoMax.y) * 0.5f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(gizmoMin, gizmoMax, IM_COL32(24, 28, 36, 255), 3.0f);
    draw->AddLine({ center.x - 70.0f, center.y }, { center.x + 70.0f, center.y }, IM_COL32(90, 90, 100, 255));
    draw->AddLine({ center.x, center.y - 45.0f }, { center.x, center.y + 45.0f }, IM_COL32(90, 90, 100, 255));
    if (pe.shape == scene::ParticleEmitterShape::Sphere) {
        draw->AddCircle(center, (std::min)(pe.sphereRadius * 35.0f, 55.0f), IM_COL32(80, 190, 255, 255), 32, 2.0f);
    } else if (pe.shape == scene::ParticleEmitterShape::Box) {
        const ImVec2 ext((std::min)(pe.boxExtents.x * 25.0f, 70.0f), (std::min)(pe.boxExtents.y * 25.0f, 45.0f));
        draw->AddRect({ center.x - ext.x, center.y - ext.y }, { center.x + ext.x, center.y + ext.y },
                      IM_COL32(120, 230, 150, 255), 0.0f, 0, 2.0f);
    } else if (pe.shape == scene::ParticleEmitterShape::Cone) {
        const float radius = (std::min)(pe.coneRadius * 25.0f, 55.0f);
        draw->AddTriangle({ center.x, center.y - 40.0f }, { center.x - radius, center.y + 40.0f },
                          { center.x + radius, center.y + 40.0f }, IM_COL32(255, 190, 80, 255), 2.0f);
    } else {
        draw->AddCircleFilled(center, 4.0f, IM_COL32(255, 220, 100, 255));
    }
    const bool resizable = pe.shape == scene::ParticleEmitterShape::Sphere
        || pe.shape == scene::ParticleEmitterShape::Cone || pe.shape == scene::ParticleEmitterShape::Box;
    if (resizable && ImGui::IsItemActive()) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        if (delta.x != 0.0f || delta.y != 0.0f) {
            changed = true;
        }
        if (pe.shape == scene::ParticleEmitterShape::Sphere) {
            pe.sphereRadius = (std::max)(0.0f, pe.sphereRadius + delta.x * 0.01f);
        } else if (pe.shape == scene::ParticleEmitterShape::Cone) {
            pe.coneRadius = (std::max)(0.0f, pe.coneRadius + delta.x * 0.01f);
        } else if (pe.shape == scene::ParticleEmitterShape::Box) {
            pe.boxExtents.x = (std::max)(0.0f, pe.boxExtents.x + delta.x * 0.01f);
            pe.boxExtents.y = (std::max)(0.0f, pe.boxExtents.y - delta.y * 0.01f);
        }
    }
    if (resizable && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Drag to resize the emitter shape. Box shows local X/Y half extents."));
    }
    return changed;
}

/// @brief モジュールを «オフ» にしたときに捨てられる値の控え (編集セッション限定、保存しない)。
/// @note Noise/Collision は専用の有効フラグを持たず、強度・モードの値自体を «有効/無効» として
/// @note 扱う。オフにすると値が消えるため、ここに控えて再度オンにしたとき復元する。
template<typename T>
[[nodiscard]] T& RememberedModuleValue(const void* key, T fallback)
{
    static std::unordered_map<const void*, T> remembered;
    const auto [it, inserted] = remembered.try_emplace(key, fallback);
    return it->second;
}

} // namespace

void DrawParticleEmitterPlaybackButtons(scene::ParticleEmitter& emitter)
{
    if (ImGui::Button(emitter.settings.playing ? LOC("Pause emission") : LOC("Play emission"))) {
        if (emitter.settings.playing) {
            emitter.Pause();
        } else {
            emitter.Play();
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Toggles new emission; live particles continue. Preview speed 0 freezes the simulation."));
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Replay"))) {
        emitter.Play(true);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Clear particles and restart delay, bursts and random seed for a repeatable preview."));
    }
    if (ImGui::Button(LOC("Stop"))) {
        emitter.Stop();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Stop new emission and discard queued bursts. Live particles finish their lifetime."));
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Clear"))) {
        emitter.ClearParticles();
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Burst 10"))) {
        emitter.Burst(10);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Queue up to 10 particles within Max Particles, even when emission is stopped."));
    }
    emitter.runtime.editorTimeScale = emitter.GetEditorTimeScale(Time::frameCount);
    ImGui::SliderFloat(LOC("Preview speed"), &emitter.runtime.editorTimeScale, 0.0f, 2.0f, "%.2fx");
    emitter.runtime.editorTimeScaleFrame = Time::frameCount;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Runtime preview only. 0 freezes simulation; 1 is real time. Resumes when this inspector closes."));
    }
}

bool DrawParticleEmitterModules(scene::ParticleEmitterSettings& emitter, EditorContext& ctx,
                                scene::ParticleEmitter* liveEmitter)
{
    // 実体が無い (VFX グラフのノードを編集している) ときは、再生状態のリセットを捨て先へ流す。
    // 分岐を書かずに済ませることで、以降のモジュール実装が実体の有無を意識しなくてよくなる。
    scene::ParticleRuntime discardedRuntime;
    scene::ParticleRuntime& runtime =
        liveEmitter != nullptr ? liveEmitter->runtime : discardedRuntime;
    bool changed = false;
    ImGui::PushID(&emitter);
    if (liveEmitter) {
        DrawParticleEmitterPlaybackButtons(*liveEmitter);
    }

    // GPU 縮退の判定にはマテリアルの自己影設定も使う。
    // 実体の有無に関わらず同じ答えを出すため、runtime の解決結果ではなく素材から直接読む。
    const auto look = ResolveParticleMaterialSettings(emitter.materialPath);

    const auto fallback = scene::GetParticleGpuFallbackReason(emitter, look.get());
    ImGui::TextDisabled(LOCT("Effective simulation: %s"), fallback == scene::ParticleGpuFallbackReason::None ? "GPU" : "CPU");
    if (fallback != scene::ParticleGpuFallbackReason::None && fallback != scene::ParticleGpuFallbackReason::NotRequested) {
        ImGui::TextColored({1.0f, 0.65f, 0.3f, 1.0f}, LOCT("CPU fallback: %s"), GpuFallbackLabel(fallback));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", scene::ParticleGpuFallbackDescription(fallback));
        }
    }
    enum class Section { EMISSION, MOTION, APPEARANCE, RENDERING, BUDGET };
    Section section = Section::EMISSION;
    if (ImGui::BeginTabBar("ParticleAuthoring", ImGuiTabBarFlags_FittingPolicyScroll)) {
        const char* labels[] = {"Emission + Shape", "Motion", "Color + Size", "Rendering", "Budget"};
        for (int index = 0; index < 5; ++index) {
            if (ImGui::BeginTabItem(LOC(labels[index]))) {
                section = static_cast<Section>(index);
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }

    // Presets: よく使う見た目のワンクリック設定
    if (section == Section::EMISSION && BeginModule("Presets", nullptr, false, changed)) {
        static int selectedPreset = 0;
        const auto presets = asset::ParticleEmitterPresets();
        if (ImGui::BeginCombo(LOC("Starter"), LOCT(presets[static_cast<std::size_t>(selectedPreset)].name.data()))) {
            for (std::size_t index = 0; index < presets.size(); ++index) {
                if (ImGui::Selectable(LOC(presets[index].name.data()), selectedPreset == static_cast<int>(index))) {
                    selectedPreset = static_cast<int>(index);
                }
            }
            ImGui::EndCombo();
        }
        widgets::TextWrapped("%s", LOCT(presets[static_cast<std::size_t>(selectedPreset)].description.data()));
        widgets::NoteText(LOCT("Replaces effect settings and material. Keeps your random seed and enabled state."));
        if (ImGui::Button(LOC("Apply starter + replay"))) {
            asset::ApplyParticleEmitterPreset(emitter, presets[static_cast<std::size_t>(selectedPreset)].id);
            if (liveEmitter) {
                liveEmitter->ResetPlayback();
                runtime.loadedMaterialPath.clear();
                runtime.loadedTexturePath.clear();
                runtime.texture = {};
            }
            changed = true;
        }
        EndModule();
    }


    // Main: 初期値・再生設定・シミュレーション方式
    if (section == Section::EMISSION && BeginModule("Main", nullptr, true, changed)) {
        changed |= ImGui::DragFloat(LOC("Duration [s]"), &emitter.duration, 0.05f, 0.0f, 300.0f);
        changed |= ImGui::Checkbox(LOC("Loop"), &emitter.loop);
        ImGui::SameLine();
        changed |= ImGui::Checkbox(LOC("Clear at duration end"), &emitter.clearOnStop);
        changed |= ImGui::DragFloat(LOC("Start Delay [s]"), &emitter.startDelay, 0.05f, 0.0f, 300.0f);
        changed |= ImGui::DragFloat(LOC("Lifetime [s]"), &emitter.lifetime, 0.05f, 0.1f, 30.0f);
        changed |= ImGui::DragFloat(LOC("Lifetime Random [0..1]"), &emitter.lifetimeRandom, 0.01f, 0.0f, 1.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Lifetime x (1 +/- this ratio), sampled at birth. Existing particles retain their spawn lifetime."));
        }

        if (ImGui::InputScalar("Random Seed", ImGuiDataType_U32, &emitter.randomSeed)) {
            runtime.randomState = emitter.randomSeed != 0 ? emitter.randomSeed : 1;
            runtime.emitAccum = 0.0f;
            changed = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Unsigned 32-bit seed. 0 uses seed 1. Replay repeats the same random sequence."));
        }

        const char* simItems[] = { "CPU", "GPU" };
        int sim = static_cast<int>(emitter.simulationMode);
        if (widgets::ItemCombo(LOC("Simulation"), &sim, simItems, 2)) {
            emitter.simulationMode = static_cast<scene::ParticleSimulationMode>(sim);
            runtime.gpuClearPending = true;
            changed = true;
        }
        const char* spaceItems[] = { "World", "Local" };
        int simulationSpace = static_cast<int>(emitter.simulationSpace);
        if (widgets::ItemCombo(LOC("Simulation Space"), &simulationSpace, spaceItems, 2)) {
            emitter.simulationSpace = static_cast<scene::ParticleSimulationSpace>(simulationSpace);
            // Local Space は CPU のみ対応 (GPU CS はワールド固定レイアウトのため)
            if (emitter.simulationSpace == scene::ParticleSimulationSpace::Local) {
                emitter.simulationMode = scene::ParticleSimulationMode::Cpu;
            }
            runtime.gpuClearPending = true;
            changed = true;
        }
        EndModule();
    }

    // Emission: 連続レート・距離レート・Burst
    if (section == Section::EMISSION && BeginModule("Emission", nullptr, true, changed)) {
        changed |= ImGui::DragFloat(LOC("Rate over Time [particles/s]"), &emitter.emitRate, 1.0f, 0.0f, 10000.0f);
        changed |= ImGui::DragFloat(LOC("Rate over Distance [particles/m]"), &emitter.rateOverDistance, 0.1f, 0.0f, 10000.0f);
        if (ImGui::Checkbox(LOC("Prewarm"), &emitter.prewarm)) {
            runtime.prewarmed = false;
            runtime.prewarmSpawnPending = 0;
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Spawns particles in steady state from the start when looping"));
        }

        changed |= ImGui::Checkbox(LOC("Rate envelope"), &emitter.useEmitRateCurve);
        if (emitter.useEmitRateCurve) {
            changed |= widgets::CurveEditor("Rate multiplier", emitter.emitRateCurve, 4.0f, 96.0f, &ctx.projectRoot);
            widgets::NoteText(LOCT("X = cycle time / Duration. Multiplies time emission; distance and bursts are independent."));
        }
        if (emitter.prewarm && !emitter.loop) {
            widgets::NoteText(LOCT("Prewarm applies to looping emitters only."));
        }

        ImGui::SeparatorText(LOC("Bursts"));
        widgets::NoteText(LOCT("Times are measured from the start of each emission cycle."));
        if (ImGui::SmallButton(LOC("+ Add Burst"))) {
            emitter.bursts.push_back({});
            changed = true;
        }
        int removeBurst = -1;
        for (size_t i = 0; i < emitter.bursts.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            char header[32];
            std::snprintf(header, sizeof(header), LOCT("Burst %d"), static_cast<int>(i) + 1);
            ImGui::SeparatorText(header);
            changed |= ImGui::DragFloat(LOC("Time [s]"), &emitter.bursts[i].time, 0.01f, 0.0f, 300.0f);
            changed |= ImGui::DragInt(LOC("Count"), &emitter.bursts[i].count, 1, 0, 100000);
            changed |= ImGui::DragInt(LOC("Cycles"), &emitter.bursts[i].cycles, 1, 1, 1000);
            changed |= ImGui::DragFloat(LOC("Interval [s]"), &emitter.bursts[i].interval, 0.01f, 0.0f, 300.0f);
            changed |= ImGui::DragFloat(LOC("Probability"), &emitter.bursts[i].probability, 0.01f, 0.0f, 1.0f);
            if (ImGui::SmallButton(LOC("Remove"))) {
                removeBurst = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        if (removeBurst >= 0) {
            emitter.bursts.erase(emitter.bursts.begin() + removeBurst);
            changed = true;
        }
        EndModule();
    }

    // Shape: 発生形状と初速
    if (section == Section::EMISSION && BeginModule("Shape", nullptr, false, changed)) {
        const char* shapeItems[] = { "Point", "Sphere", "Cone", "Box", "Mesh Surface (FBX)" };
        int shape = static_cast<int>(emitter.shape);
        if (widgets::ItemCombo(LOC("Shape"), &shape, shapeItems, 5)) {
            emitter.shape = static_cast<scene::ParticleEmitterShape>(shape);
            changed = true;
        }
        if (emitter.shape == scene::ParticleEmitterShape::Sphere) {
            changed |= ImGui::DragFloat(LOC("Sphere Radius [m]"), &emitter.sphereRadius, 0.01f, 0.0f, 100.0f);
        }
        if (emitter.shape == scene::ParticleEmitterShape::Cone) {
            changed |= ImGui::DragFloat(LOC("Cone Half Angle [deg]"), &emitter.coneAngleDegrees, 0.1f, 0.0f, 180.0f);
            changed |= ImGui::DragFloat(LOC("Cone Radius [m]"), &emitter.coneRadius, 0.01f, 0.0f, 100.0f);
        }
        if (emitter.shape == scene::ParticleEmitterShape::Box) {
            changed |= widgets::DragVec3("Box Half Extents [m]", emitter.boxExtents, 0.01f, 0.0f, 1000.0f);
        }
        if (emitter.shape == scene::ParticleEmitterShape::MeshSurface) {
            if (widgets::AssetPathField("Shape Model", emitter.meshShapePath, ".fbx,.fzasset,.obj,.gltf,.glb", ctx.projectRoot)) {
                runtime.loadedMeshShapePath.clear();
                runtime.loadedMeshShapeIndex = -2;
                runtime.meshShapeVertices.clear();
                runtime.meshShapeTriangles.clear();
                changed = true;
            }
            if (ImGui::DragInt(LOC("Shape Mesh Index"), &emitter.meshShapeIndex, 1, -1, 1024)) {
                runtime.loadedMeshShapeIndex = -2;
                runtime.meshShapeVertices.clear();
                runtime.meshShapeTriangles.clear();
                changed = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", LOCT("-1 uses every sub-mesh from the FBX"));
            }
            changed |= ImGui::DragFloat(LOC("Shape Scale"), &emitter.meshShapeScale, 0.001f, 0.0001f, 1000.0f);
            changed |= ImGui::Checkbox(LOC("Follow Skinned Animation"), &emitter.meshShapeFollowSkinnedAnimation);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", LOCT("Uses the Animator on this GameObject to deform particle spawn points"));
            }
            changed |= ImGui::DragFloat(LOC("Normal Velocity"), &emitter.meshShapeNormalVelocity, 0.01f, -100.0f, 100.0f);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", LOCT("Initial speed along the surface normal (m/s). Negative pulls inward"));
            }
        }

        ImGui::SeparatorText(LOC("Initial Velocity"));
        changed |= widgets::DragVec3("Emit Offset [m]", emitter.emitPosition);
        changed |= widgets::DragVec3("Emit Velocity [m/s]", emitter.emitVelocity);
        changed |= ImGui::DragFloat(LOC("Velocity Spread [m/s]"), &emitter.velocitySpread, 0.01f, 0.0f, 20.0f);

        changed |= DrawShapeGizmo(emitter);
        EndModule();
    }

    if (section == Section::MOTION && BeginModule("Acceleration + Flow Coupling", nullptr, true, changed)) {
        // 重力と結合係数は «流れ» ではないのでリストに入らない。最も触る 2 つなので
        // Motion へ直に出す。
        changed |= widgets::DragVec3("Acceleration [m/s^2]", emitter.gravity, 0.05f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Acceleration applied to particles only [m/s^2].\n"
                              "Separate from physics gravity (ProjectSettings); it sets how they fall visually."));
        changed |= ImGui::DragFloat(LOC("Flow Coupling [1/s]"), &emitter.flowCoupling, 0.01f, 0.0f, 100.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("How much particles ride the flow. v += (flow velocity - v) * this value * dt.\n"
                              "The larger it is, the faster they ride the flow; 0 ignores the flow completely.\n"
                              "Same slot and unit as the old Velocity Damping."));
        changed |= ImGui::SliderFloat(LOC("Inherit Velocity"), &emitter.inheritVelocity, 0.0f, 1.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Adds a fraction of emitter world velocity at birth. Local simulation already follows the emitter."));
        }
        if (emitter.inheritVelocity > 0.0f && emitter.simulationSpace == scene::ParticleSimulationSpace::Local) {
            widgets::NoteText(LOCT("Inherit Velocity is ignored in Local simulation space."));
        }
        EndModule();
    }

    // Velocity over Lifetime: 寿命に沿った速度スケールカーブ
    if (section == Section::MOTION && BeginModule("Velocity over Lifetime", &emitter.useVelocityCurve, false, changed)) {
        if (emitter.useVelocityCurve) {
            changed |= widgets::CurveEditor("Speed Multiplier", emitter.velocityCurve, 10.0f, 96.0f, &ctx.projectRoot);
        } else {
            widgets::NoteText(LOCT("Enable the checkbox to scale particle speed over lifetime."));
        }
        EndModule();
    }

    // Size over Lifetime: カーブ or べき乗フォールバック
    if (section == Section::APPEARANCE && BeginModule("Size over Lifetime", &emitter.useSizeCurve, true, changed)) {
        changed |= ImGui::DragFloat(LOC("Size Start [m]"), &emitter.sizeStart, 0.005f, 0.0f, 10.0f);
        changed |= ImGui::DragFloat(LOC("Size End [m]"), &emitter.sizeEnd, 0.005f, 0.0f, 10.0f);
        changed |= widgets::DragVec3("Size Axis Scale", emitter.sizeAxisScale, 0.01f, 0.0f, 100.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Size multiplier per axis. X<Y is tall (rising flame), X>Y is flat (shockwave).\n"
                              "Billboard uses only XY; Mesh Particle also uses Z."));
        if (ImGui::SmallButton(LOC("Uniform##SizeAxis"))) {
            emitter.sizeAxisScale = { 1, 1, 1 };
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Tall##SizeAxis"))) {
            emitter.sizeAxisScale = { 0.5f, 2.0f, 1 };
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Flat##SizeAxis"))) {
            emitter.sizeAxisScale = { 2.0f, 0.4f, 1 };
            changed = true;
        }

        if (emitter.useSizeCurve) {
            changed |= widgets::CurveEditor("Size (Start -> End blend)", emitter.sizeCurve, 1.0f, 96.0f, &ctx.projectRoot);
        } else {
            // カーブ無効時は Start->End の補間カーブ形状をべき乗で調整する既定動作
            changed |= ImGui::DragFloat(LOC("Size Curve Power"), &emitter.sizeCurvePower, 0.01f, 0.01f, 10.0f);
            widgets::NoteText(LOCT("pow(t, power) blend. Enable the checkbox for a custom curve."));
        }
        EndModule();
    }

    // Color over Lifetime: グラデーション or べき乗フォールバック
    if (section == Section::APPEARANCE && BeginModule("Color over Lifetime", &emitter.useColorGradient, true, changed)) {
        changed |= ImGui::SliderFloat(LOC("Color Variation"), &emitter.colorVariation, 0.0f, 1.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Varies RGB independently per particle.\n"
                              "Prevents particles of the same color from looking like a flat fill,\n"
                              "and gives flames and sparks brightness and slight hue variation."));

        if (!emitter.useColorGradient || (emitter.trail.trailEnabled && emitter.trail.trailRibbon)) {
            float cs[4] = { emitter.colorStart.x, emitter.colorStart.y, emitter.colorStart.z, emitter.colorStart.w };
            if (ImGui::ColorEdit4(LOC("Color Start"), cs)) {
                emitter.colorStart = { cs[0], cs[1], cs[2], cs[3] };
                changed = true;
            }
            float ce[4] = { emitter.colorEnd.x, emitter.colorEnd.y, emitter.colorEnd.z, emitter.colorEnd.w };
            if (ImGui::ColorEdit4(LOC("Color End"), ce)) {
                emitter.colorEnd = { ce[0], ce[1], ce[2], ce[3] };
                changed = true;
            }

            if (emitter.useColorGradient) {
                widgets::NoteText(LOCT("Start / End colors apply to the ribbon only; particles use the gradient."));
            }
        }
        if (emitter.useColorGradient) {
            changed |= widgets::GradientEditor("Color Gradient", emitter.colorGradient, &ctx.projectRoot);
            if (emitter.blackbodyEnabled)
                widgets::NoteText(LOCT("Blackbody enabled: RGB is generated from the color temperature, so the RGB here is not used (only alpha is effective)"), { 1.0f, 0.78f, 0.35f, 1.0f });
        } else {
            changed |= ImGui::DragFloat(LOC("Color Curve Power"), &emitter.colorCurvePower, 0.01f, 0.01f, 10.0f);
            widgets::NoteText(LOCT("Start/End color blend. Enable the checkbox for a gradient."));
        }
        EndModule();
    }

    if (section == Section::APPEARANCE && BeginModule("Color + Size by Speed", nullptr, false, changed)) {
        changed |= ImGui::Checkbox(LOC("Size by speed"), &emitter.useSpeedSizeCurve);
        changed |= ImGui::Checkbox(LOC("Color by speed"), &emitter.useSpeedColorGradient);
        if (emitter.useSpeedSizeCurve || emitter.useSpeedColorGradient) {
            changed |= ImGui::DragFloat(LOC("Speed range [m/s]"), &emitter.speedRange, 0.05f, 0.001f, 1000.0f);
            widgets::NoteText(LOCT("X = speed / range, clamped to 0..1. Multiplies the lifetime result. CPU simulation."));
            if (emitter.useSpeedSizeCurve) {
                changed |= widgets::CurveEditor("Size multiplier", emitter.speedSizeCurve, 4.0f, 96.0f, &ctx.projectRoot);
            }
            if (emitter.useSpeedColorGradient) {
                changed |= widgets::GradientEditor("Speed tint", emitter.speedColorGradient, &ctx.projectRoot);
            }
        }
        EndModule();
    }

    if (section == Section::APPEARANCE && BeginModule("Blackbody (Temperature)", &emitter.blackbodyEnabled, false, changed)) {
        if (emitter.blackbodyEnabled) {
            if (!emitter.useColorGradient)
                widgets::NoteText(LOCT("Enable Color over Lifetime (alpha is held by the gradient)"), { 1.0f, 0.78f, 0.35f, 1.0f });
            changed |= widgets::CurveEditor("Temperature (K)", emitter.temperatureCurve, 3000.0f, 96.0f, &ctx.projectRoot);
            widgets::NoteText(LOCT("Flame 1000-1600K / molten iron 1800K / detonation flash 3000K+ / lightning 20000K"));
            changed |= ImGui::DragFloat(LOC("Reference (K)"), &emitter.blackbodyReferenceTemperature,
                                        10.0f, 500.0f, 12000.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("At this temperature the brightness matches Intensity.\n"
                                  "Luminance is proportional to T^4, so parts hotter than this glow white-hot in HDR,\n"
                                  "and cooler parts sink darker while keeping their saturation."));
            changed |= ImGui::DragFloat(LOC("Intensity"), &emitter.blackbodyIntensity, 0.01f, 0.0f, 100.0f);
            // 実際に焼き込まれる色を出す。数値だけでは温度と見た目が結び付かない。
            scene::RefreshParticleRuntimeGradient(emitter, runtime);
            ImGui::TextDisabled("%s", LOCT("Baked"));
            ImGui::SameLine();
            for (uint32_t i = 0; i < runtime.runtimeGradient.keyCount; ++i) {
                if (i > 0) {
                    ImGui::SameLine();
                }
                const auto& color = runtime.runtimeGradient.keys[i].color;
                ImGui::PushID(static_cast<int>(i));
                ImGui::ColorButton("##baked",
                    ImVec4(color.x, color.y, color.z, 1.0f),
                    ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                    ImVec2(28.0f, 16.0f));
                ImGui::PopID();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(LOCT("t=%.2f  %.0fK  rgb(%.2f, %.2f, %.2f)"),
                        runtime.runtimeGradient.keys[i].time,
                        emitter.temperatureCurve.Evaluate(runtime.runtimeGradient.keys[i].time),
                        color.x, color.y, color.z);
                }
            }
        }
        EndModule();
    }

    // Rotation over Lifetime
    if (section == Section::MOTION && BeginModule("Rotation over Lifetime", nullptr, false, changed)) {
        changed |= ImGui::Checkbox(LOC("Random Start Rotation"), &emitter.randomStartRotation);
        changed |= ImGui::DragFloat(LOC("Angular Velocity Min [rad/s]"), &emitter.angularVelocityMin, 0.01f, -100.0f, 100.0f);
        changed |= ImGui::DragFloat(LOC("Angular Velocity Max [rad/s]"), &emitter.angularVelocityMax, 0.01f, -100.0f, 100.0f);
        changed |= ImGui::Checkbox(LOC("Use Rotation Curve"), &emitter.useRotationCurve);
        if (emitter.useRotationCurve) {
            changed |= widgets::CurveEditor("Spin Multiplier", emitter.rotationCurve, 2.0f, 96.0f, &ctx.projectRoot);
            widgets::NoteText(LOCT("Time multiplier for angular velocity. A high start and 0 at the end gives debris that \"starts spinning vigorously and then stops\"."));
        }
        EndModule();
    }

    // Drag over Lifetime: flowCoupling への時間倍率
    if (section == Section::MOTION && BeginModule("Drag over Lifetime", &emitter.useDragCurve, false, changed)) {
        if (emitter.useDragCurve) {
            changed |= widgets::CurveEditor("Drag Multiplier", emitter.dragCurve, 4.0f, 96.0f, &ctx.projectRoot);
            widgets::NoteText(LOCT("Multiplies the emitter's Flow Coupling. A higher second half makes air resistance suddenly take effect after the burst."));
        } else {
            widgets::NoteText(LOCT("Enable to modulate Flow Coupling over lifetime."));
        }
        EndModule();
    }

    // Flows: 内蔵の流れ (乱流・渦・湧き出し・焼いた場)
    if (section == Section::MOTION && BeginModule("Flows", nullptr, false, changed)) {
        changed |= DrawFlowFieldList(emitter.localForces, ctx, true);
        EndModule();
    }

    // Trails: 粒子1つ1つに尾を付ける (火の粉・魔法の軌跡)
    if (section == Section::RENDERING && BeginModule("Trails", &emitter.trail.trailEnabled, false, changed)) {
        if (emitter.trail.trailEnabled) {
            changed |= ImGui::DragInt(LOC("Trail Points"), &emitter.trail.trailPointCount, 1, 1,
                                      scene::kMaxParticleTrailPoints);
            changed |= ImGui::DragFloat(LOC("Sample Interval"), &emitter.trail.trailSampleInterval,
                                        0.001f, 0.001f, 1.0f, "%.3fs");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("Interval at which history is recorded. Shorter is smoother, but with the same point count the trail becomes shorter."));
            changed |= ImGui::SliderFloat(LOC("Tip Width"), &emitter.trail.trailWidthScale, 0.0f, 1.0f);
            changed |= ImGui::SliderFloat(LOC("Tip Alpha"), &emitter.trail.trailAlphaScale, 0.0f, 1.0f);
            float tint[4] = { emitter.trail.trailColorTint.x, emitter.trail.trailColorTint.y,
                              emitter.trail.trailColorTint.z, emitter.trail.trailColorTint.w };
            if (ImGui::ColorEdit4(LOC("Trail Tint"), tint)) {
                emitter.trail.trailColorTint = { tint[0], tint[1], tint[2], tint[3] };
                changed = true;
            }
            changed |= ImGui::Checkbox(LOC("Continuous Ribbon"), &emitter.trail.trailRibbon);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    LOCT("Treats the history points as a polyline and draws one continuous ribbon.\n"
                    "Use it for effects where a \"wide ribbon\" is the star, like sword slashes or magic trails.\n"
                    "The billboard mode is not suited to thick ribbons because the chain of particles becomes visible."));
            }
            if (emitter.trail.trailRibbon) {
                changed |= ImGui::DragFloat(LOC("Ribbon Width"), &emitter.trail.trailRibbonWidth, 0.01f, 0.0f, 20.0f,
                                            "%.3f m");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(LOCT("At 0 the particle size is used as the ribbon width as is."));
                }
                widgets::NoteText(LOCT("The ribbon of one emitter is drawn in a single draw call, so color is distributed along the ribbon length from Color Start / End instead of per particle."));
                widgets::NoteText(LOCT("To apply per-particle color variation to the trail, keep the billboard mode."));
            } else {
                widgets::NoteText(LOCT("The trail is drawn as billboards chained along the history points (the same material and blend as the body are applied automatically)."));
            }
            if (emitter.simulationMode == scene::ParticleSimulationMode::Gpu)
                widgets::NoteText(LOCT("GPU simulation cannot hold history, so it runs on the CPU while Trail is enabled."));
        } else {
            widgets::NoteText(LOCT("Enable to give each particle its own trail."));
        }
        EndModule();
    }

    // Noise モジュールは Forces の Curl 1 本になった (専用の枠を持たない)。

    // External Flow: シーンの FlowField と環境流を受けるか
    if (section == Section::MOTION && BeginModule("External Flow", &emitter.receiveFlowFields, false, changed)) {
        widgets::NoteText(LOCT("Receives Flow Fields and the scene's ambient wind."));
        if (widgets::FlowFieldChannelMask("Channels", emitter.flowFieldChannels)) {
            changed = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Only flow fields sharing a bit with this mask are applied."));
        }
        EndModule();
    }

    // Collision: mode != None で有効
    if (section == Section::MOTION) {
        bool collisionEnabled = emitter.collisionMode != scene::ParticleCollisionMode::None;
        bool moduleChanged = false;
        auto& rememberedMode = RememberedModuleValue<scene::ParticleCollisionMode>(
            &emitter.collisionMode, scene::ParticleCollisionMode::Physics);
        if (collisionEnabled) {
            rememberedMode = emitter.collisionMode;
        }
        const bool open = BeginModule("Collision", &collisionEnabled, false, moduleChanged);
        if (moduleChanged) {
            // 戻したときは «外す直前の方式»。常に Physics へ倒すと Plane / Depth の選択が消える。
            emitter.collisionMode = collisionEnabled
                ? rememberedMode
                : scene::ParticleCollisionMode::None;
            changed = true;
        }
        if (open) {
            if (emitter.collisionMode != scene::ParticleCollisionMode::None) {
                const char* collisionModeItems[] = { "None", "Physics", "Plane", "GPU Depth" };
                int collisionMode = static_cast<int>(emitter.collisionMode);
                if (widgets::ItemCombo(LOC("Mode"), &collisionMode, collisionModeItems, 4)) {
                    emitter.collisionMode = static_cast<scene::ParticleCollisionMode>(collisionMode);
                    changed = true;
                }
                const char* collisionResponseItems[] = { "Bounce", "Kill", "Stop" };
                int response = static_cast<int>(emitter.collisionResponse);
                if (widgets::ItemCombo(LOC("Response"), &response, collisionResponseItems, 3)) {
                    emitter.collisionResponse = static_cast<scene::ParticleCollisionResponse>(response);
                    changed = true;
                }
                changed |= ImGui::DragFloat(LOC("Radius [m]"), &emitter.collisionRadius, 0.001f, 0.0f, 10.0f);
                changed |= ImGui::DragFloat(LOC("Bounciness"), &emitter.collisionBounciness, 0.01f, 0.0f, 1.0f);
                changed |= ImGui::DragFloat(LOC("Damping"), &emitter.collisionDamping, 0.01f, 0.0f, 1.0f);
                if (emitter.collisionMode == scene::ParticleCollisionMode::Physics) {
                    if (widgets::FlowFieldChannelMask("Collision Layers", emitter.collisionLayerMask)) {
                        changed = true;
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(LOCT("Layers of colliders that may be hit (bit n = layer n).\n"
                                          "All layers by default. Narrow it here to hit only the ground."));
                    widgets::NoteText(LOCT("Triggers are not hit (they are volumes that detect passing through, not surfaces to bounce off)"));
                }
                if (emitter.collisionMode == scene::ParticleCollisionMode::Plane) {
                    changed |= ImGui::DragFloat(LOC("Plane Y [m]"), &emitter.collisionPlaneY, 0.01f, -10000.0f, 10000.0f);
                }
                if (emitter.collisionMode == scene::ParticleCollisionMode::Depth) {
                    widgets::NoteText(LOCT("GPU simulation only. Uses opaque scene depth without CPU readback."));
                }
                ImGui::Text(LOCT("Collisions this frame: %d"), runtime.collisionCountThisFrame);
            } else {
                widgets::NoteText(LOCT("Enable to collide particles with Physics World or a ground plane."));
            }
            EndModule();
        }
    }

    // Sub Emitters: Birth / Death / Collision イベント連鎖
    if (section == Section::MOTION && BeginModule("Sub Emitters", nullptr, false, changed)) {
        changed |= SubEmitterCombo("Birth", emitter.birthSubEmitter, ctx);
        changed |= SubEmitterCombo("Death", emitter.deathSubEmitter, ctx);
        changed |= SubEmitterCombo("Collision", emitter.collisionSubEmitter, ctx);
        changed |= ImGui::DragInt(LOC("Burst Count"), &emitter.subEmitterBurstCount, 1, 1, 10000);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", LOCT("Particles queued on the target emitter per event"));
        }
        widgets::NoteText(LOCT("The \"position where the event occurred\" is passed to the target emitter (hit point / death point)"));
        ImGui::Separator();
        changed |= ImGui::SliderFloat(LOC("Inherit Velocity##subEmitter"),
                                      &emitter.subEmitterInheritVelocity, 0.0f, 1.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("When this emitter is called by a \"source particle\", the fraction of that velocity inherited as initial velocity.\n"
                              "0 (default) inherits nothing. Inheriting it fully just flows in the same direction as the source,\n"
                              "so for hit sparks try about 0.1 to 0.3.\n"
                              "This is separate from Inherit Velocity in Emission, which inherits the emitter's own movement."));
        EndModule();
    }

    // Renderer: 描画方式とマテリアル参照
    // 見た目 (ブレンド・フリップブック・歪み・煙・影) は .mat の [particle] が
    // 正本になったため、ここには無い。Material を選んで Inspector で編集する。
    if (section == Section::RENDERING && BeginModule("Renderer", nullptr, true, changed)) {
        const char* renderModeItems[] = { "Billboard", "Stretched", "Horizontal", "Vertical" };
        int renderMode = static_cast<int>(emitter.renderMode);
        if (widgets::ItemCombo(LOC("Render Mode"), &renderMode, renderModeItems, 4)) {
            emitter.renderMode = static_cast<scene::ParticleRenderMode>(renderMode);
            changed = true;
        }
        if (emitter.renderMode == scene::ParticleRenderMode::StretchedBillboard) {
            changed |= ImGui::DragFloat(LOC("Stretch Velocity"), &emitter.stretchedVelocityScale, 0.01f, 0.0f, 100.0f);
            changed |= ImGui::DragFloat(LOC("Stretch Length"), &emitter.stretchedLengthScale, 0.01f, 0.0f, 100.0f);
        }
        const char* sortItems[] = { "None", "Back To Front" };
        int sort = static_cast<int>(emitter.sortMode);
        if (widgets::ItemCombo(LOC("Sort Mode"), &sort, sortItems, 2)) {
            emitter.sortMode = static_cast<scene::ParticleSortMode>(sort);
            changed = true;
        }
        changed |= ImGui::DragInt(LOC("Render Priority"), &emitter.renderPriority, 1, -1000, 1000);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Draw order between emitters. Smaller values are drawn first and appear further back.\n"
                              "Layering flame (small value) and smoke (large value) keeps the front-to-back order stable.\n"
                              "On ties they are drawn from farthest from the camera."));

        // .mat 参照。変更時はキャッシュを無効化してレンダーパスに再ロードさせる。
        // テクスチャを直接落とした場合は加算の .mat を用意して差し替える。
        if (ParticleMaterialField("Material", emitter.materialPath, ctx.projectRoot)) {
            runtime.loadedMaterialPath.clear();
            runtime.texture = {};
            runtime.loadedTexturePath.clear();
            changed = true;
        }
        widgets::NoteText(LOCT(".png/.tga/.dds can also be dropped (creates an additive .mat)"));
        if (emitter.materialPath.empty())
            widgets::NoteText(LOCT("No Material: drawn with ParticleFallback.mat (additive round glow)"), { 1.0f, 0.78f, 0.35f, 1.0f });
        else {
            widgets::NoteText(LOCT("Blend, flipbook, distortion, smoke and shadows are edited in the Material Inspector"));
        }
        changed |= widgets::AssetPathField("Mesh Particle (optional)", emitter.meshParticlePath,
                                           ".fbx,.obj,.mesh,.fzasset,.gltf,.glb", ctx.projectRoot);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Switch for \"draw as mesh particles\". Enabled when not empty.\n"
                              "The specified path is not loaded. The shape belongs to the MeshRenderer\n"
                              "on the same GameObject (the type stays a string for compatibility)."));
        if (!emitter.meshParticlePath.empty()) {
            // «別のモデルを指定したのに変わらない» / «何も出ない» の 2 つが、この欄で
            // 一番多い詰まり方。要求を画面に出しておく (どちらも黙って失敗する)。
            widgets::NoteText(LOCT("The path is not used: the shape comes from the MeshRenderer on the same GameObject"), { 1.0f, 0.78f, 0.35f, 1.0f });
            widgets::NoteText(LOCT("CPU simulation also requires MeshTrailComponent (without it not a single particle is drawn)"), { 1.0f, 0.78f, 0.35f, 1.0f });
        }
        EndModule();
    }

    // Culling & LOD
    if (section == Section::BUDGET && BeginModule("Culling & LOD", nullptr, true, changed)) {
        changed |= ImGui::DragInt(LOC("Max Particles"), &emitter.maxParticles, 1, 1, 100000);
        const float maxLifetime = (std::max)(emitter.lifetime, 0.0f) * (1.0f + std::clamp(emitter.lifetimeRandom, 0.0f, 1.0f));
        const float estimatedLive = (std::max)(emitter.emitRate, 0.0f) * maxLifetime;
        ImGui::TextDisabled(LOCT("Time emission estimate: %.0f live / %d capacity"), estimatedLive, emitter.maxParticles);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Rate x longest lifetime before rate envelope / LOD. Bursts, distance emission and sub emitters add demand."));
        }
        if (estimatedLive > emitter.maxParticles) {
            widgets::NoteText(LOCT("Pool may fill: reduce Rate / Lifetime or raise capacity."), {1.0f, 0.65f, 0.3f, 1.0f});
        }
        if (liveEmitter) {
            const float bytes = static_cast<float>((std::max)(emitter.maxParticles, 0)) * static_cast<float>(fallback == scene::ParticleGpuFallbackReason::None
                ? sizeof(scene::GpuParticle) : sizeof(scene::Particle));
            ImGui::TextDisabled(LOCT("Live CPU particles: %zu  Approx. particle storage: %.1f KiB"), runtime.particles.size(), bytes / 1024.0f);
            widgets::NoteText(LOCT("Storage excludes draw, sorting and spawn buffers; GPU live count requires readback."));
        }
        widgets::TextWrapped("%s", LOCT("Transparency cost depends on screen area and overlapping layers. Use smaller cards, shorter lifetime and the Particle Overdraw view."));
        changed |= ImGui::Checkbox(LOC("Culling Enabled"), &emitter.culling.cullingEnabled);
        changed |= ImGui::DragFloat(LOC("Bounds Padding [m]"), &emitter.culling.cullingBoundsPadding, 0.01f, 0.0f, 100.0f);
        changed |= ImGui::Checkbox(LOC("Pause When Culled"), &emitter.culling.pauseWhenCulled);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Freezes emission and live particles outside the view. Returning to view resumes the frozen effect."));
        }
        if (fallback == scene::ParticleGpuFallbackReason::None && emitter.culling.cullingEnabled && !emitter.culling.pauseWhenCulled) {
            widgets::TextWrapped("%s", LOCT("GPU particles stop updating while culled. Choose CPU when particles must keep moving outside the view."));
        }
        changed |= ImGui::DragFloat(LOC("Screen Coverage Threshold"), &emitter.culling.screenCoverageThreshold, 0.0001f, 0.0f, 1.0f, "%.4f");
        ImGui::Separator();
        changed |= ImGui::Checkbox(LOC("LOD Enabled"), &emitter.culling.lodEnabled);
        changed |= ImGui::DragFloat(LOC("LOD Near Distance [m]"), &emitter.culling.lodNearDistance, 0.1f, 0.0f, 10000.0f);
        changed |= ImGui::DragFloat(LOC("LOD Far Distance [m]"), &emitter.culling.lodFarDistance, 0.1f, 0.0f, 10000.0f);
        changed |= ImGui::DragFloat(LOC("LOD Near Rate"), &emitter.culling.lodNearRateScale, 0.01f, 0.0f, 1.0f);
        changed |= ImGui::DragFloat(LOC("LOD Far Rate"), &emitter.culling.lodFarRateScale, 0.01f, 0.0f, 1.0f);
        if (emitter.culling.lodEnabled && emitter.culling.lodFarDistance <= emitter.culling.lodNearDistance) {
            widgets::NoteText(LOCT("Set LOD Far Distance beyond Near Distance for a gradual transition."), {1.0f, 0.65f, 0.3f, 1.0f});
        }
        widgets::NoteText(LOCT("LOD scales time emission only. Bursts / distance events keep their authored counts."));
        ImGui::Text(LOCT("Bounds radius [m]: %.2f  Draw count: %d  Culled: %s"),
                    runtime.boundsRadius, runtime.visibleParticleCount, runtime.isCulledThisFrame ? LOCT("Yes") : LOCT("No"));
        EndModule();
    }

    // Lights: 粒子を点光源にする
    if (section == Section::RENDERING && BeginModule("Lights", &emitter.light.lightEnabled, false, changed)) {
        auto& light = emitter.light;
        changed |= ImGui::SliderFloat(LOC("Ratio"), &light.lightRatio, 0.0f, 1.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Fraction of particles that glow. Fixed per particle and does not change over its lifetime."));
        }
        changed |= ImGui::DragInt(LOC("Max Lights"), &light.lightMaxCount, 1.0f, 0, 64);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Upper limit on the number of lights emitted by this emitter. Chosen in order of brightness.\n"
                              "The light budget is shared with LightComponent (LightComponent takes priority)."));
        changed |= ImGui::DragFloat(LOC("Range"), &light.lightRange, 0.05f, 0.0f, 100.0f, "%.2f m");
        changed |= ImGui::Checkbox(LOC("Range x Particle Size"), &light.lightRangeFromSize);
        changed |= ImGui::DragFloat(LOC("Intensity"), &light.lightIntensity, 0.05f, 0.0f, 1000.0f);
        changed |= ImGui::ColorEdit3(LOC("Color"), &light.lightColor.x, ImGuiColorEditFlags_Float);
        changed |= ImGui::Checkbox(LOC("Multiply Particle Color"), &light.lightUseParticleColor);
        changed |= ImGui::Checkbox(LOC("Fade With Alpha"), &light.lightFadeWithAlpha);
        if (emitter.simulationMode == scene::ParticleSimulationMode::Gpu)
            widgets::NoteText(LOCT("Adding Lights degrades to CPU simulation (a particle cannot act as a light source if its position is not on the CPU)"), { 1.0f, 0.65f, 0.3f, 1.0f });
        EndModule();
    }


    ImGui::PopID();
    return changed;
}

} // namespace fbzz::editor
