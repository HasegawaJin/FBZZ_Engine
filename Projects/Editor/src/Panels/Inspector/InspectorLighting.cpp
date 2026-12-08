/// @file    InspectorLighting.cpp
/// @brief   Light / Camera 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Graphics/Frame/View/Lighting/ColorTemperature.hpp>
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
    // 実用的な粒度で、オブジェクトごとの設定は運用に耐えない。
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


using LightType = scene::LightComponent::Type;

/// @brief 強度の行の下に、種類ごとの単位の説明を出す。
/// @param[in] lc 対象のライト。
/// @note タイプごとに単位が違うことを、値を触る場所で明示する。Point の感覚のまま Area へ 10 を入れると albedo x 0.04 でほぼ見えず、«実装が壊れている» と読み違える (実例あり)。
void DrawLightIntensityUnitNote(const scene::LightComponent& lc)
{
    switch (lc.type) {
    case LightType::Directional:
        ImGui::TextWrapped(LOCT("Irradiance (1.0 = albedo as is)"));
        break;
    case LightType::Area:
        ImGui::TextColored({ 1.0f, 0.80f, 0.40f, 1.0f },
                           LOCT("Surface luminance. 1/d^2 is not applied — 100 to 200 for ceiling lights"));
        break;
    default:
        ImGui::TextWrapped(LOCT("Brightness at 1 m (1/d^2 falloff). 15 to 30 for bright outdoors"));
        break;
    }
}

/// @brief 色温度から作った色を見せるボタンと、目安の一覧を描く。数値だけでは何色になるか分からないため。
/// @param[in] lc 対象のライト。
void DrawLightTemperaturePreview(const scene::LightComponent& lc)
{
    const math::Vector3 preview = renderer::ColorFromTemperature(lc.colorTemperature);
    ImGui::ColorButton("##tempPreview",
                       ImVec4(preview.x, preview.y, preview.z, 1.0f),
                       ImGuiColorEditFlags_NoTooltip, ImVec2(0.0f, 0.0f));
    ImGui::SameLine();
    ImGui::TextDisabled(LOCT("1900=candle 2700=incandescent 4000=fluorescent 6500=daylight 10000=shade"));
}

/// @brief Transform の位置を編集する行。位置はライトの宣言ではなく GameObject が持つので、宣言からは描けない。
/// @param[in,out] go 位置を持つ GameObject。
void DrawLightPosition(scene::GameObject& go)
{
    float pos[3] = {
        go.transform.position.x,
        go.transform.position.y,
        go.transform.position.z
    };
    if (widgets::DragAxes("Position", pos, 3, 0.1f)) {
        go.transform.position = { pos[0], pos[1], pos[2] };
    }
}

/// @brief 発光体の大きさ (Source Radius / Length) と、その補足を描く。Area は幅と高さがその役割なので出さない。
/// @param[in,out] lc 対象のライト。
/// @param[in]     c  行を宣言から描くためのエディタ文脈。
void DrawLightSourceRows(scene::LightComponent& lc, EditorContext& c)
{
    if (lc.type == LightType::Directional || lc.type == LightType::Area) {
        return;
    }
    DrawReflectedRow(lc, c, "sourceRadius");
    if (lc.type == LightType::Tube) {
        DrawReflectedRow(lc, c, "sourceLength");
        ImGui::TextDisabled(LOCT("The tube axis is the Transform's Right"));
    } else if (lc.sourceRadius <= 0.0f) {
        ImGui::TextDisabled(LOCT("0 = strict point light. Raising it softens highlights and shadow edges"));
    }
}

/// @brief Transform の前方向を読み取り専用で見せる。Point / Sphere は向きを持たないので出さない。
/// @param[in] go ライトを持つ GameObject。
/// @param[in] lc 対象のライト。
void DrawLightForward(const scene::GameObject& go, const scene::LightComponent& lc)
{
    if (lc.type == LightType::Point || lc.type == LightType::Sphere) {
        return;
    }
    auto fwd = go.transform.forward;
    float dir[3] = { fwd.x, fwd.y, fwd.z };
    property::InputFloat3("Forward", dir, "%.3f", ImGuiInputTextFlags_ReadOnly);
}

/// @brief Directional の影の方式 (Realtime / Auto Bake / Cached Far Cascade) と、方式ごとの補足・焼き込み方向を描く。
/// @param[in,out] go ライトを持つ GameObject。「Use Current」が向きを読む。
/// @param[in,out] lc 対象のライト。
/// @note 保存は 5 つの値を持つが、Directional の画面には先頭の 3 つだけを出す (旧 Inspector と同じ)。
void DrawDirectionalShadowMode(scene::GameObject& go, scene::LightComponent& lc)
{
    const char* shadowModes[] = {"Realtime", "Auto Bake", "Cached Far Cascade"};
    int shadowMode = static_cast<int>(lc.shadowMode);
    if (property::Combo("Shadow Mode", &shadowMode, shadowModes, IM_ARRAYSIZE(shadowModes))) {
        lc.shadowMode = static_cast<scene::LightComponent::ShadowMode>(shadowMode);
    }
    if (lc.shadowMode == scene::LightComponent::ShadowMode::AUTO_BAKE) {
        const auto drawBakeDirection = [&go](const char* label, math::Vector3& direction) {
            ImGui::PushID(label);
            widgets::DragAxes(label, direction, 0.01f, -1.0f, 1.0f);
            if (ImGui::SmallButton("Use Current")) {
                direction = go.transform.Forward();
            }
            ImGui::PopID();
        };
        drawBakeDirection("Day Direction", lc.shadowBakeDayDirection);
        drawBakeDirection("Evening Direction", lc.shadowBakeEveningDirection);
        ImGui::TextDisabled("Play prepares static far shadows for both directions.");
    }
    if (lc.shadowMode == scene::LightComponent::ShadowMode::CACHED_FAR_CASCADE) {
        ImGui::TextDisabled("Play updates middle/far cascades every 4/8 frames with four cascades.");
    }
}

