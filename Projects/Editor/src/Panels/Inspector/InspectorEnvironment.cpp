/// @file    InspectorEnvironment.cpp
/// @brief   Environment / Decal / IBL / PostProcess 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include "InspectorCommon.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <algorithm>
#include <cstring>

namespace fbzz::editor {

namespace {

/// @brief 組み込みの値を 1 つの色として見せる行を描く。宣言は 4 つ (3 つ) の float なので、宣言からは描けない。
/// @param[in,out] color 編集する RGBA 色。albedoR / G / B / A に対応する。
void DrawDecalAlbedoColor(float (&color)[4])
{
    property::ColorEdit4("Albedo Color", color);
}

/// @brief 発光色の行。albedo と同じ理由で手書きする。
/// @param[in,out] color 編集する RGB 色。emissiveR / G / B に対応する。
void DrawDecalEmissiveColor(float (&color)[3])
{
    property::ColorEdit3("Emissive Color", color);
}

/// @brief 保存しない実行時の不透明度倍率。VFX / スクリプトが毎フレーム書くので、編集は止めて値だけ見せる。
/// @param[in,out] dc 対象のデカール。
void DrawDecalRuntimeOpacity(scene::DecalComponent& dc)
{
    ImGui::BeginDisabled();
    property::DragFloat("Opacity", &dc.opacity, 0.0f, 0.0f, 0.0f, "%.2f");
    ImGui::EndDisabled();
}

/// @brief フリップブックが有効なときの警告とアトラスの大きさを描く。
/// @param[in] dc 対象のデカール。frameCount が 2 以上であること。
void DrawDecalFlipbookSummary(const scene::DecalComponent& dc)
{
    if (dc.frameRate <= 0.0f && dc.lifetime < 0.0f) {
        ImGui::TextColored({ 1.0f, 0.75f, 0.35f, 1.0f },
            "Permanent + Frame Rate 0 では 1 コマ目のまま止まります");
    }
    const int rows = (dc.frameCount + dc.framesPerRow - 1) / dc.framesPerRow;
    ImGui::TextDisabled("アトラス %d x %d コマ", dc.framesPerRow, rows);
}

/// @brief 受けるレイヤーのマスクを、ビット 0〜7 のチェックボックスと 16 進入力で描く。
/// @param[in,out] dc 対象のデカール。receiverLayerMask を書き換える。
void DrawDecalReceiverLayerMask(scene::DecalComponent& dc)
{
    // ビット 0〜7 を個別チェックボックスで表示。残りは hex 入力で直接編集。
    static constexpr const char* kLayerNames[] = {
        "Default", "TransparentFX", "Ignore Raycast", "User Layer 3",
        "Water",   "UI",            "User Layer 6",   "User Layer 7"
    };
    for (int i = 0; i < 8; ++i) {
        bool checked = (dc.receiverLayerMask & (1u << i)) != 0;
        if (ImGui::Checkbox(kLayerNames[i], &checked)) {
            if (checked) {
                dc.receiverLayerMask |=  (1u << i);
            } else {
                dc.receiverLayerMask &= ~(1u << i);
            }
        }
        if (i % 2 == 0) {
            ImGui::SameLine(160.0f);
        }
    }
    ImGui::InputScalar("Mask (hex)", ImGuiDataType_U32, &dc.receiverLayerMask,
                       nullptr, nullptr, "%08X",
                       ImGuiInputTextFlags_CharsHexadecimal);
}

/// @brief Decal の本体を Reflect() の宣言から描く。節・範囲・値で変わる書式・フリップブックの表示条件は宣言 (DecalComponent::Reflect) が持つ。
/// @param[in,out] dc  対象のデカール。
/// @param[in]     ctx プロジェクトルートなどのエディタ文脈。
/// @note 宣言の外に残すのは、4 つ (3 つ) の float を 1 色にまとめる行・保存しない opacity・レイヤーマスクのチェックボックス・フリップブックの警告、
/// @note そして宣言順と画面の順が違う Fade Time の位置 (Fade In の下) と Frames Per Row の丸め。
void DrawDecalInspector(scene::DecalComponent& dc, EditorContext& ctx)
{
    ReflectedFieldHooks hooks;
    hooks.selfDrawnKeys = { "albedoR", "albedoG", "albedoB", "albedoA", "emissiveR", "emissiveG", "emissiveB",
                            "fadeTime", "receiverLayerMask" };
    hooks.beforeSection = [&dc](const char* label) {
        // .mat 指定時は組み込みの値が渡らないので、Textures から Normal Strength までを見出しごと灰色にする。終わりは Normal Strength の直後。
        if (std::strcmp(label, "Textures") == 0) {
            ImGui::BeginDisabled(!dc.materialPath.empty());
        }
        // フリップブックの警告とアトラスの大きさは、Flipbook の行の最後 (= Sorting の見出しの前) に置く。
        if (std::strcmp(label, "Sorting") == 0 && dc.frameCount > 1) {
            DrawDecalFlipbookSummary(dc);
        }
    };
    hooks.afterSection = [&dc](const char* label) {
        if (std::strcmp(label, "Surface") == 0) {
            DrawDecalAlbedoColor(dc.albedoColor);
        } else if (std::strcmp(label, "Emissive") == 0) {
            DrawDecalEmissiveColor(dc.emissiveColor);
        } else if (std::strcmp(label, "Receiver Layer Mask") == 0) {
            DrawDecalReceiverLayerMask(dc);
        }
    };
    hooks.afterRow = [&dc, &ctx](const char* key) {
        if (std::strcmp(key, "normalStrength") == 0) {
            ImGui::EndDisabled();
        } else if (std::strcmp(key, "fadeInTime") == 0) {
            DrawReflectedRow(dc, ctx, "fadeTime");
        } else if (std::strcmp(key, "age") == 0) {
            DrawDecalRuntimeOpacity(dc);
        } else if (std::strcmp(key, "framesPerRow") == 0) {
            // 縦の段数を切り上げで決めるため、コマ数を超えない範囲へ丸める。
            dc.framesPerRow = std::clamp(dc.framesPerRow, 1, dc.frameCount);
        }
    };
    DrawReflectedFields(dc, ctx, hooks);
}

} // namespace

void DrawEnvironmentInspectors(scene::GameObject* go, EditorContext& ctx, std::any& m_componentClipboard, const std::type_info*& m_componentClipboardType)
{
    // 次の 3 つは本体を Reflect() の宣言から描く。カードの既定順 (Sky → Sun Moon → Cloud → Decal ...) を保つため、自動 Inspector ではなくここで呼ぶ。
    DrawReflectedComponentSection<scene::SkyRenderer>(
        go, ctx, m_componentClipboard, m_componentClipboardType, "Sky Renderer");
    DrawReflectedComponentSection<scene::SunMoonRenderer>(
        go, ctx, m_componentClipboard, m_componentClipboardType, "Sun Moon Renderer");
    DrawReflectedComponentSection<scene::VolumetricCloudComponent>(
        go, ctx, m_componentClipboard, m_componentClipboardType, "Volumetric Cloud");

    DrawComponentSection<scene::DecalComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Decal",
        [](scene::DecalComponent& dc, EditorContext& ctx) {
            DrawDecalInspector(dc, ctx);
        });

