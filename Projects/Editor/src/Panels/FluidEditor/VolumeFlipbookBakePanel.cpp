/// @file    VolumeFlipbookBakePanel.cpp
/// @brief   Volume Flipbook Baker パネルの ImGui UI とベイク・プレビューの駆動。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Panels/FluidEditor/VolumeFlipbookBakePanel.hpp>

#include "VolumeFlipbookComparePreview.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <system_error>

namespace fbzz::editor {
namespace {

constexpr int kVolumeResolutions[] = { 32, 48, 64, 96, 128, 160 };
constexpr int kTileSizes[] = { 128, 256, 512 };
constexpr float kPreviewSides[] = { 256.0f, 384.0f, 512.0f };
constexpr ImU32 kWarningColor = IM_COL32(255, 80, 60, 255);
constexpr ImU32 kLightColor = IM_COL32(255, 214, 90, 255);
/// @note 一発ものを最後まで再生したあと、頭へ戻る前に止めておく時間 [秒]。
constexpr float kCompareHoldSeconds = 0.5f;

/// @note 生成物はプロジェクトの Generated 配下へ出し、エンジン同梱の Assets を変更しない。
/// @note Procedural Flipbook Generator と同じ置き場。
std::string GeneratedDirectory(const std::string& projectRoot, const char* relative)
{
    if (projectRoot.empty()) {
        return relative;
    }
    return projectRoot + "/" + relative;
}

template <std::size_t N>
bool ComboFromList(const char* label, int& value, const int (&items)[N])
{
    char preview[16]{};
    std::snprintf(preview, sizeof(preview), "%d", value);
    bool changed = false;
    if (ImGui::BeginCombo(LOC(label), preview)) {
        for (const int item : items) {
            char text[16]{};
            std::snprintf(text, sizeof(text), "%d", item);
            if (ImGui::Selectable(text, item == value)) {
                value = item;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

/// @brief HDR のリニア色を、グラデーションのバーに塗る表示色へ変換する。
ImU32 ToDisplayColor(const math::Vector3& linear)
{
    const auto encode = [](float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f); };
    return ImGui::ColorConvertFloat4ToU32({ encode(linear.x), encode(linear.y), encode(linear.z), 1.0f });
}

bool DrawRamp(asset::VolumeColorRamp& ramp)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = (std::max)(ImGui::CalcItemWidth(), 64.0f);
    const float height = ImGui::GetFrameHeight();
    constexpr int kSegments = 48;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (int i = 0; i < kSegments; ++i) {
        const float t0 = static_cast<float>(i) / kSegments;
        const float t1 = static_cast<float>(i + 1) / kSegments;
        const math::Vector3 color = asset::EvaluateVolumeRamp(ramp, (t0 + t1) * 0.5f);
        drawList->AddRectFilled({ origin.x + width * t0, origin.y }, { origin.x + width * t1, origin.y + height },
                                ToDisplayColor(color));
    }
    ImGui::Dummy({ width, height });

    bool changed = false;
    for (int i = 0; i < asset::kVolumeRampStops; ++i) {
        auto& stop = ramp.stops[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        changed |= ImGui::ColorEdit3("##Color", &stop.color.x,
                                     ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
        ImGui::SameLine();
        ImGui::SetNextItemWidth((std::max)(width - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x, 32.0f));
        // 両隣の点を越えさせない。シェーダーは位置が昇順だと決め打ちで区間を探す。
        const float lower = i > 0 ? ramp.stops[static_cast<std::size_t>(i - 1)].position : 0.0f;
        const float upper = i + 1 < asset::kVolumeRampStops ? ramp.stops[static_cast<std::size_t>(i + 1)].position : 1.0f;
        changed |= ImGui::SliderFloat("##Position", &stop.position, lower, (std::max)(lower, upper), "%.2f");
        ImGui::PopID();
    }
    return changed;
}

bool DrawEmitterSettings(asset::VolumeEmitterSettings& e)
{
    bool changed = false;
    changed |= property::Checkbox("Burst", &e.burst);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("On: everything bursts out at frame 0 (one-shot)\n"
                               "Off: keeps emitting at a fixed interval (can loop)"));
    }
    changed |= ImGui::DragInt(e.burst ? LOC("Count") : LOC("Count / sec"), &e.count, 1.0f, 1, 512);
    changed |= property::DragFloat3("Origin", &e.origin.x, 0.01f, -1.0f, 1.0f);
    changed |= property::DragFloat("Origin Radius", &e.originRadius, 0.005f, 0.0f, 0.5f);
    changed |= property::DragFloat3("Direction", &e.direction.x, 0.01f, -1.0f, 1.0f);
    changed |= property::SliderFloat("Cone Angle", &e.coneAngleDegrees, 0.0f, 180.0f, "%.0f deg");
    changed |= property::DragFloat("Speed", &e.speed, 0.01f, 0.0f, 5.0f);
    changed |= property::SliderFloat("Speed Random", &e.speedRandom, 0.0f, 1.0f);
    changed |= property::DragFloat3("Gravity", &e.gravity.x, 0.01f, -10.0f, 10.0f);
    changed |= property::DragFloat("Drag", &e.drag, 0.01f, 0.0f, 10.0f);
    changed |= property::DragFloat("Lifetime", &e.lifetime, 0.01f, 0.05f, 10.0f, "%.2f s");
    changed |= property::SliderFloat("Lifetime Random", &e.lifetimeRandom, 0.0f, 1.0f);
    changed |= property::DragFloat("Fade In", &e.fadeIn, 0.01f, 0.0f, 5.0f, "%.2f s");
    changed |= property::DragFloat("Fade Out", &e.fadeOut, 0.01f, 0.0f, 5.0f, "%.2f s");
    changed |= property::DragFloat("Radius", &e.radius, 0.002f, 0.005f, 0.5f);
    changed |= property::SliderFloat("Radius Random", &e.radiusRandom, 0.0f, 1.0f);
    changed |= property::DragFloat("Growth", &e.growth, 0.01f, 0.1f, 5.0f, "x%.2f");
    changed |= property::DragFloat("Spin", &e.spin, 0.05f, 0.0f, 20.0f, "%.2f rad/s");
    changed |= property::DragFloat("Density", &e.density, 0.01f, 0.0f, 5.0f);
    changed |= property::SliderFloat("Temperature", &e.temperature, 0.0f, 1.0f);
    changed |= property::DragFloat("Cooling Time", &e.coolingTime, 0.01f, 0.01f, 10.0f, "%.2f s");
    changed |= property::SliderFloat("Liquid", &e.liquid, 0.0f, 1.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("0 = smoke / 1 = liquid (has surface and reflections). How it is drawn is set in Look > Liquid."));
    }
    changed |= property::SliderFloat("Noise Scale", &e.noiseScale, 0.0f, 1.0f);
    changed |= property::DragFloat("Stretch", &e.stretch, 0.01f, 1.0f, 6.0f);
    changed |= property::DragFloat("Stretch / Speed", &e.stretchPerSpeed, 0.01f, 0.0f, 5.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("Elongation along the direction of travel = Stretch + Stretch/Speed x speed. Faster droplets become longer streaks."));
    }
    changed |= ImGui::DragFloatRange2(LOC("Color Key"), &e.colorKeyMin, &e.colorKeyMax, 0.01f, 0.0f, 1.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("Chosen randomly from this range per puff, and picks a color from Look > Albedo Ramp."));
    }
    return changed;
}

std::string DescribeFrameRange(const std::vector<std::uint8_t>& issues, std::uint8_t bit)
{
    int first = -1;
    int last = -1;
    for (int i = 0; i < static_cast<int>(issues.size()); ++i) {
        if ((issues[static_cast<std::size_t>(i)] & bit) == 0) {
            continue;
        }
        if (first < 0) {
            first = i;
        }
        last = i;
    }
    if (first < 0) {
        return {};
    }
    return first == last ? LOCT("Frame ") + std::to_string(first)
                         : LOCT("Frame ") + std::to_string(first) + LOCT("-") + std::to_string(last);
}

std::string StemOf(const std::string& path)
{
    return util::path_util::ToUtf8(util::path_util::FromUtf8(path).stem());
}

} // namespace

