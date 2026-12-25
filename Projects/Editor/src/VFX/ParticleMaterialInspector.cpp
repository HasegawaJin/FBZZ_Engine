/// @file    ParticleMaterialInspector.cpp
/// @brief   .mat の [particle] テーブル (パーティクルの «見た目») 用 Inspector セクション
/// @author  Hasegawa Jin
/// @date    2026-08-24

#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/VFX/ParticleMaterialInspector.hpp>

#include <Editor/Fluid/Preview/FlipbookInspector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <imgui.h>
#include <string>

namespace fbzz::editor {

bool DrawParticleMaterialInspector(FlipbookInspectorState& flipbook, asset::MaterialAssetAuthoring& material, const std::string& projectRoot,
                                   renderer::ResourceManager* resources,
                                   renderer::IImGuiRenderer* imguiRenderer)
{
    auto& particle = material.particle;
    bool changed = false;

    ImGui::PushID("particle_material");

    ImGui::SeparatorText(LOC("Particle / Alpha"));
    {
        // テクスチャの作りの違いを吸収する。素材を画像編集ソフトで加工させないための設定。
        // 並びは Rendering/Mask.hlsli の FBZZ_MASK_* と一致させること。
        static constexpr const char* kAlphaItems[] = {
            "Texture Alpha", "Luminance (black = clear)",
            "Inverted Luminance (white = clear)", "Red Channel",
            "Green Channel", "Blue Channel", "Inverted Alpha" };
        int alphaSource = static_cast<int>(particle.alphaSource);
        if (property::Combo("Alpha Source", &alphaSource, kAlphaItems, IM_ARRAYSIZE(kAlphaItems))) {
            particle.alphaSource = static_cast<scene::ParticleAlphaSource>(alphaSource);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                LOCT("Chooses which part of the texture is read as \"opacity\".\n"
                "\n"
                "Texture Alpha : material with alpha (ordinary PNG/TGA)\n"
                "Luminance     : material with a black background and no alpha. Brighter means denser\n"
                "Inverted      : material with a white background. Darker means denser\n"
                "R/G/B Channel : packed material with several masks in one image\n"
                "Inverted Alpha: material whose alpha meaning is reversed\n"
                "\n"
                "If a black rectangle appears after switching to Alpha Blend, choose Luminance.\n"
                "These options are shared vocabulary across all materials (Rendering/Mask.hlsli)."));
        if (particle.alphaSource == scene::ParticleAlphaSource::TextureAlpha
            && !renderer::GetBlendModeTraits(material.blendMode).accumulates) {
            widgets::NoteText(LOCT("A black rectangle means the material has no alpha. Try Luminance."));
        }

        changed |= property::DragFloat("HDR Emissive", &particle.emissiveScale, 0.01f, 0.0f, 100.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Multiplier applied to the particle color. Values above 1 are picked up by bloom."));
        }

        changed |= property::Checkbox("Soft Particles", &particle.softParticles);
        if (particle.softParticles)
            changed |= property::DragFloat("Soft Fade Distance", &particle.softParticleFadeDistance,
                                        0.01f, 0.001f, 100.0f);

        changed |= property::DragFloat("Camera Fade Near##pm_camera_fade_near", &particle.cameraFadeNear,
                                    0.01f, 0.0f, 100.0f);
        changed |= property::DragFloat("Camera Fade Far##pm_camera_fade_far", &particle.cameraFadeFar,
                                    0.01f, 0.0f, 100.0f);
        if (particle.cameraFadeNear >= particle.cameraFadeFar) {
            widgets::NoteText(LOCT("Disabled while Near >= Far (no fade by camera distance)."));
        } else if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Fades particles closer than Near. Prevents the screen from being filled when the camera pushes into smoke."));
        }
    }

    changed |= DrawFlipbookInspector(flipbook, material, projectRoot, resources, imguiRenderer);