/// @brief Point の影をステンシルボリュームにするチェックボックス。オンの間は対応するパスの補足を出す。
/// @param[in,out] lc 対象のライト。shadowMode を Stencil Volume と Realtime の間で切り替える。
void DrawPointStencilShadowToggle(scene::LightComponent& lc)
{
    bool stencil = lc.shadowMode == scene::LightComponent::ShadowMode::STENCIL_VOLUME;
    if (property::Checkbox("Stencil Shadow Volume", &stencil)) {
        lc.shadowMode = stencil ? scene::LightComponent::ShadowMode::STENCIL_VOLUME : scene::LightComponent::ShadowMode::REALTIME;
    }
    if (stencil) {
        ImGui::TextDisabled("Deferred / Deferred+ : rigid opaque mesh casters");
    }
}

/// @brief Light の本体を Reflect() の宣言から描く。種類・昼夜・クッキー・明滅による表示の分岐は宣言 (LightComponent::Reflect) が持つ。
/// @param[in,out] go           ライトを持つ GameObject。位置と向きの行が読み書きする。
/// @param[in,out] lc           対象のライト。
/// @param[in]     c            プロジェクトルートなどのエディタ文脈。
/// @param[in]     dayNightDriven SkyRenderer の昼夜カーブがこのライトの色と強度を上書きしている状態か。上書きは RenderSystem が毎フレーム行うので、編集しても画面は変わらない。出典を示さないと «ライトが壊れている» と読めてしまう。
/// @note 宣言の外に残すのは、Transform を読み書きする行 (Position・Forward)、値から作る見た目 (色温度のプレビュー・種類ごとの単位の説明・昼夜の灰色)、1 つの enum を別の形で見せる行 (Directional の影の方式・Point のステンシル)。
void DrawLightInspector(scene::GameObject& go, scene::LightComponent& lc, EditorContext& c, bool dayNightDriven)
{
    ReflectedFieldHooks hooks;
    // Color・Source・Shadow Bias は画面の位置が宣言順と違うため、下の afterRow / beforeSection の中で宣言から 1 行ずつ描く。
    // Shadow Mode と焼き込み方向は、enum を別の形 (3 択のコンボ・チェックボックス) で見せるので手書きに差し替える。
    hooks.selfDrawnKeys = { "color", "sourceRadius", "sourceLength", "shadowMode", "shadowBakeDayDirection",
                            "shadowBakeEveningDirection", "shadowBias" };
    hooks.afterRow = [&go, &lc, &c, dayNightDriven](const char* key) {
        const bool drivenBySky = IsLightDrivenBySky(lc, dayNightDriven);
        if (std::strcmp(key, "type") == 0) {
            // 昼夜に駆動される間、色・強度の行を灰色にする。終わりは intensity の行の直後。
            // Type のコンボが書き換えた値は、この行の描画が終わるまでライトへ戻らない。種類を切り替えたフレームだけ、灰色の判定が 1 フレーム遅れる。
            ImGui::BeginDisabled(drivenBySky);
        } else if (std::strcmp(key, "useColorTemperature") == 0) {
            if (!lc.useColorTemperature) {
                DrawReflectedRow(lc, c, "color");
            }
        } else if (std::strcmp(key, "colorTemperature") == 0) {
            DrawLightTemperaturePreview(lc);
        } else if (std::strcmp(key, "intensity") == 0) {
            DrawLightIntensityUnitNote(lc);
            ImGui::EndDisabled();
            if (drivenBySky) {
                ImGui::TextColored({ 1.0f, 0.75f, 0.35f, 1.0f },
                                   LOCT("Overridden by the Day Night of Sky Renderer (direction stays as this light's)"));
            }
            if (lc.type != LightType::Directional) {
                DrawLightPosition(go);
            }
        } else if (std::strcmp(key, "shadowStrength") == 0) {
            // 宣言は Bias が先だが、画面は Strength → Bias の順。続けて種類ごとの影の設定を置く。
            DrawReflectedRow(lc, c, "shadowBias");
            if (lc.type == LightType::Directional) {
                DrawDirectionalShadowMode(go, lc);
            } else if (lc.type == LightType::Point) {
                DrawPointStencilShadowToggle(lc);
            }
        }
    };
    hooks.beforeSection = [&go, &lc, &c](const char* label) {
        if (std::strcmp(label, "Shadow") == 0) {
            // 発光体の大きさと向きは Shadow の見出しの前に置く。
            DrawLightSourceRows(lc, c);
            DrawLightForward(go, lc);
        }
        // 節の見出しの前に区切り線を引く (旧 Inspector の Separator + SeparatorText)。
        ImGui::Separator();
    };
    DrawReflectedFields(lc, c, hooks);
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
            DrawLightInspector(*go, lc, c, dayNightDriven);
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