VolumeFlipbookBakePanel::VolumeFlipbookBakePanel()
    : m_compare(std::make_unique<VolumeFlipbookComparePreview>())
{
}

VolumeFlipbookBakePanel::~VolumeFlipbookBakePanel() = default;

void VolumeFlipbookBakePanel::OnInit(EditorContext& ctx)
{
    m_resources = ctx.resources;
    std::snprintf(m_baseName.data(), m_baseName.size(), "%s", "VolumeFlipbook");
}

void VolumeFlipbookBakePanel::OnShutdown()
{
    // 共有 Baker の GPU 資源は FluidBakeService::Shutdown が返す。
    if (m_resources == nullptr) {
        return;
    }
    m_compare->Release(*m_resources);
}

void VolumeFlipbookBakePanel::MarkSettingsChanged()
{
    m_previewDirty = true;
    m_framingDirty = true;
}

float VolumeFlipbookBakePanel::BakeDuration() const
{
    return static_cast<float>((std::max)(m_settings.source.frameCount, 1)) * m_settings.source.frameDt;
}

float VolumeFlipbookBakePanel::PreviewWidth(float aspect) const
{
    const float available = ImGui::GetContentRegionAvail().x;
    if (m_previewSize >= 3) {
        return (std::max)(available, 64.0f);
    }
    return (std::min)(kPreviewSides[std::clamp(m_previewSize, 0, 2)] * aspect, (std::max)(available, 64.0f));
}

bool VolumeFlipbookBakePanel::JobActive(const EditorContext& ctx) const
{
    if (m_jobId == 0 || ctx.fluidBake == nullptr) {
        return false;
    }
    const FluidJobStatus* status = ctx.fluidBake->Find(m_jobId);
    return status != nullptr && !status->Finished();
}

void VolumeFlipbookBakePanel::HandleFinishedJob(EditorContext& ctx)
{
    if (m_jobId == 0 || ctx.fluidBake == nullptr) {
        return;
    }
    FluidBakeService& service = *ctx.fluidBake;
    const FluidJobStatus* status = service.Find(m_jobId);
    if (status == nullptr) {
        m_jobId = 0;
        return;
    }
    if (!status->Finished()) {
        return;
    }
    const std::uint32_t id = m_jobId;
    m_jobId = 0;
    m_status = status->message;
    m_statusIsError = status->state != FluidJobState::Done;
    const std::string materialPath = status->materialPath;
    m_lastResult = {};
    if (const asset::VolumeFlipbookBakeResult* result = service.FindVolumeResult(id)) {
        m_lastResult = *result;
    }
    if (const asset::VolumeFlipbookBakeSettings* settings = service.FindVolumeSettings(id)) {
        m_lastBakeSettings = *settings;
    }
    if (m_lastResult.success) {
        if (!materialPath.empty() && m_materialPath.empty()) {
            m_materialPath = NormalizeAssetPath(materialPath);
        }
        asset::BakedVolumeFlipbook baked;
        std::string error;
        if (service.TakeBakedVolumeFlipbook(id, baked)) {
            if (m_compare->Upload(*ctx.resources, std::move(baked), error)) {
                m_compareTime = 0.0f;
                m_comparePlaying = true;
                m_selectFlipbookTab = true;
            } else {
                m_status += "\n" + error;
            }
        }
    }
    // ベイクの最後のコマは表示用の変換をせずに描いてある。プレビューを描き直す。
    m_previewDirty = true;
}