    ImGui::SeparatorText(LOC("Distortion"));
    {
        changed |= property::Checkbox("Distortion / Heat Haze", &particle.distortion);
        if (particle.distortion) {
            changed |= property::DragFloat("Distortion Strength", &particle.distortionStrength,
                                        0.001f, 0.0f, 0.25f, "%.4f");
            // 歪み専用マップは [textures] normal。未設定なら albedo の RG へ縮退する。
            changed |= property::AssetPathField("Distortion Map (normal)", material.textures["normal"],
                                               widgets::kTextureAssetFilter, projectRoot);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("RG map that sets the direction of the distortion.\n"
                                  "If unset, the RG of the albedo is reused,\n"
                                  "and then swapping the material also changes the bend direction."));
            changed |= property::DragFloat("Chromatic Aberration", &particle.distortionChromatic,
                                        0.01f, 0.0f, 4.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("Expresses the wavelength dependence of the refractive index as an RGB offset.\n"
                                  "Prevents the edge of a shockwave from sliding as a single color."));
        }
    }

    ImGui::SeparatorText(LOC("Smoke Lighting"));
    {
        if (property::Checkbox("Six-way Lit Smoke", &particle.sixWayLighting)) {
            // 役割が重複するため排他にする (両方掛けると二重に陰影が付いて濁る)。
            if (particle.sixWayLighting) {
                particle.volumetric = false;
            }
            changed = true;
        }
        if (particle.sixWayLighting) {
            // シェーダー側が saturate するため 1.0 が上限。それ以上は「元の色を捨てて
            // (ambient + N·L) で塗る」だけになり、暗い環境で煙が真っ黒に潰れる。
            changed |= property::SliderFloat("Lighting Strength", &particle.lightingStrength, 0.0f, 1.0f);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("0 = keep the original color / 1 = fully replaced by lighting"));
            }
            changed |= property::SliderFloat("Smoke Wrap", &particle.smokeWrap, 0.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("Light wrapping around to the shadowed side.\n"
                                  "At 0 it shades like an opaque sphere, with a hard, black light-to-dark boundary."));
            changed |= property::DragFloat("Smoke Transmission", &particle.smokeTransmission,
                                        0.01f, 0.0f, 8.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(LOCT("Strength of back-lit transmission (forward scattering).\n"
                                  "When the light source is behind the smoke, the edges glow and thickness becomes visible.\n"
                                  "At 0 the smoke stays dark even with a flame behind it."));
            if (particle.smokeTransmission > 0.0f)
                changed |= property::DragFloat("Back Scatter Power", &particle.smokeBackScatterPower,
                                            0.1f, 0.1f, 64.0f);
        }

        changed |= property::Checkbox("Six-way Lightmaps", &particle.sixWayMaps);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Shades using the 6-way output of Volume Flipbook Baker.\n"
                              "albedo = _6wayP (right/up/back/alpha), emissive = _6wayN (left/down/front/emission).\n"
                              "When the light rotates, the light and dark wrap around the shape of the smoke."));
        if (particle.sixWayMaps) {
            const auto negative = material.textures.find("emissive");
            if (negative == material.textures.end() || negative->second.empty()) {
                widgets::NoteText(LOCT("Assign _6wayN to the emissive slot"), { 1.0f, 0.65f, 0.3f, 1.0f });
            }
            changed |= property::ColorEdit3("Six-way Emission", &particle.sixWayEmissionColor.x,
                                         ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Color multiplied with A (emission mask) of _6wayN. The core of a flame glows even in shadow."));
            }
        }
        changed |= property::Checkbox("Receive Point Lights", &particle.punctualLighting);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Receives Point / Spot / area lights at the particle center (smoke next to a torch is lit).\n"
                              "The light list is scanned per pixel, so it is heavy for smoke that covers the screen."));

        if (property::Checkbox("Volumetric Smoke", &particle.volumetric)) {
            if (particle.volumetric) {
                particle.sixWayLighting = false;
            }
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Ray-marches a density field inside the billboard to give thickness.\n"
                              "Even when the camera moves around, it does not look like \"a sheet of paper turning\".\n"
                              "Color is built from the density field without textures, so it is mutually exclusive with Six-way."));
        if (particle.volumetric) {
            changed |= property::DragInt("Volumetric Steps", &particle.volumetricSteps, 1, 1, 64);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Number of loop iterations per pixel. Higher is smoother but heavier."));
            }
            changed |= property::DragFloat("Density", &particle.volumetricDensity, 0.01f, 0.0f, 20.0f);
            changed |= property::SliderFloat("Anisotropy", &particle.volumetricAnisotropy, -0.95f, 0.95f);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Positive values give forward scattering. When back-lit, the edges of the smoke glow."));
            }
            changed |= property::DragFloat("Noise Scale", &particle.volumetricNoiseScale, 0.05f, 0.0f, 32.0f);
            if (renderer::GetBlendModeTraits(material.blendMode).accumulates) {
                widgets::NoteText(LOCT("The output is premultiplied alpha. Premultiplied blending is recommended."));
            }
        }
    }

    ImGui::SeparatorText(LOC("Shadows"));
    {
        changed |= property::Checkbox("Receive Shadows", &particle.receiveShadows);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Darkens particles in shadow.\n"
                              "This is the biggest reason smoke and dust look lifted off the background.\n"
                              "For emissive (additive) effects, normally leave it off."));
        if (particle.receiveShadows) {
            changed |= property::SliderFloat("Shadow Strength", &particle.shadowStrength, 0.0f, 1.0f);
            if (renderer::GetBlendModeTraits(material.blendMode).accumulates)
                widgets::NoteText(LOCT("With additive blending, shadow darkening is hard to see. Alpha / Premultiplied is recommended for smoke."));
        }
        // 自己影。受け影とは別の現象なので、別のスライダーとして並べる。
        changed |= property::DragFloat("Self Shadow", &particle.selfShadowStrength,
                                    0.01f, 0.0f, 8.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                LOCT("Density of the shadow the particle group casts on itself (0 disables).\n"
                "Received shadows only handle \"shadows cast by other objects\", so without this\n"
                "the lighting stays uniform however many particles overlap, and thick smoke or clouds look flat.\n"
                "When enabled, an extra pass accumulating density as seen from the light runs, and GPU simulation cannot be used."));
        if (particle.selfShadowStrength > 0.0f)
            widgets::NoteText(LOCT("An approximation that attenuates by the Beer-Lambert law from the density on the light side. It aims to express thickness, not physical accuracy."));
    }

    ImGui::PopID();
    return changed;
}

} // namespace fbzz::editor