    // EnvironmentLightComponent
    DrawComponentSection<scene::EnvironmentLightComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Environment Light",
        [](scene::EnvironmentLightComponent& elc, EditorContext& ctx) {

            // 有効化トグル — ヘッダーの enabled と連動するが、こちらが本体の操作点。
            property::Checkbox("IBL Enabled", &elc.enabled);
            ImGui::Spacing();

            ImGui::SeparatorText("IBL Source");
            static constexpr const char* kSourceNames[] = { "Static DDS", "Dynamic Sky" };
            int source = static_cast<int>(elc.source);
            if (property::Combo("Source", &source, kSourceNames, 2)) {
                source = (source < 0 || source > 1) ? 0 : source;
                elc.source = static_cast<scene::IblSource>(source);
            }

            if (elc.source == scene::IblSource::StaticDDS) {
                ImGui::SeparatorText("IBL Cubemaps (.dds)");
                property::AssetPathField("Irradiance##iblIrr", elc.irradiancePath, ".dds,.hdr", ctx.projectRoot);
                property::AssetPathField("Prefiltered##iblPre", elc.prefilterPath, ".dds,.hdr", ctx.projectRoot);
                property::AssetPathField("Raw HDR##iblRaw", elc.rawEnvironmentPath, ".dds", ctx.projectRoot);
                property::DragFloat("Environment Rotation", &elc.rotationY, 0.5f, -360.0f, 360.0f, "%.1f deg");
            } else {
                ImGui::TextDisabled("SkyRenderer の空を実行時に IBL へ焼き込みます。");
            }

            // 強度の節 (Overall Intensity から Max Mip Level まで) は Reflect() の宣言から描く。
            // ソースと立方体マップは上で自分で描いたので、汎用の描画では飛ばす。
            ReflectedFieldHooks hooks;
            hooks.selfDrawnKeys = { "source", "irradiancePath", "prefilterPath", "rawEnvironmentPath", "rotationY" };
            DrawReflectedFields(elc, ctx, hooks);

            if (elc.source == scene::IblSource::StaticDDS &&
                (elc.irradiancePath.empty() || elc.prefilterPath.empty()))
                ImGui::TextColored({1.0f, 0.7f, 0.2f, 1.0f},
                    "(!) パスが設定されていないと IBL は無効になります");
        });

    // ReflectionProbeComponent
    DrawComponentSection<scene::ReflectionProbeComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Reflection Probe",
        [](scene::ReflectionProbeComponent& rpc, EditorContext& ctx) {

            // 立方体マップ・強度・箱の影響は Reflect() の宣言から描く (節見出しも宣言側)。
            // 球の影響半径だけは宣言の並びが旧 UI と違うため、Box Influence の行の直後に自分で描く。
            ReflectedFieldHooks hooks;
            hooks.selfDrawnKeys = { "influenceRadius" };
            hooks.afterRow = [&rpc](const char* key) {
                if (std::strcmp(key, "boxInfluence") == 0 && !rpc.boxInfluence) {
                    property::DragFloat("Influence Radius (m)", &rpc.influenceRadius, 0.1f, 0.0f, 500.0f);
                }
            };
            DrawReflectedFields(rpc, ctx, hooks);

            ImGui::Spacing();
            ImGui::TextDisabled("(i) 局所反射ブレンドは将来の実装で有効になります");
        });

    // LightProbeVolumeComponent
    DrawComponentSection<scene::LightProbeVolumeComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Light Probe Volume",
        [go](scene::LightProbeVolumeComponent& lpv, EditorContext& ctx) {

            ImGui::SeparatorText("Volume");
            float ext[3] = { lpv.boxExtents.x, lpv.boxExtents.y, lpv.boxExtents.z };
            if (widgets::DragAxes("Box Extents (m)", ext, 3, 0.05f, 0.05f, 1000.0f)) {
                lpv.boxExtents = { ext[0], ext[1], ext[2] };
            }
            int grid[3] = { lpv.probeCountX, lpv.probeCountY, lpv.probeCountZ };
            if (ImGui::DragInt3("Probe Count", grid, 0.1f, 1, 64)) {
                lpv.probeCountX = grid[0];
                lpv.probeCountY = grid[1];
                lpv.probeCountZ = grid[2];
            }
            const auto clamped = lpv.ClampedGrid();
            const math::Vector3 spacing{ lpv.boxExtents.x * 2.0f / static_cast<float>(clamped[0]),
                                         lpv.boxExtents.y * 2.0f / static_cast<float>(clamped[1]),
                                         lpv.boxExtents.z * 2.0f / static_cast<float>(clamped[2]) };
            ImGui::TextDisabled("%d probes / spacing %.2f x %.2f x %.2f m",
                                lpv.ProbeCount(), spacing.x, spacing.y, spacing.z);

            ImGui::SeparatorText("Lighting");
            property::DragFloat("Intensity", &lpv.intensity, 0.01f, 0.0f, 8.0f);
            property::DragFloat("Normal Bias (m)", &lpv.normalBias, 0.01f, 0.0f, 2.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("引く点を法線方向へずらす距離。壁の中に埋まったプローブの\n"
                                  "暗さが壁の表面へ滲むのを弱めます。間隔の 1/4 前後が目安。");
            property::DragFloat("Edge Fade (m)", &lpv.edgeFade, 0.05f, 0.0f, 50.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("箱の縁でこの幅だけ使って外側 (外のボリューム / IBL の環境光) へ戻します。\n"
                                  "0 で境目が段になります。");
            property::SliderFloat("Specular Occlusion", &lpv.specularOcclusion, 0.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("プローブで分かった暗さを鏡面反射にも掛けます。\n"
                                  "屋内に残る空の青い映り込みを消します。");

            ImGui::SeparatorText("Bake");
            property::SliderInt("Bounces", &lpv.bounces, 1, 4);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("1 = 直接光の 1 回反射。2 以上は前回の結果を受けた面を描き直すので、\n"
                                  "部屋の奥まで光が回ります (焼く時間は回数倍)。");
            property::SliderInt("Capture Resolution", &lpv.captureResolution, 8, 128, "%d px");
            property::SliderInt("Probes Per Frame", &lpv.probesPerFrame, 1, 64);
            property::SliderFloat("Deringing", &lpv.deringing, 0.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("強い日だまりの反対側に出る暗い輪 (SH のリンギング) を弱めます。\n"
                                  "上げるほど光の向きがぼやけます。");
            property::Checkbox("Reject Inside Geometry", &lpv.rejectInsideGeometry);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("壁や床の中に埋まったプローブを捨て、周りのプローブで埋めます。\n"
                                  "壁際の黒いにじみを防ぎます (焼く時間は約 2 倍)。");
            property::Checkbox("Realtime Update", &lpv.realtimeUpdate);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("焼き終えたら最初から焼き直し続けます。昼夜や動く光源に追従しますが、\n"
                                  "毎フレーム Probes Per Frame x 6 面ぶんのシーン描画がかかります。");

            // 進捗は «何回目の焼きの何個目か»。ランタイム値なので保存されず、Play の往復で最初から焼き直す。
            const int total = lpv.ProbeCount();
            const int passes = std::clamp(lpv.bounces, 1, 8);
            if (lpv.runtimeBaking) {
                const int pass = std::min(lpv.runtimePass, passes - 1);
                const float progress = static_cast<float>(pass * total + lpv.runtimeCursor)
                                     / static_cast<float>(std::max(passes * total, 1));
                char label[64];
                std::snprintf(label, sizeof(label), "bounce %d/%d  %d/%d", pass + 1, passes, lpv.runtimeCursor, total);
                ImGui::ProgressBar(lpv.realtimeUpdate && lpv.runtimeReady ? 1.0f : progress, ImVec2(-1.0f, 0.0f), label);
            } else if (lpv.runtimeReady) {
                ImGui::TextColored({ 0.5f, 0.9f, 0.5f, 1.0f }, "Baked (%d probes, %d bounce%s)", total, passes, passes > 1 ? "s" : "");
            } else {
                ImGui::TextDisabled("未ベイク — IBL (Environment Light) が有効なときに自動で焼きます");
            }
            if (ImGui::Button("Bake", ImVec2(-1.0f, 0.0f))) {
                OpArgs args;
                args.Set("node", go->instanceId);
                InvokeOperator(ctx, "component.light_probe.bake", args);
            }
        });

    // PostProcessVolumeComponent
    DrawComponentSection<scene::PostProcessVolumeComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Post Process Volume",
        [](scene::PostProcessVolumeComponent& ppv, EditorContext& ctx) {

            ImGui::SeparatorText("Profile");

            // 未割当の volume は何も適用しない。設定の所有者は共有 .fzdata。
            property::AssetPathField("Profile", ppv.profile.ref.path, ".fzdata", ctx.projectRoot);
            widgets::AcceptAssetPathDrop(ppv.profile.ref.path, ".fzdata");

            const auto* resolvedProfile = ppv.profile.Get();
            const bool usingProfile = resolvedProfile != nullptr;
            if (ppv.profile.ref.path.empty()) {
                ImGui::TextColored({ 1.0f, 0.75f, 0.3f, 1.0f },
                    "Post Process Profile (.fzdata) が未設定です — このボリュームは何も適用しません");
            } else if (!usingProfile) {
                ImGui::TextColored({ 1.0f, 0.4f, 0.4f, 1.0f },
                    "プロファイルを解決できません — パス切れか型が不一致です");
            }

            // プロファイルに定義された効果だけがこの volume の対象になる。
            if (usingProfile) {
                std::string driven;
                int inactiveCount = 0;
                for (const auto& entry : resolvedProfile->overrides) {
                    if (!entry) {
                        continue;
                    }
                    if (!entry->active) {
                        ++inactiveCount;
                        continue;
                    }
                    if (!driven.empty()) {
                        driven += ", ";
                    }
                    driven += entry->GetDisplayName();
                }
                if (driven.empty()) {
                    ImGui::TextColored({ 1.0f, 0.75f, 0.3f, 1.0f },
                        "このプロファイルは何も上書きしません (Override が 0 個)");
                } else {
                    ImGui::TextDisabled("上書きする効果: %s", driven.c_str());
                    if (inactiveCount > 0) {
                        ImGui::TextDisabled("(ほかに %d 個が一時無効)", inactiveCount);
                    }
                }
            }

            ImGui::SeparatorText("Volume");
            property::Checkbox("Global",          &ppv.isGlobal);
            property::DragInt("Priority",         &ppv.priority);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("小さいものから順に合成する。大きいほど後勝ちで強く出る。");
            }
            property::DragFloat("Blend Weight",   &ppv.blendWeight,     0.01f, 0.0f, 1.0f);
            if (!ppv.isGlobal) {
                property::DragFloat("Influence Radius (m)", &ppv.influenceRadius, 0.5f, 0.1f, 1000.0f);
                property::DragFloat("Blend Distance (m)",   &ppv.blendDistance,   0.1f, 0.0f, 1000.0f);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("境界の内側でこの距離だけかけてフェードする。\n"
                                      "0 にすると半径をまたいだ瞬間にルックが飛ぶ。");
            }

            // プロファイル編集は全参照へ届くため、volume 固有の編集欄として表示しない。
            if (usingProfile) {
                ImGui::Spacing();
                ImGui::TextDisabled("ルックの編集は Project ウィンドウで .fzdata を選択して行います。");
            }
        });

}


} // namespace fbzz::editor