void VolumeFlipbookBakePanel::OnBeforeBegin(EditorContext& ctx)
{
    static_cast<void>(ctx);
}

void VolumeFlipbookBakePanel::OnRenderFrame(EditorContext& ctx)
{
    if ((!visible && !m_apiPreview && m_jobId == 0) || ctx.renderer == nullptr || ctx.resources == nullptr || ctx.fluidBake == nullptr) {
        return;
    }
    FluidBakeService& service = *ctx.fluidBake;

    if (m_framingDirty) {
        m_framing = asset::AnalyzeVolumeFraming(m_settings);
        m_framingDirty = false;
    }
    HandleFinishedJob(ctx);

    const float delta = ImGui::GetIO().DeltaTime;
    if (!service.IsVolumeBakerFree()) {
        // 焼き (か AI のプレビュー) が共有 Baker を使っている。空いたら描き直す。
        m_previewDirty = true;
    } else {
        if (m_playing) {
            m_previewTime = std::fmod(m_previewTime + delta * m_playSpeed, (std::max)(BakeDuration(), 1.0e-3f));
            m_previewDirty = true;
        }
        if (m_previewDirty) {
            asset::VolumePreviewOptions options;
            options.view = m_view == VolumeView::Alpha ? asset::VolumePreviewView::Alpha : asset::VolumePreviewView::Color;
            options.background = m_background;
            if (service.RecordVolumePreview(ctx, m_settings, m_previewTime, options)) {
                m_previewDirty = false;
            }
        }
    }

    if (m_compare->HasFlipbook()) {
        if (m_comparePlaying) {
            const float fps = (std::max)(m_compareFps, 0.1f);
            const float frames = static_cast<float>(m_compare->FrameCount());
            const float cycle = m_compare->Loops() ? frames / fps : frames / fps + kCompareHoldSeconds;
            m_compareTime = std::fmod(m_compareTime + delta, (std::max)(cycle, 1.0e-3f));
        }
        m_compare->Render(*ctx.renderer, *ctx.resources, m_compareTime, m_compareFps, m_strengthScale, m_background);
    }
}

