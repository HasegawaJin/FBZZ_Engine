/// @file    InspectorLighting.cpp
/// @brief   Light / Camera 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include "InspectorCommon.hpp"
#include <cstring>

namespace fbzz::editor {

namespace {

/// @note 名前なしレイヤーは既定で 26 個あり、空文字のままウィジェットへ渡すと
/// @note ImGui の ID が全部同じになる (空ラベル = 親と同じ ID)。表示名を必ず埋める。
std::string LayerDisplayName(const ProjectSettings& settings, int layer)
{
    const std::string& name = settings.game.layerNames[layer];
    return name.empty() ? ("User Layer " + std::to_string(layer)) : name;
}


/// @brief Camera の Clear・Background・Culling の見出しと Culling Mask を描く。Far の行の直後に差し込む。
/// @param[in,out] cc  対象のカメラ。
/// @param[in]     c   レイヤー名を引くためのプロジェクト設定の取得元。
void DrawCameraClearAndCullingMask(scene::CameraComponent& cc, EditorContext& c)
{
    const char* clearItems[] = { "Solid Color", "Depth Only" };
    int clearMode = static_cast<int>(cc.clearMode);
    if (property::Combo("Clear", &clearMode, clearItems, 2)) {
        cc.clearMode = static_cast<renderer::CameraClearMode>(clearMode);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Solid Color: fill with Background, reset depth.\n"
            "Depth Only: keep whatever color is already there, reset depth only.\n"
            "  For drawing ON TOP of an earlier camera (e.g. a first-person weapon\n"
            "  that must never clip into walls).\n"
            "  WARNING: this engine renders one camera per view, so a lone camera\n"
            "  set to Depth Only will show last frame's image smeared.");
    }