void VolumeFlipbookBakePanel::OnRenderContent(EditorContext& ctx)
{
    const bool busy = JobActive(ctx);
    ImGui::BeginDisabled(busy);
    if (ImGui::CollapsingHeader(LOC("Source"), ImGuiTreeNodeFlags_DefaultOpen)) {
        DrawSourceSettings(ctx);
    }
    if (ImGui::CollapsingHeader(LOC("Look"), ImGuiTreeNodeFlags_DefaultOpen)) {
        DrawLookSettings();
    }
    ImGui::EndDisabled();
    DrawFramingWarnings();

    if (ImGui::BeginTabBar("VolumeFlipbookTabs")) {
        if (ImGui::BeginTabItem("Volume")) {
            DrawVolumeTab(ctx);
            ImGui::EndTabItem();
        }
        const ImGuiTabItemFlags flipbookFlags = m_selectFlipbookTab ? ImGuiTabItemFlags_SetSelected : 0;
        m_selectFlipbookTab = false;
        if (ImGui::BeginTabItem("Flipbook", nullptr, flipbookFlags)) {
            DrawFlipbookTab(ctx);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    DrawBake(ctx);
    DrawApply(ctx);
}

void VolumeFlipbookBakePanel::DrawSourceSettings(EditorContext& /*ctx*/)
{
    auto& source = m_settings.source;
    bool changed = false;

    ImGui::TextDisabled(LOCT("3D preview and baking of a .fluid are done in the Fluid Editor"));

    if (ImGui::BeginCombo(LOC("Preset"), source.preset.c_str())) {
        for (const asset::VolumeSourceDesc& desc : asset::VolumeSources()) {
            const bool selected = desc.name == source.preset;
            if (ImGui::Selectable(desc.name.c_str(), selected) && !selected) {
                source.preset = desc.name;
                // 似合う Look (液体の色・炎の明るさ) はソースごとに違う。選び直したら推奨へ寄せる。
                asset::ApplyVolumeSourceLook(m_settings);
                changed = true;
            }
            if (ImGui::IsItemHovered() && !desc.description.empty()) {
                ImGui::SetTooltip("%s", desc.description.c_str());
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (const asset::VolumeSourceDesc* desc = asset::FindVolumeSource(source.preset); desc == nullptr) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, LOCT("Unregistered source: %s"), source.preset.c_str());
    } else if (!desc->description.empty()) {
        ImGui::TextDisabled("%s", desc->description.c_str());
    }
    int seed = static_cast<int>(source.seed);
    if (property::DragInt("Seed", &seed, 1.0f, 0, 1000000)) {
        source.seed = static_cast<std::uint32_t>((std::max)(seed, 0));
        changed = true;
    }

    changed |= property::DragInt("Frames", &source.frameCount, 1.0f, 2, 256);
    changed |= property::DragInt("Columns (0 = auto)", &m_settings.columns, 1.0f, 0, 64);
    float framesPerSecond = 1.0f / source.frameDt;
    if (property::DragFloat("Frames Per Second", &framesPerSecond, 0.5f, 4.0f, 120.0f, "%.1f")) {
        source.frameDt = 1.0f / std::clamp(framesPerSecond, 4.0f, 120.0f);
        changed = true;
    }
    changed |= property::DragFloat("Start Time (-1 = preset)", &source.startTime, 0.01f, -1.0f, 30.0f, "%.2f");
    if (asset::VolumeSourceCanLoop(source)) {
        changed |= property::Checkbox("Loop", &source.loop);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Adjusts the spawn interval so the last frame connects exactly to the first.\n"
                                   "The material plays in FPS mode."));
    }
    if (source.preset == asset::kVolumeEmitterSourceName
        && ImGui::TreeNodeEx(LOC("Emitter"), ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= DrawEmitterSettings(source.emitter);
        ImGui::TreePop();
    }
    changed |= ComboFromList("Volume Resolution", m_settings.volumeResolution, kVolumeResolutions);
    changed |= ComboFromList("Tile Size", m_settings.tileSize, kTileSizes);
    changed |= property::DragFloat("Noise Frequency", &m_settings.noise.frequency, 0.05f, 0.25f, 8.0f);
    changed |= property::SliderFloat("Noise Amplitude", &m_settings.noise.amplitude, 0.0f, 1.0f);
    property::InputText("Output Name", m_baseName.data(), m_baseName.size());

    const asset::FlipbookGrid grid = asset::ComputeFlipbookGrid(source.frameCount, m_settings.columns);
    ImGui::TextDisabled(LOCT("Atlas: %d x %d frames / %d x %d px"), grid.columns, grid.rows,
                        grid.columns * m_settings.tileSize, grid.rows * m_settings.tileSize);
    if (changed) {
        MarkSettingsChanged();
    }
}

void VolumeFlipbookBakePanel::DrawLookSettings()
{
    bool changed = false;
    if (ImGui::SmallButton(LOC("Reset Look"))) {
        asset::ApplyVolumeSourceLook(m_settings);
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("Restore the recommended Look of the selected source (camera and light direction are kept)."));
    }
    changed |= property::SliderFloat("Camera Yaw", &m_settings.cameraYawDegrees, -180.0f, 180.0f, "%.0f deg");
    changed |= property::DragFloat("Framing", &m_settings.halfExtent, 0.01f, 0.3f, 2.0f);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Half-width of the area each tile captures. 1 fits the box [-1,1] exactly.\n"
                               "Smaller makes the smoke appear larger but clips more easily at the edges."));
    changed |= property::SliderFloat("Light Yaw", &m_settings.lightYawDegrees, -180.0f, 180.0f, "%.0f deg");
    changed |= property::SliderFloat("Light Pitch", &m_settings.lightPitchDegrees, -10.0f, 90.0f, "%.0f deg");
    changed |= property::ColorEdit3("Light Color", &m_settings.lightColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
    changed |= property::ColorEdit3("Ambient", &m_settings.ambient.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
    changed |= property::DragFloat("Extinction", &m_settings.extinction, 0.1f, 0.0f, 100.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("Smoke density. Liquid density is Liquid > Extinction."));
    }
    changed |= property::SliderFloat("Anisotropy", &m_settings.anisotropy, -0.9f, 0.9f);
    changed |= property::DragFloat("Emission", &m_settings.emissionIntensity, 0.1f, 0.0f, 100.0f);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("Brightness of the opaque fire core (temperature 1). Changing the smoke density (Extinction) does not change the brightness."));
    }
    changed |= property::DragFloat("Exposure", &m_settings.exposure, 0.01f, 0.01f, 8.0f);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Multiplier when HDR color is reduced to 8 bit.\n"
                               "The material's HDR Emissive gets 1/Exposure to restore the brightness."));
    changed |= property::DragInt("Ray Steps", &m_settings.raySteps, 1.0f, 16, 512);
    changed |= property::DragInt("Shadow Steps", &m_settings.shadowSteps, 1.0f, 1, 64);
    changed |= property::Checkbox("Six-way Lightmaps", &m_settings.sixWayLightmaps);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Also bakes 6-way lightmaps (_6wayP / _6wayN) in addition to the color Atlas.\n"
                               "Shading wraps around even if the light direction changes at runtime (baking takes longer)."));

    if (ImGui::TreeNodeEx(LOC("Quality"), ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= property::SliderInt("Scattering Octaves", &m_settings.scatteringOctaves, 1, 6);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Number of multiple-scattering steps (1 = single scattering).\n"
                                   "More steps let light reach deeper into the smoke, making it softly lit from inside."));
        changed |= property::SliderFloat("Sky Occlusion", &m_settings.skyOcclusion, 0.0f, 1.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("How much of the ambient light is blocked by smoke piled above. The underside of the smoke gets darker, giving the mass weight."));
        }
        changed |= property::SliderFloat("Detail Strength", &m_settings.detailStrength, 0.0f, 1.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Adds detail finer than the grid with noise carried along the flow.\n"
                                   "The lower the solve resolution, the stronger the effect."));
        if (m_settings.detailStrength > 0.0f) {
            changed |= property::DragFloat("Detail Scale", &m_settings.detailScale, 0.1f, 1.0f, 32.0f);
            changed |= property::DragFloat("Detail Period", &m_settings.detailPeriod, 0.01f, 0.1f, 4.0f, "%.2f s");
        }
        changed |= property::SliderInt("Supersampling", &m_settings.supersampling, 1, 3, "x%d");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Only when baking, each frame is drawn at this scale and then downsampled (the preview is 1x).\n"
                                   "Jagged edges and flicker of thin streaks disappear."));
        changed |= property::Checkbox("Blackbody Emission", &m_settings.blackbodyEmission);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(LOCT("Decides the emission color from temperature via blackbody radiation (luminance is temperature to the 4th power).\n"
                                   "Only the core is white and it gets darker red outward, like a real flame."));
        if (m_settings.blackbodyEmission)
            changed |= ImGui::DragFloatRange2(LOC("Kelvin"), &m_settings.blackbodyMinKelvin, &m_settings.blackbodyMaxKelvin,
                                              10.0f, 500.0f, 15000.0f, "%.0f K");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode(LOC("Albedo Ramp"))) {
        ImGui::TextDisabled(LOCT("puff Color Key -> smoke and liquid color"));
        changed |= DrawRamp(m_settings.albedoRamp);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode(LOC("Emission Ramp"))) {
        ImGui::TextDisabled(LOCT("Temperature -> emission color (left = cool / right = hottest)"));
        changed |= DrawRamp(m_settings.emissionRamp);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode(LOC("Liquid"))) {
        auto& liquid = m_settings.liquid;
        changed |= property::DragFloat("Threshold", &liquid.threshold, 0.005f, 0.05f, 1.5f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("The liquid surface is where the density crosses this value."));
        }
        changed |= property::DragFloat("Softness", &liquid.softness, 0.002f, 0.005f, 0.5f);
        changed |= property::DragFloat("Extinction", &liquid.extinction, 0.5f, 0.0f, 200.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Larger is more opaque (blood), smaller is more transparent (water)."));
        }
        changed |= property::DragFloat("Specular", &liquid.specular, 0.01f, 0.0f, 4.0f);
        changed |= property::DragFloat("Gloss", &liquid.gloss, 1.0f, 1.0f, 512.0f);
        changed |= property::SliderFloat("Fresnel F0", &liquid.fresnelF0, 0.0f, 0.2f, "%.3f");
        ImGui::TreePop();
    }
    if (changed) {
        MarkSettingsChanged();
    }
}

void VolumeFlipbookBakePanel::DrawFramingWarnings()
{
    if (m_framing.boxCutFrames == 0 && m_framing.tileCutFrames == 0 && m_framing.overflowFrames == 0) {
        return;
    }
    if (m_framing.overflowFrames > 0) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, LOCT("Too many puffs (max %u / limit %u): %s"),
                           m_framing.maxLivePuffs, asset::kVolumeFillMaxPuffs,
                           DescribeFrameRange(m_framing.frameIssues, asset::kFramingTooManyPuffs).c_str());
        ImGui::TextDisabled(LOCT("  Puffs beyond the limit are not drawn. Lower Count or Lifetime."));
    }
    if (m_framing.boxCutFrames > 0) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, LOCT("Smoke is cut off at the box faces: %s"),
                           DescribeFrameRange(m_framing.frameIssues, asset::kFramingCutByVolumeBox).c_str());
        ImGui::TextDisabled(LOCT("  Review the preset, Start Time and frame count, or lower Noise Amplitude."));
    }
    if (m_framing.tileCutFrames > 0) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, LOCT("Smoke is cut off at the tile edge: %s"),
                           DescribeFrameRange(m_framing.frameIssues, asset::kFramingCutByTileEdge).c_str());
        ImGui::TextDisabled(LOCT("  Increase Framing (as a particle it will look like a square plate)."));
    }
}

void VolumeFlipbookBakePanel::DrawDisplayControls()
{
    static constexpr const char* kBackgrounds[] = { "Dark", "Light", "Checker" };
    static constexpr const char* kSizes[] = { "256", "384", "512", "Fit" };
    int background = static_cast<int>(m_background);
    ImGui::SetNextItemWidth(110.0f);
    if (property::Combo("Background", &background, kBackgrounds, IM_ARRAYSIZE(kBackgrounds))) {
        m_background = static_cast<asset::VolumePreviewBackground>(background);
        m_previewDirty = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.0f);
    widgets::ItemCombo(LOC("Size"), &m_previewSize, kSizes, IM_ARRAYSIZE(kSizes));
}