    ImGui::BeginDisabled(cc.clearMode != renderer::CameraClearMode::SolidColor);
    widgets::ColorEdit4("Background", cc.backgroundColor);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Color left where nothing is drawn (the HDR target clear value).\n"
            "Hidden by the sky in scenes that render one.\n"
            "HDR: values above 1 are allowed and will feed bloom.\n"
            "Unused when Clear is Depth Only.");
    }

    ImGui::SeparatorText("Culling");

    const char* maskLabel = cc.cullingMask == fbzz::Layer::Everything ? "Everything"
                          : cc.cullingMask == fbzz::Layer::Nothing    ? "Nothing"
                          : "Mixed...";
    const bool maskComboOpen = property::BeginCombo("Culling Mask", maskLabel);
    // ホバー判定はコンボを開く前に取る。BeginCombo が true を返すと「直前のアイテム」が
    // 中身のチェックボックスへ移り、EndCombo 後の IsItemHovered() は本体を指さない。
    const bool maskHovered = ImGui::IsItemHovered();
    if (maskComboOpen) {
        bool all = cc.cullingMask == fbzz::Layer::Everything;
        if (property::Checkbox("Everything", &all))
            cc.cullingMask = all ? fbzz::Layer::Everything : fbzz::Layer::Nothing;
        ImGui::Separator();
        for (int i = 0; i < scene::kCullLayerCount; ++i) {
            ImGui::PushID(i);
            bool on = fbzz::Layer::Contains(cc.cullingMask, i);
            if (ImGui::Checkbox(LayerDisplayName(c.projectSettings, i).c_str(), &on)) {
                if (on) {
                    cc.cullingMask |=  fbzz::Layer::Mask(i);
                } else {
                    cc.cullingMask &= ~fbzz::Layer::Mask(i);
                }
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (maskHovered) {
        ImGui::SetTooltip("Which layers this camera renders.");
    }
}

/// @brief Max Draw Distance の行の直後に出す、Far との関係の警告・距離の測り方・レイヤーごとの距離を描く。
/// @param[in,out] cc  対象のカメラ。
/// @param[in]     c   レイヤー名を引くためのプロジェクト設定の取得元。
void DrawCameraDistanceCulling(scene::CameraComponent& cc, EditorContext& c)
{
    if (cc.maxDrawDistance > cc.farZ) {
        ImGui::TextColored({ 1.0f, 0.75f, 0.35f, 1.0f },
                           "Beyond Far (%.0f m) - the frustum culls first.", cc.farZ);
    }

    int distanceMode = cc.cullDistanceSpherical ? 0 : 1;
    if (property::Combo("Distance Mode", &distanceMode, "Spherical\0Planar (depth)\0")) {
        cc.cullDistanceSpherical = (distanceMode == 0);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Spherical: distance from the camera position. Turning the camera never\n"
            "changes which objects are inside the range.\n"
            "Planar: distance along the view direction. Objects near the screen edge\n"
            "survive further out, but panning the camera can pop them in and out.");
    }

    // 既定で畳む (32 行分)。距離カリングはレイヤー単位 (小物 30m・建物 500m 等) が
    // 実用的な粒度で、オブジェクトごとの設定は運用に耐えない (Unity の layerCullDistances 相当)。
    if (ImGui::TreeNode("Layer Cull Distances")) {
        ImGui::TextDisabled("0 = use Max Draw Distance");
        if (ImGui::SmallButton("Clear All")) {
            for (int i = 0; i < scene::kCullLayerCount; ++i) {
                cc.layerCullDistances[i] = 0.0f;
            }
        }
        ImGui::BeginChild("##layercull", ImVec2(0.0f, 220.0f), true);
        for (int i = 0; i < scene::kCullLayerCount; ++i) {
            ImGui::PushID(i);
            ImGui::DragFloat(LayerDisplayName(c.projectSettings, i).c_str(),
                             &cc.layerCullDistances[i],
                             1.0f, 0.0f, 100000.0f,
                             cc.layerCullDistances[i] > 0.0f ? "%.0f m" : "default");
            if (cc.layerCullDistances[i] < 0.0f) {
                cc.layerCullDistances[i] = 0.0f;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::TreePop();
    }

    ImGui::Spacing();
}

} // namespace

void DrawLightingInspectors(scene::GameObject* go, EditorContext& ctx, std::any& m_componentClipboard, const std::type_info*& m_componentClipboardType)
{
    DrawComponentSection<scene::LightComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Light",
        [go](scene::LightComponent& lc, EditorContext& c) {
            // 昼夜カーブは先頭の有効な SkyRenderer が持つ (RenderSystem の採用規則と同じ)。
            bool dayNightDriven = false;
            if (c.activeScene) {
                for (auto& other : c.activeScene->GameObjects()) {
                    auto* sky = other.GetComponent<scene::SkyRenderer>();
                    if (!sky || !sky->enabled) {
                        continue;
                    }
                    dayNightDriven = sky->dayNightEnabled;
                    break;
                }
            }
            DrawLightFields(*go, lc, dayNightDriven, c.projectRoot);
        });

    DrawComponentSection<scene::CameraComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Camera",
        [](scene::CameraComponent& cc, EditorContext& c) {
            // 数値とチェックボックスの行 (FOV・Near・Far・Frustum / Occlusion Culling・余白・描画距離・極小オブジェクト) は
            // Reflect() の宣言から描く。コンボ・色・レイヤー選択などの専用部品は、宣言の行の直後に差し込む。
            ReflectedFieldHooks hooks;
            hooks.selfDrawnKeys = { "cullingMask", "cullDistanceSpherical", "clearMode", "backgroundColor" };
            hooks.afterRow = [&cc, &c](const char* key) {
                if (std::strcmp(key, "farZ") == 0) {
                    DrawCameraClearAndCullingMask(cc, c);
                } else if (std::strcmp(key, "cullingBoundsPadding") == 0) {
                    if (cc.cullingBoundsPadding <= 0.0f) {
                        ImGui::TextDisabled("0 = use raw bounds");
                    }
                    ImGui::Spacing();
                } else if (std::strcmp(key, "maxDrawDistance") == 0) {
                    DrawCameraDistanceCulling(cc, c);
                }
            };
            DrawReflectedFields(cc, c, hooks);

            if (cc.smallObjectScreenHeight > 0.0f) {
                ImGui::TextDisabled("= %.2f%% of screen height",
                                    cc.smallObjectScreenHeight * 100.0f);
            } else {
                ImGui::TextDisabled("0 = disabled");
            }
        });

}


} // namespace fbzz::editor