void VolumeFlipbookBakePanel::DrawVolumeTab(EditorContext& ctx)
{
    if (ctx.fluidBake == nullptr) {
        return;
    }
    const asset::VolumeFlipbookBaker& baker = ctx.fluidBake->VolumeBaker();
    const bool busy = !ctx.fluidBake->IsVolumeBakerFree();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(m_playing ? LOC("Pause") : LOC("Play"), { 64.0f, 0.0f })) {
        m_playing = !m_playing;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::DragFloat(LOC("Speed"), &m_playSpeed, 0.01f, 0.05f, 4.0f, "%.2fx");
    const float duration = BakeDuration();
    if (property::SliderFloat("Time", &m_previewTime, 0.0f, duration, "%.2f s")) {
        m_playing = false;
        m_previewDirty = true;
    }
    static constexpr const char* kViews[] = { "Color", "Alpha", "Motion", "6-way +", "6-way -" };
    int view = static_cast<int>(m_view);
    ImGui::SetNextItemWidth(110.0f);
    if (property::Combo("View", &view, kViews, IM_ARRAYSIZE(kViews))) {
        m_view = static_cast<VolumeView>(view);
        m_previewDirty = true;
    }
    ImGui::SameLine();
    DrawDisplayControls();
    ImGui::SameLine();
    ImGui::Checkbox(LOC("Light Arrow"), &m_showLightArrow);
    ImGui::EndDisabled();

    const auto target = baker.PreviewTarget();
    if (!target.IsValid() || ctx.imguiRenderer == nullptr || ctx.resources == nullptr) {
        if (!baker.Result().message.empty() && !busy) {
            ImGui::TextColored({ 1.0f, 0.4f, 0.3f, 1.0f }, "%s", LOCT(baker.Result().message.c_str()));
        }
        return;
    }
    void* rawId = ctx.imguiRenderer->GetImTextureID(target, *ctx.resources, 0);
    if (rawId == nullptr) {
        return;
    }

    const float side = PreviewWidth(1.0f);
    // RT は 4 枚のタイルが横に並ぶ [色 | 速度 | 6-way + | 6-way -]。
    const int tileIndex = m_view == VolumeView::Motion           ? 1
                        : m_view == VolumeView::SixWayPositive   ? 2
                        : m_view == VolumeView::SixWayNegative   ? 3
                                                                 : 0;
    const float u0 = static_cast<float>(tileIndex) * 0.25f;
    ImGui::Image(widgets::ToImTextureID(rawId), { side, side }, { u0, 0.0f }, { u0 + 0.25f, 1.0f });
    const ImVec2 imageMin = ImGui::GetItemRectMin();
    const ImVec2 imageMax = ImGui::GetItemRectMax();
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    const int frames = (std::max)(m_settings.source.frameCount, 1);
    const int frame = std::clamp(static_cast<int>(m_previewTime / m_settings.source.frameDt), 0, frames - 1);
    const std::uint8_t issues = frame < static_cast<int>(m_framing.frameIssues.size())
        ? m_framing.frameIssues[static_cast<std::size_t>(frame)] : 0;
    if (issues != 0 && !busy) {
        drawList->AddRect(imageMin, imageMax, kWarningColor, 0.0f, 0, 3.0f);
        const char* label = (issues & asset::kFramingCutByVolumeBox) ? LOCT("Cut by the box face")
            : (issues & asset::kFramingCutByTileEdge)                ? LOCT("Cut by the tile edge")
                                                                     : LOCT("Too many puffs");
        drawList->AddText({ imageMin.x + 6.0f, imageMax.y - 20.0f }, kWarningColor, label);
    }

    if (m_showLightArrow && m_view != VolumeView::Motion && !busy) {
        const asset::VolumeFlipbookCamera camera = asset::ComputeVolumeFlipbookCamera(m_settings);
        const float screenX = math::Vector3::Dot(camera.toLight, camera.right);
        const float screenY = -math::Vector3::Dot(camera.toLight, camera.up);
        const float depth = math::Vector3::Dot(camera.toLight, camera.forward);
        const ImVec2 center = { (imageMin.x + imageMax.x) * 0.5f, (imageMin.y + imageMax.y) * 0.5f };
        const ImVec2 tip = { center.x + screenX * side * 0.42f, center.y + screenY * side * 0.42f };
        drawList->AddLine(center, tip, kLightColor, 2.0f);
        drawList->AddCircleFilled(tip, 5.0f, kLightColor);
        // 奥から当たる光 (逆光) と手前から当たる光 (順光) は、画面上の矢印だけでは区別できない。
        const char* facing = depth > 0.3f ? LOCT("Light (backlit)") : depth < -0.3f ? LOCT("Light (front lit)") : "Light";
        drawList->AddText({ tip.x + 8.0f, tip.y - 8.0f }, kLightColor, facing);
    }

    ImGui::TextDisabled(LOCT("Frame %d / %d"), frame, frames - 1);
    if (m_view == VolumeView::Motion) {
        ImGui::TextDisabled(LOCT("Red = moves right / green = moves down (gray is still)"));
    }
    if (m_view == VolumeView::SixWayPositive || m_view == VolumeView::SixWayNegative)
        ImGui::TextDisabled(m_settings.sixWayLightmaps
                                ? LOCT("R / G / B = brightness when light comes from right / up / back (-: left / down / front)")
                                : LOCT("Enable Look > Six-way Lightmaps to show this"));
}

void VolumeFlipbookBakePanel::DrawFlipbookTab(EditorContext& ctx)
{
    if (!m_compare->HasFlipbook()) {
        ImGui::TextDisabled(LOCT("After a Bake, you can play the without-MV and with-MV versions side by side here."));
        return;
    }
    if (ImGui::Button(m_comparePlaying ? LOC("Pause") : LOC("Play"), { 64.0f, 0.0f })) {
        m_comparePlaying = !m_comparePlaying;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::DragFloat(LOC("Playback FPS"), &m_compareFps, 0.1f, 1.0f, 60.0f, "%.1f");
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Baked FPS"))) {
        m_compareFps = 1.0f / m_compare->FrameDt();
    }
    const int frames = m_compare->FrameCount();
    float framePosition = m_compareTime * m_compareFps;
    if (property::SliderFloat("Frame", &framePosition, 0.0f, static_cast<float>((std::max)(frames - 1, 1)), "%.2f")) {
        m_comparePlaying = false;
        m_compareTime = framePosition / (std::max)(m_compareFps, 0.1f);
    }
    ImGui::SetNextItemWidth(160.0f);
    property::SliderFloat("MV Strength", &m_strengthScale, 0.0f, 2.0f, "x%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Multiplier on the S used when baking. 1 is the correct value.\n"
                               "0 equals no MV, 2 overshoots (outlines flow backwards)."));
    ImGui::SameLine();
    DrawDisplayControls();

    if (ctx.imguiRenderer == nullptr || ctx.resources == nullptr) {
        return;
    }
    void* rawId = ctx.imguiRenderer->GetImTextureID(m_compare->Target(), *ctx.resources, 0);
    if (rawId == nullptr) {
        return;
    }
    const float width = PreviewWidth(2.0f);
    ImGui::Image(widgets::ToImTextureID(rawId), { width, width * 0.5f });
    const ImVec2 imageMin = ImGui::GetItemRectMin();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddText({ imageMin.x + 6.0f, imageMin.y + 4.0f }, IM_COL32(235, 235, 235, 255), LOCT("No MV"));
    drawList->AddText({ imageMin.x + width * 0.5f + 6.0f, imageMin.y + 4.0f }, IM_COL32(235, 235, 235, 255), LOCT("With MV"));
    drawList->AddLine({ imageMin.x + width * 0.5f, imageMin.y }, { imageMin.x + width * 0.5f, imageMin.y + width * 0.5f },
                      IM_COL32(20, 20, 20, 255), 2.0f);

    ImGui::TextDisabled(LOCT("Frame %d -> next frame  blend %.2f   S = %.4f%s"), m_compare->CurrentFrame(),
                        m_compare->CurrentBlend(), m_compare->MotionStrength(), m_compare->Loops() ? LOCT("   (Loop)") : "");
    ImGui::TextDisabled(LOCT("The lower the Playback FPS, the better the difference in interpolation between frames shows."));
}

void VolumeFlipbookBakePanel::StartBake(EditorContext& ctx)
{
    if (ctx.fluidBake == nullptr) {
        return;
    }
    FluidJobError error;
    asset::VolumeFlipbookBakeSettings settings = m_settings;
    settings.outputDirectory = GeneratedDirectory(ctx.projectRoot, "Assets/Textures/Generated/VFX");
    settings.baseName = std::string(m_baseName.data()) + "_" + settings.source.preset + "_"
        + std::to_string(settings.source.seed);
    const std::uint32_t id = ctx.fluidBake->EnqueueVolumeBake(ctx, settings, error);
    if (id == 0) {
        m_status = error.message;
        m_statusIsError = true;
        return;
    }
    m_jobId = id;
    m_playing = false;
    m_status.clear();
}

void VolumeFlipbookBakePanel::DrawBake(EditorContext& ctx)
{
    ImGui::SeparatorText(LOC("Bake"));
    const FluidJobStatus* job = m_jobId != 0 && ctx.fluidBake != nullptr ? ctx.fluidBake->Find(m_jobId) : nullptr;
    if (job != nullptr && !job->Finished()) {
        if (job->state == FluidJobState::Queued) {
            ImGui::ProgressBar(0.0f, { -1.0f, 0.0f }, LOCT("Waiting (for the previous bake to finish)"));
        } else if (job->state == FluidJobState::Encoding) {
            ImGui::ProgressBar(1.0f, { -1.0f, 0.0f }, LOCT("Writing (BC7 compression)..."));
        } else {
            const asset::VolumeFlipbookBaker& baker = ctx.fluidBake->VolumeBaker();
            char overlay[32]{};
            std::snprintf(overlay, sizeof(overlay), "%d / %d", baker.CompletedFrames(),
                          (std::max)(baker.TotalFrames(), 1));
            ImGui::ProgressBar(job->progress, { -1.0f, 0.0f }, overlay);
        }
        if (ImGui::Button(LOC("Cancel"), { -1.0f, 0.0f })) {
            (void)ctx.fluidBake->Cancel(m_jobId);
        }
        ImGui::TextDisabled(LOCT("Baking continues even if you close the panel."));
        return;
    }
    if (ctx.fluidBake != nullptr && !ctx.fluidBake->IsVolumeBakerFree()) {
        ImGui::TextDisabled(LOCT("Another job (such as AI) is using the 3D Baker. This Bake will wait its turn."));
    }
    if (ImGui::Button(LOC("Bake"), { -1.0f, 0.0f })) {
        StartBake(ctx);
    }
    if (m_framing.boxCutFrames > 0 || m_framing.tileCutFrames > 0 || m_framing.overflowFrames > 0) {
        ImGui::TextDisabled(LOCT("A framing warning is shown. Baking as-is will include clipped frames."));
    }
    if (!m_status.empty()) {
        if (m_statusIsError) {
            ImGui::TextColored({ 1.0f, 0.4f, 0.3f, 1.0f }, "%s", m_status.c_str());
        } else {
            widgets::TextWrapped("%s", m_status.c_str());
        }
    }
    if (m_lastResult.success) {
        ImGui::TextDisabled("%s", NormalizeAssetPath(m_lastResult.colorPath).c_str());
        if (!m_lastResult.motionPath.empty()) {
            ImGui::TextDisabled("%s", NormalizeAssetPath(m_lastResult.motionPath).c_str());
        }
        if (!m_lastResult.sixWayPositivePath.empty()) {
            ImGui::TextDisabled("%s", NormalizeAssetPath(m_lastResult.sixWayPositivePath).c_str());
            ImGui::TextDisabled("%s", NormalizeAssetPath(m_lastResult.sixWayNegativePath).c_str());
        }
    }
}

void VolumeFlipbookBakePanel::DrawApply(EditorContext& ctx)
{
    ImGui::SeparatorText(LOC("Apply to Material"));
    property::AssetPathField("Particle Material", m_materialPath, ".mat", ctx.projectRoot);
    const bool busy = JobActive(ctx);
    ImGui::BeginDisabled(!m_lastResult.success || m_materialPath.empty() || busy);
    if (ImGui::Button(LOC("Apply"), { -1.0f, 0.0f })) {
        ApplyToMaterial(ctx);
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled(LOCT("Sets albedo / tex5 / frame layout / Frame Blending / Motion Strength /\n"
                             "Premultiplied / HDR Emissive together.\n"
                             "If 6-way was baked, the 6-way maps go into albedo / emissive so they follow the light."));

    ImGui::BeginDisabled(m_materialPath.empty() || busy);
    if (ImGui::Button(LOC("Preview as VFX"), { -1.0f, 0.0f })) {
        OpenInPrefabPreview(ctx);
    }
    ImGui::EndDisabled();
    if (ctx.InPrefabEditMode())
        // 編集中でも開ける。今のプレハブは保存して閉じてから切り替わる。
        ImGui::TextDisabled(LOCT("Saves the currently open Prefab and switches to the preview .vfx."));
    else
        ImGui::TextDisabled(LOCT("Creates a .vfx with a single emitter using this .mat and plays it in Prefab edit mode.\n"
                                 "The current scene is stashed and restored when the Prefab is closed."));
}

void VolumeFlipbookBakePanel::ApplyToMaterial(EditorContext& ctx)
{
    const std::string file = asset::AssetManager::ResolveAssetPath(m_materialPath);
    asset::MaterialAssetAuthoring oldAsset;
    if (file.empty() || !asset::LoadMaterialAssetFromFile(file, oldAsset)) {
        m_status = LOCT("Cannot load the material: ") + m_materialPath;
        m_statusIsError = true;
        return;
    }

    // ループ判定と FPS は «今の» 設定ではなく焼いたときの設定で決める。
    asset::MaterialAssetAuthoring newAsset = oldAsset;
    std::string error;
    if (!ApplyFluidBakeToMaterial(FluidMaterialSource::FromVolume(m_lastResult, m_lastBakeSettings), newAsset, error)) {
        m_status = error;
        m_statusIsError = true;
        return;
    }

    EditorContext* context = &ctx;
    const std::string project = ctx.projectRoot;
    const auto applyToDisk = [context, project, file](const asset::MaterialAssetAuthoring& value, std::string& reason) {
        if (context->projectRoot != project) {
            reason = LOCT("Project changed.");
            return false;
        }
        if (!asset::SaveMaterialAssetToFile(file, value)) {
            reason = LOCT("Material write failed.");
            return false;
        }
        asset::AssetManager::ReloadPath(file);
        context->requests.Post(request::RefreshAssetBrowser{});
        return true;
    };
    auto command = std::make_unique<CheckedLambdaCommand>("Apply Volume Flipbook", [applyToDisk, newAsset](std::string& reason) { return applyToDisk(newAsset, reason); }, [applyToDisk, oldAsset](std::string& reason) { return applyToDisk(oldAsset, reason); });
    std::string reason;
    const bool applied = ctx.undoStack ? ctx.undoStack->Execute(std::move(command)) : command->TryExecute(reason);
    if (!applied) {
        m_status = ctx.undoStack ? ctx.undoStack->LastDiagnostic() : reason;
        m_statusIsError = true;
        return;
    }
    m_status = LOCT("Applied: ") + m_materialPath;
    m_statusIsError = false;
}

void VolumeFlipbookBakePanel::OpenInPrefabPreview(EditorContext& ctx)
{
    const std::string materialPath = NormalizeAssetPath(m_materialPath);
    const std::string stem = StemOf(materialPath);
    const std::filesystem::path directory = GeneratedDirectory(ctx.projectRoot, "Assets/VFX/Generated");
    std::error_code directoryError;
    std::filesystem::create_directories(directory, directoryError);
    const std::filesystem::path file = directory / (stem + "_Preview.vfx");

    // 1 粒の寿命でアトラスを 1 周させる。焼いた長さそのままにすると、焼いたときの速さで動く。
    const int frames = m_lastResult.success ? m_lastResult.frameCount : m_settings.source.frameCount;
    const float frameDt = m_lastResult.success ? m_lastBakeSettings.source.frameDt : m_settings.source.frameDt;
    const float lifetime = (std::max)(static_cast<float>(frames) * frameDt, 0.1f);
    if (directoryError || !WriteSingleEmitterVfx(file, stem + "_Preview", materialPath, lifetime)) {
        m_status = LOCT("Cannot write the preview .vfx: ") + file.string();
        m_statusIsError = true;
        return;
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});

    OpArgs args;
    args.Set("path", file.generic_string());
    const OpResult result = InvokeOperator(ctx, "asset.open", args);
    m_status = result.ok ? LOCT("Opening in Prefab edit mode: ") + NormalizeAssetPath(file.generic_string())
                         : LOCT("Cannot open: ") + OperatorFailureReason(result);
    m_statusIsError = !result.ok;
}

} // namespace fbzz::editor
