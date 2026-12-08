/// @file    FluidRecipeWidgets.cpp
/// @brief   .fluid レシピの編集欄 (ImGui)。Fluid Editor の Properties と Outliner の追加メニューが使う
/// @author  Hasegawa Jin
/// @date    2026-09-12

#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Fluid/Authoring/FluidRecipeWidgets.hpp>

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Fluid/Operators/FluidOperatorEval.hpp>
#include <Fluid/Recipe/FluidRecipe.hpp>
#include <Engine/Asset/Fluid/Import/FluidSourceMaskLoader.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor::fluidui {

math::Vector3 EvaluateRamp(const fluid::FluidColorRamp& ramp, float t)
{
    const auto& stops = ramp.stops;
    if (t <= stops[0].position) {
        return stops[0].color;
    }
    for (int i = 1; i < fluid::kFluidRampStops; ++i) {
        const fluid::FluidColorStop& a = stops[static_cast<std::size_t>(i) - 1];
        const fluid::FluidColorStop& b = stops[static_cast<std::size_t>(i)];
        if (t <= b.position) {
            const float span = b.position - a.position;
            const float u = span > 1.0e-6f ? (t - a.position) / span : 1.0f;
            return math::Vector3::Lerp(a.color, b.color, u);
        }
    }
    return stops[fluid::kFluidRampStops - 1].color;
}

namespace {

using fluid::FluidKind;
using fluid::FluidShading;

constexpr ImVec4 kErrorColor{ 1.0f, 0.40f, 0.30f, 1.0f };
constexpr ImVec4 kWarnColor{ 1.0f, 0.75f, 0.30f, 1.0f };
/// @brief VolumeFlipbookBaker.cpp の kMaxFluidResolution。超えた値は黙ってここへ落とされるので UI で断っておく。
constexpr int kMaxCpuVolumeResolution = 96;

void Tooltip(const char* text)
{
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

std::filesystem::file_time_type FileStamp(const std::string& path)
{
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(util::path_util::FromUtf8(path), error);
    return error ? std::filesystem::file_time_type{} : stamp;
}

/// @name 色のグラデーション

float LinearToSrgb(float value)
{
    value = std::clamp(value, 0.0f, 1.0f);
    return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

float SrgbToLinear(float value)
{
    value = std::clamp(value, 0.0f, 1.0f);
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

/// @brief Albedo Ramp はリニアで持つが、Lit Color / Liquid Color は sRGB。見た目で比べられるよう画面では sRGB に直す。
/// @brief 発光のグラデーションは HDR なので 1 で切るだけにする (白飛びする芯も «白» として読める)。
ImVec4 RampDisplayColor(const fluid::FluidColorRamp& ramp, float t, bool perceptual)
{
    const math::Vector3 color = EvaluateRamp(ramp, t);
    if (perceptual) {
        return { LinearToSrgb(color.x), LinearToSrgb(color.y), LinearToSrgb(color.z), 1.0f };
    }
    return { (std::min)(color.x, 1.0f), (std::min)(color.y, 1.0f), (std::min)(color.z, 1.0f), 1.0f };
}

/// @name テクスチャ発生源のマスク (表示用)

/// @brief 16×16 の粗さで絵柄の見当だけ付ける。256² を毎フレーム描くとパネルが重くなる。
constexpr int kMaskPreviewCells = 16;
static_assert(fluid::kFluidSourceMaskSize % kMaskPreviewCells == 0);

struct SourceMaskPreview {
    std::string path; ///< マスク画像のパス。
    std::filesystem::file_time_type stamp{}; ///< 最後に読み込んだときのファイルの更新時刻。
    std::chrono::steady_clock::time_point checkedAt{}; ///< 最後に確認した時刻。
    bool checked = false; ///< 確認を済ませたか。
    bool loaded = false; ///< 読み込めたか。
    std::string error; ///< 読み込みに失敗したときのメッセージ。
    std::array<float, static_cast<std::size_t>(kMaskPreviewCells) * kMaskPreviewCells> cells{}; ///< 縮小したマスクのセルごとの値。
};

/// @brief 発生源の上限ぶんあれば足りる。溢れたら古いものから捨てる。
std::vector<SourceMaskPreview> s_maskPreviews;

void RebuildMaskPreview(SourceMaskPreview& preview)
{
    fluid::FluidSourceMask mask;
    preview.error.clear();
    preview.loaded = asset::LoadFluidSourceMask(preview.path, mask, &preview.error) && mask.IsValid();
    preview.cells.fill(0.0f);
    if (!preview.loaded) {
        return;
    }
    constexpr int kBlock = fluid::kFluidSourceMaskSize / kMaskPreviewCells;
    for (int y = 0; y < fluid::kFluidSourceMaskSize; ++y) {
        for (int x = 0; x < fluid::kFluidSourceMaskSize; ++x) {
            preview.cells[static_cast<std::size_t>((y / kBlock) * kMaskPreviewCells + x / kBlock)] +=
                mask.values[static_cast<std::size_t>(y) * fluid::kFluidSourceMaskSize + x];
        }
    }
    const float inverse = 1.0f / static_cast<float>(kBlock * kBlock);
    for (float& cell : preview.cells) {
        cell *= inverse;
    }
}

/// @brief 画像を描き直して保存したときにも追従させたいが、ディスクを見るのは 1 秒に 1 回まで。
/// @brief 返したポインタは次にこの関数を呼ぶまでしか使わないこと (追加で要素が動く)。
const SourceMaskPreview* FindSourceMaskPreview(const std::string& path)
{
    if (path.empty()) {
        return nullptr;
    }
    auto it = std::find_if(s_maskPreviews.begin(), s_maskPreviews.end(),
                           [&path](const SourceMaskPreview& preview) { return preview.path == path; });
    if (it == s_maskPreviews.end()) {
        if (s_maskPreviews.size() >= static_cast<std::size_t>(fluid::kMaxFluidSources)) {
            s_maskPreviews.erase(s_maskPreviews.begin());
        }
        SourceMaskPreview fresh;
        fresh.path = path;
        s_maskPreviews.push_back(std::move(fresh));
        it = s_maskPreviews.end() - 1;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!it->checked || now - it->checkedAt >= std::chrono::seconds(1)) {
        // Sprite 参照は «::sprite::» を落とした元画像を見る。付けたまま渡すと存在しない
        // ファイルの時刻 (既定値) で固まり、絵を描き直しても縮小画がそのままになる。
        std::string imagePath;
        std::string spriteToken;
        const bool isSprite = asset::ParseSpriteReference(path, imagePath, spriteToken);
        const std::string imageFile = asset::AssetManager::ResolveAssetPath(imagePath);
        std::filesystem::file_time_type stamp = FileStamp(imageFile);
        // 切り直し (.meta) でも矩形が変わる。新しいほうを代表にする。
        if (isSprite) {
            stamp = (std::max)(stamp, FileStamp(asset::MetaSidecarPath(imageFile)));
        }
        if (!it->checked || stamp != it->stamp) {
            it->stamp = stamp;
            RebuildMaskPreview(*it);
        }
        it->checked = true;
        it->checkedAt = now;
    }
    return &*it;
}

/// @name シミュレーション

bool EditGasSettings(fluid::FluidRecipe& recipe)
{
    fluid::FluidGasSettings& gas = recipe.gas;
    bool changed = false;
    bool autoGrid = gas.resolution <= 0;
    if (property::Checkbox("Auto Grid", &autoGrid)) {
        gas.resolution = autoGrid ? 0 : fluid::ResolveGasResolution(recipe);
        changed = true;
    }
    Tooltip(LOCT("Match the grid to the frame resolution (max 256).\n"
                 "If the grid is coarser than the frame, outlines stay blurry at the grid's coarseness even when baked large."));
    if (autoGrid) {
        ImGui::SameLine();
        ImGui::TextDisabled("= %d", fluid::ResolveGasResolution(recipe));
    } else {
        changed |= property::SliderInt("Grid Resolution", &gas.resolution, 32, 512);
        Tooltip(LOCT("One side of the solve grid. Doubling it makes baking about 8 times longer.\n"
                     "Finer than 256 is faster to get with Look's Detail and looks almost the same."));
    }
    changed |= property::DragFloat("Buoyancy", &gas.buoyancy, 0.01f, -10.0f, 20.0f);
    Tooltip(LOCT("Rise due to temperature. Negative makes it sink like cold air."));
    changed |= property::DragFloat("Weight", &gas.weight, 0.01f, 0.0f, 10.0f);
    Tooltip(LOCT("Sinking due to density. Raise it for dust clouds and heavy smoke."));
    changed |= property::DragFloat("Vorticity", &gas.vorticity, 0.01f, 0.0f, 4.0f);
    Tooltip(LOCT("Vorticity confinement. Restores fine swirls lost to numerical dissipation. Too high looks foamy."));
    changed |= property::DragFloat("Turbulence", &gas.turbulence, 0.01f, 0.0f, 10.0f);
    changed |= property::DragFloat("Turbulence Scale", &gas.turbulenceScale, 0.05f, 0.1f, 32.0f);
    changed |= property::DragFloat("Density Dissipation", &gas.densityDissipation, 0.01f, 0.0f, 10.0f);
    Tooltip(LOCT("Fade per second. Large for steam, small for ink."));
    changed |= property::DragFloat("Cooling", &gas.temperatureDissipation, 0.01f, 0.0f, 20.0f);
    Tooltip(LOCT("Cooling per second. This decides the flame length (larger means a shorter flame)."));
    changed |= property::DragFloat("Velocity Damping", &gas.velocityDamping, 0.01f, 0.0f, 10.0f);
    changed |= widgets::DragVec3("Wind", gas.wind, 0.01f);
    changed |= property::Checkbox("Floor", &gas.floor);
    Tooltip(LOCT("Closes the bottom edge as a floor. Gives flows that creep along the ground, like dust and pooled smoke."));
    changed |= property::SliderInt("Pressure Iterations", &gas.pressureIterations, 8, 200);
    Tooltip(LOCT("Number of pressure iterations. Too few makes the smoke shrink and swell."));
    changed |= property::Checkbox("Sharp Advection", &gas.sharpAdvection);
    Tooltip(LOCT("MacCormack advection. Smoke outlines stay sharp as the frames follow."));
    changed |= property::DragFloat("Detail Period", &gas.detailPeriod, 0.01f, 0.05f, 10.0f, "%.2f s");
    Tooltip(LOCT("Period over which detail noise is carried along the flow.\n"
                 "Longer stretches into streaks along the flow; shorter shows the swapping flicker."));
    if (ImGui::TreeNode("Combustion")) {
        ImGui::TextDisabled(LOCT("Nothing happens without Source Fuel. Explosion blasts come from Expansion."));
        changed |= property::DragFloat("Ignition Temperature", &gas.ignitionTemperature, 0.01f, 0.0f, 10.0f);
        changed |= property::DragFloat("Burn Rate", &gas.burnRate, 0.05f, 0.0f, 50.0f);
        changed |= property::DragFloat("Heat", &gas.burnHeat, 0.05f, 0.0f, 20.0f);
        changed |= property::DragFloat("Smoke", &gas.burnSmoke, 0.01f, 0.0f, 10.0f);
        changed |= property::DragFloat("Expansion", &gas.burnExpansion, 0.05f, 0.0f, 20.0f);
        ImGui::TreePop();
    }
    return changed;
}

bool EditLiquidSettings(fluid::FluidLiquidSettings& liquid)
{
    bool changed = false;
    changed |= property::DragInt("Max Particles", &liquid.maxParticles, 10.0f, 100, 20000);
    changed |= property::DragFloat("Particle Radius", &liquid.particleRadius, 0.0005f, 0.004f, 0.05f, "%.4f");
    Tooltip(LOCT("Liquid surface fineness. Smaller gives thinner threads and small droplets, but needs many more particles for the same amount."));
    changed |= property::DragFloat("Gravity", &liquid.gravity, 0.05f, -20.0f, 40.0f);
    changed |= property::SliderFloat("Viscosity", &liquid.viscosity, 0.0f, 1.0f);
    Tooltip(LOCT("Viscosity. Around 0.02 for water / 0.15 for blood / 0.5 for lava."));
    changed |= property::SliderFloat("Cohesion", &liquid.cohesion, 0.0f, 1.0f);
    Tooltip(LOCT("Cohesion. At 0 spray scatters like mist; at 1 it clumps into droplets."));
    changed |= property::SliderInt("Solver Iterations", &liquid.solverIterations, 1, 10);
    changed |= property::Checkbox("Floor", &liquid.floor);
    if (liquid.floor) {
        changed |= property::DragFloat("Floor Height", &liquid.floorHeight, 0.01f, -1.5f, 1.0f);
        changed |= property::SliderFloat("Floor Friction", &liquid.floorFriction, 0.0f, 2.0f);
    }
    changed |= property::DragFloat("Particle Lifetime", &liquid.particleLifetime, 0.01f, 0.0f, 30.0f,
                                liquid.particleLifetime <= 0.0f ? "infinite" : "%.2f s");
    Tooltip(LOCT("When positive, spray thins out as it fades."));
    return changed;
}

/// @name 部品 (発生源・力・障害物)

constexpr const char* kShapeNames[] = { "Sphere", "Box", "Cone", "Ring", "Texture", "Capsule", "Cylinder" };
constexpr const char* kForceTypeNames[] = { "Wind", "Attract", "Repulse", "Vortex", "Noise", "Drag" };
constexpr const char* kColliderShapeNames[] = { "Sphere", "Box", "Plane", "Capsule", "Cylinder" };
/// @brief ".sprite" = Sprite のコマも受ける (LoadFluidSourceMask が矩形で切り抜く)。FluidRecipe.cpp の
/// @brief SetFileExtensions と揃えること — Inspector のリフレクション欄が同じ値を使う。
constexpr const char* kSourceTextureFilter = ".sprite,.png,.tga,.jpg,.jpeg";

const char* ColliderShapeName(fluid::FluidColliderShape shape)
{
    const int index = static_cast<int>(shape);
    return index >= 0 && index < IM_ARRAYSIZE(kColliderShapeNames) ? kColliderShapeNames[index] : "?";
}

const char* ShapeName(fluid::FluidSourceShape shape)
{
    const int index = static_cast<int>(shape);
    return index >= 0 && index < IM_ARRAYSIZE(kShapeNames) ? kShapeNames[index] : "?";
}

const char* ForceTypeName(fluid::FluidForceType type)
{
    const int index = static_cast<int>(type);
    return index >= 0 && index < IM_ARRAYSIZE(kForceTypeNames) ? kForceTypeNames[index] : "?";
}

bool DragPair(const char* label, float& a, float& b, float speed, float min, float max)
{
    float values[2] = { a, b };
    if (!ImGui::DragFloat2(label, values, speed, min, max, "%.3f")) {
        return false;
    }
    a = values[0];
    b = values[1];
    return true;
}

/// @brief 部品の動き (時刻 → 中心からのずれ)。inheritTooltip が null なら «速さを引き継ぐ» を出さない (力には効かない)。
bool EditMotion(fluid::FluidMotion& motion, const char* inheritTooltip)
{
    bool changed = false;
    std::vector<fluid::FluidMotionKey>& keys = motion.keys;
    const bool open = ImGui::TreeNodeEx("##motion", ImGuiTreeNodeFlags_None, "Motion (%d keys)",
                                        static_cast<int>(keys.size()));
    Tooltip(LOCT("Time -> offset from the center. Straight lines between keys; before the first and after the last, the end key holds.\n"
                 "Time is the recipe clock (including Warmup)."));
    if (!open) {
        return false;
    }

    if (inheritTooltip != nullptr) {
        changed |= property::Checkbox("Inherit Velocity", &motion.inheritVelocity);
        Tooltip(inheritTooltip);
    }

    int removeIndex = -1;
    bool sortKeys = false;
    if (!keys.empty()
        && ImGui::BeginTable("##keys", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
        ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableHeadersRow();
        for (int k = 0; k < static_cast<int>(keys.size()); ++k) {
            fluid::FluidMotionKey& key = keys[static_cast<std::size_t>(k)];
            ImGui::PushID(k);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##time", &key.time, 0.01f, 0.0f, 60.0f, "%.2f s");
            // 並べ替えは手を離してから。ドラッグ中に行が入れ替わると、掴んでいる欄が別のキーを指してしまう。
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                sortKeys = true;
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= widgets::DragAxes("##offset", key.offset, 0.01f, -2.0f, 2.0f);
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("X")) {
                removeIndex = k;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    const bool full = keys.size() >= static_cast<std::size_t>(fluid::kMaxFluidMotionKeys);
    ImGui::BeginDisabled(full);
    if (ImGui::SmallButton("Add Key")) {
        fluid::FluidMotionKey key;
        if (!keys.empty()) {
            key = keys.back();
            key.time += 0.25f;
        }
        keys.push_back(key);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%d / %d", static_cast<int>(keys.size()), fluid::kMaxFluidMotionKeys);

    if (removeIndex >= 0) {
        keys.erase(keys.begin() + removeIndex);
        changed = true;
    }
    if (sortKeys) {
        std::stable_sort(keys.begin(), keys.end(),
                         [](const fluid::FluidMotionKey& a, const fluid::FluidMotionKey& b) { return a.time < b.time; });
        changed = true;
    }
    ImGui::TreePop();
    return changed;
}

/// @brief 部品の量のエンベロープ (時刻 → 倍率)。header は畳んだ見出しに出す «何に掛かるか»。
bool EditAmount(fluid::FluidAmount& amount, const char* header, const char* tooltip)
{
    bool changed = false;
    std::vector<fluid::FluidAmountKey>& keys = amount.keys;
    const bool open = ImGui::TreeNodeEx("##amount", ImGuiTreeNodeFlags_None, "%s (%d keys)", header,
                                        static_cast<int>(keys.size()));
    Tooltip(tooltip);
    if (!open) {
        return false;
    }

    int removeIndex = -1;
    bool sortKeys = false;
    if (!keys.empty()
        && ImGui::BeginTable("##amountkeys", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
        ImGui::TableSetupColumn("Scale", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableHeadersRow();
        for (int k = 0; k < static_cast<int>(keys.size()); ++k) {
            fluid::FluidAmountKey& key = keys[static_cast<std::size_t>(k)];
            ImGui::PushID(k);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##time", &key.time, 0.01f, 0.0f, 60.0f, "%.2f s");
            // 並べ替えは手を離してから (EditMotion と同じ理由: ドラッグ中に行が入れ替わると掴んだ欄がずれる)。
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                sortKeys = true;
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##scale", &key.scale, 0.01f, 0.0f, 8.0f, "x%.2f");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("X")) {
                removeIndex = k;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    const bool full = keys.size() >= static_cast<std::size_t>(fluid::kMaxFluidAmountKeys);
    ImGui::BeginDisabled(full);
    if (ImGui::SmallButton("Add Key##amount")) {
        fluid::FluidAmountKey key;
        if (!keys.empty()) {
            key = keys.back();
            key.time += 0.25f;
        }
        keys.push_back(key);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%d / %d", static_cast<int>(keys.size()), fluid::kMaxFluidAmountKeys);

    if (removeIndex >= 0) {
        keys.erase(keys.begin() + removeIndex);
        changed = true;
    }
    if (sortKeys) {
        std::stable_sort(keys.begin(), keys.end(),
                         [](const fluid::FluidAmountKey& a, const fluid::FluidAmountKey& b) { return a.time < b.time; });
        changed = true;
    }
    ImGui::TreePop();
    return changed;
}

fluid::FluidSource MakeDefaultSource(FluidKind kind, fluid::FluidSourceShape shape)
{
    using Shape = fluid::FluidSourceShape;
    fluid::FluidSource source;
    source.shape = shape;
    const bool liquid = IsLiquidKind(kind);
    if (liquid) {
        // 旧 Emitter の既定。重なって生まれた粒子は押し返されて弾けるため、0.15 秒に均して出す。
        source.velocity = { 0.0f, 2.5f, 0.0f };
        source.spread = 0.5f;
        source.count = 600;
        source.duration = 0.15f;
    }
    const float base = liquid ? 0.08f : 0.18f;
    switch (shape) {
    case Shape::Sphere:
        source.size = {base, base, base};
        break;
    case Shape::Box:
        source.size = {base * 1.5f, base * 0.5f, base * 1.5f};
        break;
    case Shape::Cone:
        source.size = {base, base * 3.0f, base};
        break;
    case Shape::Ring:
        // 2D は奥行きを見ないので、法線を奥へ向けておくと画面でもそのまま輪に見える。
        source.size = { base * 2.0f, base * 0.35f, base * 0.35f };
        source.direction = { 0.0f, 0.0f, 1.0f };
        break;
    case Shape::Texture:
        // 手前向きの板にしておくと、画像が 2D でもそのまま正面に見える。
        source.center = { 0.0f, 0.0f, 0.0f };
        source.size = { base * 2.5f, base * 2.5f, base * 0.5f };
        source.direction = { 0.0f, 0.0f, 1.0f };
        break;
    case Shape::Capsule:
        // 棒を寝かせた既定 (2D でも «横に伸びた形» として読める)。細く長いほうがカプセルらしい。
        source.size = { base * 0.5f, base * 2.0f, base * 0.5f };
        source.direction = { 1.0f, 0.0f, 0.0f };
        break;
    case Shape::Cylinder:
        // 立ち上る柱。軸は上向きのままにする。
        source.size = { base, base * 2.5f, base };
        break;
    }
    return source;
}

fluid::FluidCollider MakeDefaultCollider(fluid::FluidColliderShape shape)
{
    using Shape = fluid::FluidColliderShape;
    fluid::FluidCollider collider;
    collider.shape = shape;
    switch (shape) {
    case Shape::Sphere:
        collider.center = { 0.0f, 0.1f, 0.0f };
        collider.size = { 0.2f, 0.2f, 0.2f };
        break;
    case Shape::Box:
        collider.center = { 0.0f, 0.1f, 0.0f };
        collider.size = { 0.3f, 0.08f, 0.3f };
        break;
    case Shape::Plane:
        // 床は Simulation の Floor が持つので、既定は床と見分けの付く右の壁にする。
        collider.center = { 0.7f, 0.0f, 0.0f };
        collider.direction = { -1.0f, 0.0f, 0.0f };
        break;
    case Shape::Capsule:
        // 横棒。煙や飛沫が «乗り越える» のが分かる置き方にする。
        collider.center = { 0.0f, 0.1f, 0.0f };
        collider.size = { 0.08f, 0.3f, 0.08f };
        collider.direction = { 1.0f, 0.0f, 0.0f };
        break;
    case Shape::Cylinder:
        collider.center = { 0.0f, 0.1f, 0.0f };
        collider.size = { 0.15f, 0.25f, 0.15f };
        break;
    }
    return collider;
}

fluid::FluidForce MakeDefaultForce(fluid::FluidForceType type)
{
    using Type = fluid::FluidForceType;
    fluid::FluidForce force;
    force.type = type;
    switch (type) {
    case Type::Wind:
        force.direction = {1.0f, 0.0f, 0.0f};
        force.strength = 2.0f;
        break;
    case Type::Attract:
        force.strength = 3.0f;
        force.radius = 0.8f;
        break;
    case Type::Repulse:
        force.strength = 3.0f;
        force.radius = 0.5f;
        break;
    case Type::Vortex:
        force.direction = {0.0f, 0.0f, 1.0f};
        force.strength = 3.0f;
        force.radius = 0.8f;
        break;
    case Type::Noise:
        force.strength = 2.0f;
        break;
    case Type::Drag:
        force.strength = 1.5f;
        break;
    }
    return force;
}

/// @brief 画像が読めているかと、縮めたマスクの見当 (16×16) を出す。
void DrawTextureSourceStatus(const std::string& texture)
{
    if (texture.empty()) {
        ImGui::TextColored(kWarnColor, LOCT("No image is set, so it spawns in a plate shape."));
        return;
    }
    const SourceMaskPreview* preview = FindSourceMaskPreview(texture);
    if (preview == nullptr || !preview->loaded) {
        ImGui::TextColored(kErrorColor, LOCT("The image cannot be read, so it spawns in a plate shape."));
        if (preview != nullptr && !preview->error.empty()) {
            Tooltip(preview->error.c_str());
        }
        return;
    }
    const float cell = (std::max)(std::floor(ImGui::GetFrameHeight() * 2.0f / kMaskPreviewCells), 1.0f);
    const float extent = cell * static_cast<float>(kMaskPreviewCells);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy({ extent, extent });
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (int y = 0; y < kMaskPreviewCells; ++y) {
        for (int x = 0; x < kMaskPreviewCells; ++x) {
            const float value =
                std::clamp(preview->cells[static_cast<std::size_t>(y) * kMaskPreviewCells + x], 0.0f, 1.0f);
            const int gray = static_cast<int>(value * 255.0f + 0.5f);
            const ImVec2 a{ origin.x + static_cast<float>(x) * cell, origin.y + static_cast<float>(y) * cell };
            drawList->AddRectFilled(a, { a.x + cell, a.y + cell }, IM_COL32(gray, gray, gray, 255));
        }
    }
    drawList->AddRect(origin, { origin.x + extent, origin.y + extent }, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::SameLine();
    std::string imagePath;
    std::string spriteToken;
    const bool isSprite = asset::ParseSpriteReference(texture, imagePath, spriteToken);
    ImGui::TextDisabled(isSprite ? LOCT("Density = luminance x alpha\n(cuts out the frame and shrinks it to 256x256)")
                                 : LOCT("Density = luminance x alpha\n(shrinks to 256x256 and pastes)"));
}

/// @brief 色の鍵は Look の Albedo Ramp が点いているときだけ効く。切れていても値は残す (点けたときの配色になる)。
bool EditSourceColorKey(fluid::FluidSource& source, bool liquid, const fluid::FluidRenderSettings& look)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fullWidth = ImGui::CalcItemWidth();
    if (look.useAlbedoRamp) {
        const float swatchSide = ImGui::GetFrameHeight();
        ImGui::ColorButton("##color_key_swatch",
                           RampDisplayColor(look.albedoRamp, std::clamp(source.colorKey, 0.0f, 1.0f), true),
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha, { swatchSide, swatchSide });
        Tooltip(liquid ? LOCT("Color of the particles this source fires (position of the Color Key in Look > Albedo Ramp).\n"
                              "Particles keep this color for life.")
                       : LOCT("Color of the smoke this source pours in (position of the Color Key in Look > Albedo Ramp).\n"
                              "The color is carried by the smoke; when smoke from several sources mixes, the colors mix too."));
        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::SetNextItemWidth(
            (std::max)(fullWidth - swatchSide - style.ItemInnerSpacing.x, ImGui::GetFontSize() * 3.0f));
    }
    const bool changed = property::SliderFloat("Color Key", &source.colorKey, 0.0f, 1.0f,
                                            look.useAlbedoRamp ? "%.2f" : "%.2f (ramp off)",
                                            ImGuiSliderFlags_AlwaysClamp);
    if (look.useAlbedoRamp)
        Tooltip(liquid ? LOCT("Which color of Look > Albedo Ramp to draw with (0-1). Held per particle, so water and blood can be baked on one sheet.")
                       : LOCT("Which color of Look > Albedo Ramp to draw with (0-1).\n"
                              "When smoke from several sources mixes, the colors mix too (average weighted by amount)."));
    else
        Tooltip(LOCT("Which color of Look > Albedo Ramp to draw with (0-1).\n"
                     "Look > Use Albedo Ramp is off, so it currently has no visible effect."));
    return changed;
}

/// @brief 液体のソルバーは «詰まりすぎ» た発生源を黙って相似に広げてから湧かせる。広げたことを出さないと
/// @brief Inspector の半径とプレビューに写る大きさが食い違って見えるので、広げた分をここで知らせる。
/// @brief 2D (プレビュー / 2D ベイク) と 3D (Volume ベイク) では入る数が違うので倍率も変わりうる。
void DrawLiquidEmitScaleNote(const fluid::FluidSource& source, const fluid::FluidLiquidSettings& liquid)
{
    const float flat = fluid::FluidLiquidEmitScale(source, liquid, false);
    const float volume = fluid::FluidLiquidEmitScale(source, liquid, true);
    if (flat <= 1.01f && volume <= 1.01f) {
        return;
    }
    const bool sphere = source.shape == fluid::FluidSourceShape::Sphere;
    if (std::fabs(volume - flat) <= 0.01f) {
        if (sphere)
            ImGui::TextColored(kWarnColor, LOCT("Too packed: actually spawns at x%.2f (radius %.3f)"), flat,
                               source.size.x * flat);
        else {
            ImGui::TextColored(kWarnColor, LOCT("Too packed: actually spawns at x%.2f size"), flat);
        }
    } else if (sphere) {
        ImGui::TextColored(kWarnColor, LOCT("Too packed: actually spawns at 2D x%.2f (radius %.3f) / 3D x%.2f (radius %.3f)"),
                           flat, source.size.x * flat, volume, source.size.x * volume);
    } else {
        ImGui::TextColored(kWarnColor, LOCT("Too packed: actually spawns at 2D x%.2f / 3D x%.2f size"), flat, volume);
    }
    Tooltip(LOCT("The Count particles do not fit this shape at rest density. Spawning them overlapped makes them burst apart,\n"
                 "so the solver scales the shape up uniformly from its center before spawning (the factor and radius above are after scaling).\n"
                 "To choose the size yourself, reduce Count or enlarge the shape."));
}

bool EditSourceBody(fluid::FluidSource& source, FluidKind kind, const fluid::FluidLiquidSettings& liquidSettings,
                    const fluid::FluidRenderSettings& look, const std::string& projectRoot)
{
    using Shape = fluid::FluidSourceShape;
    const bool liquid = IsLiquidKind(kind);
    bool changed = false;
    changed |= widgets::InputString("Name", source.name, 64);
    Tooltip(LOCT("A name to tell them apart (does not affect the solve). If empty it shows \"Source N (shape)\"."));
    int shape = static_cast<int>(source.shape);
    if (property::Combo("Shape", &shape, kShapeNames, IM_ARRAYSIZE(kShapeNames))) {
        const Shape previous = source.shape;
        source.shape = static_cast<Shape>(shape);
        // Cone / Ring の上向きのまま板にすると、2D では真横から見た細い帯になり画像が見えない。
        if (source.shape == Shape::Texture && previous != Shape::Texture) {
            source.direction = { 0.0f, 0.0f, 1.0f };
        }
        changed = true;
    }
    changed |= widgets::DragVec3("Center", source.center, 0.01f, -1.5f, 1.5f);
    Tooltip(LOCT("The region is [-1, 1] on each axis. y is up. For Cone it is the apex, for Texture the center of the plate."));
    switch (source.shape) {
    case Shape::Sphere:
        changed |= property::DragFloat("Radius", &source.size.x, 0.002f, 0.005f, 1.5f, "%.3f");
        break;
    case Shape::Box:
        changed |= widgets::DragVec3("Half Size", source.size, 0.005f, 0.005f, 1.5f);
        break;
    case Shape::Cone:
        changed |= DragPair("Base Radius / Length", source.size.x, source.size.y, 0.002f, 0.005f, 2.0f);
        Tooltip(LOCT("The apex is Center and it opens toward Direction (jets, flamethrowers)."));
        break;
    case Shape::Ring:
        changed |= DragPair("Ring Radius / Tube Radius", source.size.x, source.size.y, 0.002f, 0.005f, 1.5f);
        Tooltip(LOCT("Ring radius and tube thickness (radius) (shockwaves, smoke rings)."));
        break;
    case Shape::Texture:
        changed |= property::AssetPathField("Texture", source.texture, kSourceTextureFilter, projectRoot,
                                           widgets::AssetPickerHost::FLUID_EDITOR);
        DrawTextureSourceStatus(source.texture);
        changed |= DragPair("Half Width / Half Height", source.size.x, source.size.y, 0.002f, 0.005f, 1.5f);
        Tooltip(LOCT("Half width and height of the plate. The image is shrunk to 256x256 and pasted, so match the aspect ratio here."));
        changed |= property::DragFloat("Half Thickness", &source.size.z, 0.002f, 0.005f, 1.5f, "%.3f");
        Tooltip(LOCT("Half thickness of the plate (along the normal). The depth when baking in 3D.\n"
                     "Has no effect in 2D when the normal faces the viewer."));
        break;
    case Shape::Capsule:
        changed |= DragPair("Radius / Half Length", source.size.x, source.size.y, 0.002f, 0.005f, 1.5f);
        Tooltip(LOCT("Half length of the core segment and the radius of the flesh around it. Both ends are hemispheres (arms, legs, sticks, pipes).\n"
                     "End to end is 2 x (Half Length + Radius)."));
        break;
    case Shape::Cylinder:
        changed |= DragPair("Radius / Half Height", source.size.x, source.size.y, 0.002f, 0.005f, 1.5f);
        Tooltip(LOCT("Half height along the axis and the radius of the column. Both ends are flat (a column rising from a chimney or vent).\n"
                     "The pouring amount smoothly drops to 0 only near the ends."));
        break;
    }
    if (source.shape == Shape::Cone || source.shape == Shape::Ring || source.shape == Shape::Capsule
        || source.shape == Shape::Cylinder) {
        changed |= widgets::DragVec3("Direction", source.direction, 0.01f, -1.0f, 1.0f);
        if (source.shape == Shape::Cone) {
            Tooltip(LOCT("Opening direction. Length does not matter (0 means up)."));
        } else if (source.shape == Shape::Ring) {
            Tooltip(LOCT("Ring normal. Length does not matter (0 means up).\n"
                         "2D ignores depth, so (0,0,1) looks like a ring on screen and up looks like two blobs left and right."));
        } else {
            Tooltip(LOCT("Core axis. Length does not matter (0 means up).\n"
                         "2D ignores depth, so the more the axis tilts into the screen, the narrower the elliptical cross-section gets\n"
                         "(to bake a depth-facing rod in 2D, Sphere is more straightforward)."));
        }
    } else if (source.shape == Shape::Texture) {
        changed |= widgets::DragVec3("Normal", source.direction, 0.01f, -1.0f, 1.0f);
        Tooltip(LOCT("Plate normal (the front direction of the image). Length does not matter (0 means facing the viewer).\n"
                     "(0,0,1) shows the image face on. 2D ignores depth, so\n"
                     "tilting the normal into the screen gives a band like the plate seen edge-on."));
    }
    if (liquid) {
        DrawLiquidEmitScaleNote(source, liquidSettings);
    }

    if (!liquid) {
        changed |= property::DragFloat("Density", &source.density, 0.05f, 0.0f, 100.0f);
        Tooltip(LOCT("Amount of smoke added per second."));
        changed |= property::DragFloat("Temperature", &source.temperature, 0.05f, 0.0f, 100.0f);
        Tooltip(LOCT("Heat added per second. Becomes buoyancy (Simulation > Buoyancy) and flame brightness."));
        changed |= property::DragFloat("Fuel", &source.fuel, 0.05f, 0.0f, 100.0f);
        Tooltip(LOCT("Fuel added per second. Burns in Simulation > Combustion and becomes heat, soot and expansion (blast)."));
        changed |= property::SliderFloat("Noise", &source.noise, 0.0f, 1.0f);
        Tooltip(LOCT("Fluctuation of the injection amount. At 0 it tends toward a left-right symmetric mushroom cloud."));
        changed |= widgets::DragVec3("Flow Velocity", source.velocity, 0.01f);
        Tooltip(LOCT("Flow velocity inside the source [region units/s]. At 0 the flow velocity is not touched."));
    } else {
        changed |= widgets::DragVec3("Launch Velocity", source.velocity, 0.01f);
        Tooltip(LOCT("Firing speed [region units/s]."));
        changed |= property::SliderFloat("Spread", &source.spread, 0.0f, 1.0f);
        Tooltip(LOCT("Speed variation. At 1 it scatters in all directions (blood spray)."));
        changed |= property::DragInt("Count", &source.count, 5.0f, 1, 20000);
        Tooltip(LOCT("Total number fired. Anything above Simulation's Max Particles is not emitted."));
    }
    changed |= EditSourceColorKey(source, liquid, look);

    changed |= property::DragFloat("Start", &source.startTime, 0.01f, 0.0f, 60.0f, "%.2f s");
    if (!liquid) {
        changed |= property::DragFloat("Duration", &source.duration, 0.01f, 0.0f, 60.0f,
                                    source.duration <= 0.0f ? "continuous" : "%.2f s");
        Tooltip(LOCT("Duration of pouring. 0 keeps emitting until the end."));
    } else {
        changed |= property::DragFloat("Duration", &source.duration, 0.01f, 0.0f, 60.0f,
                                    source.duration <= 0.0f ? "burst" : "%.2f s");
        Tooltip(LOCT("0 emits everything at Start at once. Particles born overlapping push each other and burst,\n"
                     "so to throw a clump, spread the emission over 0.1-0.2 s."));
    }
    changed |= EditMotion(source.motion, liquid ? LOCT("Adds the moving speed to the firing speed (sprinkle while swinging).")
                                                : LOCT("Adds the moving speed to the flow velocity. A moving source drags the surrounding smoke."));
    // 掛かる先が無い液体では出さない (Density / Temperature / Fuel を隠すのと同じ理由)。
    if (!liquid)
        changed |= EditAmount(source.amount, "Amount",
                              LOCT("Multiplier on Density / Temperature / Fuel over time. Without keys it stays 1x.\n"
                                   "Straight lines between keys; before the first and after the last, the end key holds.\n"
                                   "Does not apply to flow velocity or position (the direction of momentum belongs to Flow Velocity and Motion).\n"
                                   "Smoke that bursts out and loses momentum can be made with 2 keys: 0 s x1 and 0.3 s x0.2."));
    return changed;
}

bool EditForceBody(fluid::FluidForce& force)
{
    using Type = fluid::FluidForceType;
    bool changed = false;
    int type = static_cast<int>(force.type);
    if (property::Combo("Type", &type, kForceTypeNames, IM_ARRAYSIZE(kForceTypeNames))) {
        force.type = static_cast<Type>(type);
        changed = true;
    }
    Tooltip(LOCT("Wind   : push in one direction\n"
                 "Attract: pull toward the center / Repulse: push away from the center\n"
                 "Vortex : rotate around an axis\n"
                 "Noise  : disturb with flowing swirl noise\n"
                 "Drag   : slow the flow down"));
    changed |= widgets::InputString("Name", force.name, 64);

    if (force.type == Type::Drag) {
        changed |= property::DragFloat("Damping", &force.strength, 0.01f, 0.0f, 50.0f, "%.2f /s");
        Tooltip(LOCT("Damping coefficient per second. Larger stops sooner."));
    } else {
        changed |= property::DragFloat("Strength", &force.strength, 0.01f, -50.0f, 50.0f, "%.2f");
        Tooltip(LOCT("Acceleration [region units/s^2]. Negative reverses the direction."));
    }
    changed |= property::DragFloat("Radius", &force.radius, 0.005f, 0.0f, 4.0f,
                                force.radius <= 0.0f ? "everywhere" : "%.3f");
    Tooltip(LOCT("Influence radius. 0 affects the whole region uniformly."));
    if (force.radius > 0.0f) {
        changed |= property::DragFloat("Falloff", &force.falloffPower, 0.01f, 0.0f, 8.0f, "%.2f");
        Tooltip(LOCT("influence = (1 - distance / Radius)^Falloff. At 0 it is uniform inside the radius."));
    }
    // 中心は Attract / Repulse / Vortex と、半径を持つ力でしか意味を持たない。効かない欄は出さない。
    const bool usesCenter = force.radius > 0.0f || force.type == Type::Attract || force.type == Type::Repulse
                         || force.type == Type::Vortex;
    if (usesCenter) {
        changed |= widgets::DragVec3("Center", force.center, 0.01f, -1.5f, 1.5f);
        Tooltip(LOCT("The region is [-1, 1] on each axis. y is up."));
    }
    if (force.type == Type::Wind) {
        changed |= widgets::DragVec3("Direction", force.direction, 0.01f, -1.0f, 1.0f);
        Tooltip(LOCT("Push direction. Length does not matter."));
    } else if (force.type == Type::Vortex) {
        changed |= widgets::DragVec3("Axis", force.direction, 0.01f, -1.0f, 1.0f);
        Tooltip(LOCT("Rotation axis (used when baking in 3D).\n"
                     "2D (preview and 2D bake) always rotates around the screen depth axis. Use a negative Strength to reverse."));
    }
    if (force.type == Type::Noise) {
        changed |= property::DragFloat("Noise Frequency", &force.noiseFrequency, 0.05f, 0.1f, 32.0f, "%.2f");
        Tooltip(LOCT("Fineness (number of peaks per region width)."));
        changed |= property::DragFloat("Noise Speed", &force.noiseSpeed, 0.01f, 0.0f, 20.0f, "%.2f");
        Tooltip(LOCT("Speed at which the noise flows. At 0 the pattern stops."));
    }
    changed |= property::DragFloat("Start", &force.startTime, 0.01f, 0.0f, 60.0f, "%.2f s");
    changed |= property::DragFloat("Duration", &force.duration, 0.01f, 0.0f, 60.0f,
                                force.duration <= 0.0f ? "always" : "%.2f s");
    Tooltip(LOCT("Active duration. 0 keeps it active forever."));
    if (usesCenter) {
        changed |= EditMotion(force.motion, nullptr);
    }
    changed |= EditAmount(force.amount, "Amount",
                          force.type == Type::Drag
                              ? LOCT("Multiplier on Damping over time. Without keys it stays 1x.\n"
                                     "Straight lines between keys; before the first and after the last, the end key holds.")
                              : LOCT("Multiplier on Strength over time. Without keys it stays 1x.\n"
                                     "Straight lines between keys; before the first and after the last, the end key holds.\n"
                                     "A swirl that strengthens gradually can be made with 2 keys: 0 s x0 and 1 s x1."));
    return changed;
}

bool EditColliderBody(fluid::FluidCollider& collider, FluidKind kind)
{
    using Shape = fluid::FluidColliderShape;
    const bool liquid = IsLiquidKind(kind);
    bool changed = false;
    int shape = static_cast<int>(collider.shape);
    if (property::Combo("Shape", &shape, kColliderShapeNames, IM_ARRAYSIZE(kColliderShapeNames))) {
        collider.shape = static_cast<Shape>(shape);
        changed = true;
    }
    Tooltip(LOCT("Sphere  : sphere\n"
                 "Box     : axis-aligned box (no rotation)\n"
                 "Plane   : an infinitely wide plane. Everything behind the normal is solid (walls, slanted floors)\n"
                 "Capsule : a line segment along the axis with thickness. Both ends are hemispheres (arms, legs, sticks, pipes)\n"
                 "Cylinder: a column with flat ends along the axis\n"
                 "Gas stops flowing inside and smoke cannot enter; liquid particles are pushed out of the surface.\n"
                 "The floor is held separately by Simulation's Floor (not included in obstacles)."));
    changed |= widgets::InputString("Name", collider.name, 64);
    Tooltip(LOCT("A name to tell them apart (does not affect the solve). If empty it shows \"Collider N (shape)\"."));
    changed |= widgets::DragVec3("Center", collider.center, 0.01f, -1.5f, 1.5f);
    Tooltip(collider.shape == Shape::Plane ? LOCT("A point the plane passes through. The region is [-1, 1] on each axis, y is up.")
                                           : LOCT("The region is [-1, 1] on each axis. y is up."));
    switch (collider.shape) {
    case Shape::Sphere:
        changed |= property::DragFloat("Radius", &collider.size.x, 0.002f, 0.005f, 1.5f, "%.3f");
        break;
    case Shape::Box:
        changed |= widgets::DragVec3("Half Size", collider.size, 0.005f, 0.005f, 1.5f);
        break;
    case Shape::Plane:
        changed |= widgets::DragVec3("Normal", collider.direction, 0.01f, -1.0f, 1.0f);
        Tooltip(LOCT("Plane normal. This side is fluid and the opposite side is all solid. Length does not matter (0 means up).\n"
                     "2D ignores depth, so a normal pointing straight in or out blocks nothing."));
        break;
    case Shape::Capsule:
    case Shape::Cylinder:
        changed |= DragPair(collider.shape == Shape::Capsule ? "Radius / Half Length" : "Radius / Half Height",
                            collider.size.x, collider.size.y, 0.002f, 0.005f, 1.5f);
        Tooltip(collider.shape == Shape::Capsule
                    ? LOCT("Half length of the core segment and the radius of the flesh around it. Both ends are hemispheres.")
                    : LOCT("Half height along the axis and the radius of the column. Both ends are flat."));
        changed |= widgets::DragVec3("Axis", collider.direction, 0.01f, -1.0f, 1.0f);
        Tooltip(LOCT("Core axis. Length does not matter (0 means up).\n"
                     "2D ignores depth, so the more the axis tilts into the screen, the narrower the cross-section gets."));
        break;
    }
    if (liquid) {
        changed |= property::SliderFloat("Friction", &collider.friction, 0.0f, 2.0f);
        Tooltip(LOCT("Strength of slowing velocity along the surface. Same meaning as Simulation's Floor Friction."));
    }
    changed |= property::DragFloat("Start", &collider.startTime, 0.01f, 0.0f, 60.0f, "%.2f s");
    changed |= property::DragFloat("Duration", &collider.duration, 0.01f, 0.0f, 60.0f,
                                collider.duration <= 0.0f ? "always" : "%.2f s");
    Tooltip(LOCT("Duration present. 0 stays forever."));
    changed |= EditMotion(collider.motion, liquid
                                               ? LOCT("A moving obstacle pushes the fluid aside (bounces particles with its moving speed).")
                                               : LOCT("A moving obstacle pushes the fluid aside (sets the inner flow velocity to the motion velocity)."));
    return changed;
}

/// @name 見た目

/// @brief 4 点のグラデーション。位置は隣の点を越えられないようにして、昇順の約束を常に守る。
/// @brief id は発光 / Albedo の 2 本を同じ窓に並べても ID が衝突しないためのスコープ。
/// @brief perceptual なら色を sRGB で見せて編集し、リニアで保存する (Albedo)。そうでなければ HDR のリニアをそのまま (発光)。
bool EditColorRamp(fluid::FluidColorRamp& ramp, const char* id, const char* legend, bool perceptual)
{
    bool changed = false;
    ImGui::PushID(id);

    const ImVec2 barMin = ImGui::GetCursorScreenPos();
    const float barWidth = ImGui::CalcItemWidth();
    const float barHeight = ImGui::GetFrameHeight() * 0.6f;
    ImGui::Dummy({ barWidth, barHeight });
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    constexpr int kSegments = 48;
    for (int s = 0; s < kSegments; ++s) {
        const ImVec4 color = RampDisplayColor(ramp, (static_cast<float>(s) + 0.5f) / kSegments, perceptual);
        const float x0 = barMin.x + barWidth * static_cast<float>(s) / kSegments;
        const float x1 = barMin.x + barWidth * static_cast<float>(s + 1) / kSegments;
        drawList->AddRectFilled({ x0, barMin.y }, { x1 + 0.5f, barMin.y + barHeight },
                                ImGui::ColorConvertFloat4ToU32(color));
    }
    for (const fluid::FluidColorStop& stop : ramp.stops) {
        const float x = barMin.x + barWidth * std::clamp(stop.position, 0.0f, 1.0f);
        drawList->AddLine({ x, barMin.y }, { x, barMin.y + barHeight }, IM_COL32(255, 255, 255, 160));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", legend);

    auto& stops = ramp.stops;
    const float colorWidth = ImGui::CalcItemWidth() * 0.65f;
    for (int i = 0; i < fluid::kFluidRampStops; ++i) {
        fluid::FluidColorStop& stop = stops[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        float color[3] = { stop.color.x, stop.color.y, stop.color.z };
        if (perceptual)
            for (float& channel : color) {
                channel = LinearToSrgb(channel);
            }
        ImGui::SetNextItemWidth(colorWidth);
        const ImGuiColorEditFlags flags =
            perceptual ? ImGuiColorEditFlags_Float : (ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
        if (ImGui::ColorEdit3("##color", color, flags)) {
            if (perceptual) {
                stop.color = { SrgbToLinear(color[0]), SrgbToLinear(color[1]), SrgbToLinear(color[2]) };
            } else {
                stop.color = { (std::max)(color[0], 0.0f), (std::max)(color[1], 0.0f), (std::max)(color[2], 0.0f) };
            }
            changed = true;
        }
        if (perceptual) {
            Tooltip(LOCT("Pick by the displayed color (sRGB); it is converted to linear when saved."));
        }
        ImGui::SameLine();
        const float lo = i > 0 ? stops[static_cast<std::size_t>(i) - 1].position : 0.0f;
        const float hi = i + 1 < fluid::kFluidRampStops ? stops[static_cast<std::size_t>(i) + 1].position : 1.0f;
        ImGui::SetNextItemWidth((std::max)(ImGui::CalcItemWidth() - colorWidth - ImGui::GetStyle().ItemSpacing.x,
                                           ImGui::GetFontSize() * 3.0f));
        changed |= ImGui::SliderFloat("##position", &stop.position, lo, (std::max)(lo, hi), "%.2f",
                                      ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        ImGui::TextDisabled("Stop %d", i);
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

/// @brief Source / Force / Collider のどのリストかで型が変わる操作を 1 か所で振り分ける。
/// @brief fn は (std::vector<Part>& parts, std::size_t limit) -> bool の汎用ラムダ。
template <typename Fn>
bool VisitPartList(fluid::FluidRecipe& recipe, FluidSelectionKind list, Fn&& fn)
{
    switch (list) {
    case FluidSelectionKind::Source:
        return fn(recipe.sources, static_cast<std::size_t>(fluid::kMaxFluidSources));
    case FluidSelectionKind::Force:
        return fn(recipe.forces, static_cast<std::size_t>(fluid::kMaxFluidForces));
    case FluidSelectionKind::Collider:
        return fn(recipe.colliders, static_cast<std::size_t>(fluid::kMaxFluidColliders));
    default:
        return false;
    }
}

} ///< namespace

/// @name 公開部品

bool EditSimulation(FluidWidgetContext&  , fluid::FluidRecipe& recipe)
{
    bool changed = false;
    ImGui::PushID("fluid_simulation");
    static constexpr const char* kKinds[] = { "Gas (grid solver)", "Liquid (particles, PBF)" };
    int kind = static_cast<int>(recipe.kind);
    if (property::Combo("Kind", &kind, kKinds, IM_ARRAYSIZE(kKinds))) {
        recipe.kind = static_cast<FluidKind>(kind);
        // 種類を替えた直後に発生源が無いと、何も写らず «壊れた» ように見える。
        // 発生源は両方の種類で共通なので、ある分はそのまま読み替える。
        if (recipe.sources.empty()) {
            recipe.sources.push_back(MakeDefaultSource(recipe.kind, fluid::FluidSourceShape::Sphere));
        }
        changed = true;
    }
    if (IsGasKind(recipe.kind)) {
        changed |= EditGasSettings(recipe);
    } else {
        changed |= EditLiquidSettings(recipe.liquid);
    }
    changed |= property::DragScalar("Seed", ImGuiDataType_U32, &recipe.seed, 1.0f);
    ImGui::PopID();
    return changed;
}

bool EditSource(FluidWidgetContext& wc, fluid::FluidRecipe& recipe, int index)
{
    if (index < 0 || index >= static_cast<int>(recipe.sources.size())) {
        return false;
    }
    ImGui::PushID("fluid_source");
    ImGui::PushID(index);
    const bool changed = EditSourceBody(recipe.sources[static_cast<std::size_t>(index)], recipe.kind, recipe.liquid,
                                        recipe.render, wc.projectRoot);
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

bool EditForce(FluidWidgetContext&  , fluid::FluidRecipe& recipe, int index)
{
    if (index < 0 || index >= static_cast<int>(recipe.forces.size())) {
        return false;
    }
    ImGui::PushID("fluid_force");
    ImGui::PushID(index);
    const bool changed = EditForceBody(recipe.forces[static_cast<std::size_t>(index)]);
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

bool EditCollider(FluidWidgetContext&  , fluid::FluidRecipe& recipe, int index)
{
    if (index < 0 || index >= static_cast<int>(recipe.colliders.size())) {
        return false;
    }
    ImGui::PushID("fluid_collider");
    ImGui::PushID(index);
    const bool changed = EditColliderBody(recipe.colliders[static_cast<std::size_t>(index)], recipe.kind);
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

bool EditLook(FluidWidgetContext&  , fluid::FluidRecipe& recipe)
{
    bool changed = false;
    ImGui::PushID("fluid_look");
    fluid::FluidRenderSettings& look = recipe.render;
    if (IsGasKind(recipe.kind)) {
        static constexpr const char* kShadings[] = { "Smoke", "Fire", "Glow", "Distortion" };
        int shading = static_cast<int>(fluid::EffectiveShading(recipe));
        if (property::Combo("Shading", &shading, kShadings, IM_ARRAYSIZE(kShadings))) {
            look.shading = static_cast<FluidShading>(shading);
            changed = true;
        }
        Tooltip(LOCT("Smoke     : self-shadowed smoke (Alpha)\n"
                     "Fire      : blackbody flame + soot (Premultiplied)\n"
                     "Glow      : glowing haze (Additive)\n"
                     "Distortion: flow into a distortion map (heat haze, shockwaves)\n"
                     "All of them can be baked in both 2D and 3D."));
        const FluidShading current = look.shading;
        // Distortion は色を焼かない (RG が変位) ので、地の色のグラデーションは出さない。
        if (current != FluidShading::Distortion) {
            changed |= property::Checkbox("Use Albedo Ramp", &look.useAlbedoRamp);
            Tooltip(LOCT("Color Key (0-1) per source -> the base color of the smoke as a 4-point gradient (linear).\n"
                         "The color is carried by the smoke; when smoke from several sources mixes, the colors mix too.\n"
                         "For Glow it becomes the emission color. Applies to both 2D and 3D bakes."));
            if (look.useAlbedoRamp) {
                changed |= EditColorRamp(look.albedoRamp, "albedo_ramp", "Color Key 0 → 1", true);
            }
        }
        if (current == FluidShading::Smoke || current == FluidShading::Fire) {
            ImGui::BeginDisabled(look.useAlbedoRamp);
            changed |= widgets::ColorEdit4("Lit Color", look.smokeColor);
            ImGui::EndDisabled();
            if (look.useAlbedoRamp) {
                ImGui::TextDisabled(LOCT("The base color is decided by Albedo Ramp (shadow depth depends on the ratio of Lit to Shadow brightness)."));
            }
            changed |= widgets::ColorEdit4("Shadow Color", look.shadowColor);
            changed |= property::DragFloat("Self Shadow", &look.selfShadow, 0.05f, 0.0f, 20.0f);
            changed |= widgets::DragVec3("Light Direction", look.lightDirection, 0.01f, -1.0f, 1.0f);
        }
        const bool emissive = current == FluidShading::Fire || current == FluidShading::Glow;
        if (current == FluidShading::Glow) {
            ImGui::BeginDisabled(look.useEmissionRamp || look.useAlbedoRamp);
            changed |= widgets::ColorEdit4("Glow Color", look.smokeColor);
            ImGui::EndDisabled();
            if (look.useAlbedoRamp && !look.useEmissionRamp) {
                ImGui::TextDisabled(LOCT("The emission color is decided by Albedo Ramp."));
            }
        }
        changed |= property::DragFloat("Opacity", &look.opacity, 0.05f, 0.0f, 50.0f);
        if (current != FluidShading::Distortion) {
            changed |= property::SliderFloat("Detail", &look.detailStrength, 0.0f, 1.0f);
            Tooltip(LOCT("Strength of detail finer than the grid. Noise moving with the flow gives torn smoke edges and\n"
                         "thin tongues of flame. At 0 it stays at the grid resolution."));
            changed |= property::DragFloat("Detail Scale", &look.detailScale, 0.1f, 1.0f, 64.0f);
            Tooltip(LOCT("Fineness of the detail (number of peaks per region width). Can be raised the larger the frames are baked."));
        }
        if (current == FluidShading::Fire) {
            ImGui::BeginDisabled(look.useEmissionRamp);
            changed |= property::DragFloat("Fire Kelvin", &look.fireKelvin, 10.0f, 500.0f, 6000.0f, "%.0f K");
            ImGui::EndDisabled();
            Tooltip(LOCT("How many kelvin temperature 1.0 represents. Campfire 1200-1500K, explosion core 1800K or more.\n"
                         "Not used while Use Emission Ramp decides the color with a gradient."));
            changed |= property::DragFloat("Fire Intensity", &look.fireIntensity, 0.01f, 0.0f, 10.0f);
        }
        if (emissive) {
            changed |= property::Checkbox("Use Emission Ramp", &look.useEmissionRamp);
            Tooltip(LOCT("Temperature (0-1) -> emission color as a 4-point gradient (HDR allowed).\n"
                         "When off, Fire uses blackbody radiation and Glow uses Glow Color.\n"
                         "This color is also used in 3D bakes when Blackbody Emission is off."));
            if (look.useEmissionRamp) {
                changed |= EditColorRamp(look.emissionRamp, "emission_ramp", LOCT("Cool -> Hot"), false);
            }
        }
    } else {
        changed |= property::Checkbox("Use Albedo Ramp", &look.useAlbedoRamp);
        Tooltip(LOCT("Color Key (0-1) per source -> the liquid color as a 4-point gradient (linear).\n"
                     "Particles keep the color of the source that fired them for life, so water and blood can be baked on one sheet.\n"
                     "Applies to both 2D and 3D bakes."));
        if (look.useAlbedoRamp) {
            changed |= EditColorRamp(look.albedoRamp, "albedo_ramp", "Color Key 0 → 1", true);
        }
        ImGui::BeginDisabled(look.useAlbedoRamp);
        changed |= widgets::ColorEdit4("Liquid Color", look.liquidColor);
        ImGui::EndDisabled();
        Tooltip(LOCT("A is the liquid's transparency. Highlights appear regardless of A."));
        if (look.useAlbedoRamp) {
            // ランプは RGB だけを置き換え、透け具合は liquidColor の A が持ち続ける。灰色にした欄から A を触れなくならないよう別に出す。
            ImGui::TextDisabled(LOCT("The liquid color is decided by Albedo Ramp. Transparency is set by Liquid Alpha below."));
            changed |= property::SliderFloat("Liquid Alpha", &look.liquidColor.w, 0.0f, 1.0f);
        }
        changed |= property::DragFloat("Radius Scale", &look.liquidRadiusScale, 0.01f, 0.5f, 6.0f);
        Tooltip(LOCT("Spread of particles when drawing. Higher joins the liquid surface into a single sheet of water."));
        changed |= property::SliderFloat("Threshold", &look.liquidThreshold, 0.05f, 2.0f);
        changed |= property::SliderFloat("Specular", &look.specular, 0.0f, 2.0f);
        changed |= widgets::DragVec3("Light Direction", look.lightDirection, 0.01f, -1.0f, 1.0f);
        if (ImGui::TreeNode("3D Surface")) {
            ImGui::TextDisabled(LOCT("The liquid surface when baking in 3D (Volume). Has no effect on 2D pictures."));
            changed |= property::DragFloat("Softness", &look.liquidSoftness, 0.002f, 0.005f, 0.5f, "%.3f");
            Tooltip(LOCT("Softness of the liquid surface edge."));
            changed |= property::DragFloat("Extinction", &look.liquidExtinction, 0.5f, 0.0f, 200.0f, "%.1f");
            Tooltip(LOCT("Larger is more opaque (blood), smaller lets more through (water)."));
            changed |= property::DragFloat("Gloss", &look.liquidGloss, 1.0f, 1.0f, 512.0f, "%.0f");
            Tooltip(LOCT("Sharpness of the highlight."));
            changed |= property::SliderFloat("Fresnel F0", &look.liquidFresnel, 0.0f, 0.2f, "%.3f");
            Tooltip(LOCT("Reflectance when viewed head-on. About 0.02 for water."));
            ImGui::TreePop();
        }
    }
    ImGui::PopID();
    return changed;
}

bool EditOutput(FluidWidgetContext&  , fluid::FluidRecipe& recipe)
{
    bool changed = false;
    ImGui::PushID("fluid_output");
    fluid::FluidOutputSettings& output = recipe.output;
    static constexpr int kSizes[] = { 64, 128, 256, 512 };
    static constexpr const char* kSizeLabels[] = { "64", "128", "256", "512" };
    int sizeIndex = 2;
    for (int i = 0; i < IM_ARRAYSIZE(kSizes); ++i)
        if (kSizes[i] == output.frameSize) {
            sizeIndex = i;
        }
    if (property::Combo("Frame Size", &sizeIndex, kSizeLabels, IM_ARRAYSIZE(kSizeLabels))) {
        output.frameSize = kSizes[sizeIndex];
        changed = true;
    }
    Tooltip(LOCT("Resolution of one frame. 256 or more for big on-screen smoke and explosions; 128 is enough for small distant particles."));
    changed |= property::SliderInt("Supersampling", &output.supersampling, 1, 4, "x%d");
    Tooltip(LOCT("How many times larger each frame is drawn before shrinking. Removes jagged liquid edges and flicker in fine smoke.\n"
                 "The drawing cost grows with the square of the scale (x2 is 4 times)."));
    int grid[2] = { output.columns, output.rows };
    if (property::DragInt2("Columns / Rows", grid, 0.1f, 1, 32)) {
        output.columns = std::clamp(grid[0], 1, 32);
        output.rows    = std::clamp(grid[1], 1, 32);
        changed = true;
    }
    ImGui::SeparatorText("Bake Range");
    float bakeStart = output.warmup;
    if (property::DragFloat("Bake Start", &bakeStart, 0.01f, 0.0f, 30.0f, "%.2f s")) {
        output.warmup = std::clamp(bakeStart, 0.0f, 30.0f);
        changed = true;
    }
    Tooltip(LOCT("Time from the simulation start to the start of baking. Moving the start does not change the recorded length."));
    float bakeEnd = output.warmup + output.duration;
    if (property::DragFloat("Bake End", &bakeEnd, 0.01f, output.warmup + 0.05f,
                         output.warmup + 30.0f, "%.2f s")) {
        output.duration = std::clamp(bakeEnd - output.warmup, 0.05f, 30.0f);
        changed = true;
    }
    Tooltip(LOCT("Time from the simulation start to the end of baking. Moving the end changes the recorded length and the playback FPS."));
    ImGui::TextDisabled("Capture %.2f - %.2f s  |  %.2f s", output.warmup,
                        output.warmup + output.duration, output.duration);
    changed |= property::SliderInt("Substeps", &output.substeps, 1, 8);
    changed |= property::Checkbox("Loop", &output.loop);
    Tooltip(LOCT("Cross-fades the end into the start so FPS playback connects.\n"
                 "Leave it off for one-shot smoke and explosions (Lifetime playback). Works for both 2D and 3D bakes."));
    if (output.loop) {
        float blendPercent = output.loopBlendFraction * 100.0f;
        if (property::SliderFloat("Loop Blend", &blendPercent, 0.0f, 50.0f, "%.0f%%")) {
            output.loopBlendFraction = blendPercent / 100.0f;
            changed = true;
        }
        Tooltip(LOCT("Proportion of frames blended into the start. 0% loops without blending. Common to 2D and 3D Bake."));
    }
    changed |= property::Checkbox("Motion Vectors", &output.motionVectors);
    Tooltip(LOCT("Bakes Motion Vector from the solver's actual velocity. Flows smoothly even with few frames\n"
                 "(using it degrades GPU simulation to CPU)."));
    if (IsGasKind(recipe.kind)) {
        changed |= property::Checkbox("Vector Field (PNG)", &output.vectorField);
        Tooltip(LOCT("Re-solves the same flow in 3D and bakes the time-averaged velocity field.\n"
                     "Assigning it to FlowField's Baked lets sparks and dust ride the same flow as the smoke."));
        if (output.vectorField) {
            changed |= property::SliderInt("Field Resolution", &output.vectorFieldResolution, 8, 64);
            changed |= widgets::DragVec3("Field Extents [m]", output.vectorFieldExtents, 0.05f, 0.1f, 500.0f);
        }
    }

    const int frames = fluid::FlipbookFrameCount(recipe);
    const int atlasWidth = output.frameSize * output.columns;
    const int atlasHeight = output.frameSize * output.rows;
    ImGui::TextDisabled("%d frames  |  atlas %d x %d px  |  %.1f fps", frames, atlasWidth, atlasHeight,
                        static_cast<float>(frames) / (std::max)(output.duration, 0.05f));
    if (atlasWidth > 4096 || atlasHeight > 4096) {
        ImGui::TextColored(kErrorColor, LOCT("Atlases over 4096px use a lot of GPU memory."));
    }
    ImGui::PopID();
    return changed;
}

/// @brief 3D の主なノブだけ。視点・光・露出の細かい調整は Volume Flipbook Baker が同じ [bake] へ書く。
bool EditBake(FluidWidgetContext&  , fluid::FluidRecipe& recipe)
{
    fluid::FluidBakeSettings& bake = recipe.bake;
    bool changed = false;
    ImGui::PushID("fluid_bake");
    static constexpr const char* kModes[] = { "2D (Flat)", "3D (Volume)" };
    int mode = static_cast<int>(bake.mode);
    if (property::Combo("Bake Mode", &mode, kModes, IM_ARRAYSIZE(kModes))) {
        bake.mode = static_cast<fluid::FluidBakeMode>(mode);
        changed = true;
    }
    Tooltip(LOCT("2D: solve on a plane and bake (fast).\n"
                 "3D: re-solve in volume and bake by raymarching. You can choose the viewpoint, light direction and 6-way lightmaps.\n"
                 "    Loop (Output > Loop) and Distortion can also be baked. All presets can be baked in 3D.\n"
                 "AI's fluid.bake also bakes with this setting."));
    if (bake.mode == fluid::FluidBakeMode::Volume3D) {
        static constexpr int kResolutions[] = { 32, 48, 64, 96, 128, 160 };
        static constexpr const char* kResolutionLabels[] = { "32", "48", "64", "96", "128", "160" };
        int resolutionIndex = 2;
        for (int i = 0; i < IM_ARRAYSIZE(kResolutions); ++i)
            if (kResolutions[i] == bake.volumeResolution) {
                resolutionIndex = i;
            }
        if (property::Combo("Volume Resolution", &resolutionIndex, kResolutionLabels, IM_ARRAYSIZE(kResolutionLabels))) {
            bake.volumeResolution = kResolutions[resolutionIndex];
            changed = true;
        }
        Tooltip(LOCT("One side of the volume grid. GPU solves up to 160, CPU up to 96."));
        changed |= widgets::RangeField("Ray Steps", bake.raySteps, 32, 512, "%d",
                                       LOCT("Number of samples per view ray.\n"
                                            "About 2 times Volume Resolution is a guide (2 samples per voxel).\n"
                                            "Raising only the grid while keeping this does not bring out finer detail."));
        changed |= widgets::RangeField("Shadow Steps", bake.shadowSteps, 4, 64, "%d",
                                       LOCT("Number of samples marching to measure shadows. Increasing it reduces shadow banding.\n"
                                            "Baking time grows with the product with Ray Steps."));
        static constexpr const char* kSolvers[] = { "Auto (GPU → CPU)", "GPU (Compute)", "CPU" };
        int solver = static_cast<int>(bake.solver);
        if (property::Combo("Solver", &solver, kSolvers, IM_ARRAYSIZE(kSolvers))) {
            bake.solver = static_cast<fluid::FluidBakeSolver>(solver);
            changed = true;
        }
        Tooltip(LOCT("Auto: solve on GPU, fall back to CPU if unavailable (the reason appears in the bake result).\n"
                     "GPU: does not bake if the GPU cannot solve. Use this when you always want the same picture from the same .fluid.\n"
                     "CPU: solve the same recipe on CPU. The reference when comparing against GPU."));
        if (IsLiquidKind(recipe.kind) && bake.solver == fluid::FluidBakeSolver::Gpu)
            ImGui::TextColored(kWarnColor, LOCT("The GPU liquid solver is new and has less track record than CPU.\n"
                                                "The more particles, the faster it bakes than CPU. If the collapse looks suspicious, bake with CPU to compare."));
        if (bake.solver == fluid::FluidBakeSolver::Cpu && bake.volumeResolution > kMaxCpuVolumeResolution)
            ImGui::TextColored(kWarnColor, LOCT("The CPU solver goes up to %d.\n"
                                                "Baking and preview silently fall back to %d (GPU solves up to 160)."),
                               kMaxCpuVolumeResolution, kMaxCpuVolumeResolution);
        changed |= property::Checkbox("Six-way Lightmaps", &bake.sixWayLightmaps);
        Tooltip(LOCT("Also bakes 6-way lightmaps (_6wayP / _6wayN).\n"
                     "Shading wraps around even if the light direction changes at runtime (baking takes longer)."));
        if (ImGui::TreeNode("Quality")) {
            changed |= widgets::RangeField("Scattering Octaves", bake.scatteringOctaves, 1, 6, "%d",
                                           LOCT("Number of multiple-scattering steps (1 = single scattering). More steps make the inside of the smoke brighter and softer."));
            changed |= widgets::RangeField("Sky Occlusion", bake.skyOcclusion, 0.0f, 1.0f, "%.2f",
                                           LOCT("How much of the ambient light is blocked by smoke piled above."));
            changed |= property::DragFloat("Density Scale", &bake.densityScale, 0.01f, 0.01f, 20.0f);
            changed |= property::DragFloat("Exposure", &bake.exposure, 0.01f, 0.01f, 8.0f);
            Tooltip(LOCT("Multiplier when HDR color is reduced to 8 bit. 1/Exposure goes into the material's HDR Emissive."));
            changed |= property::Checkbox("Blackbody Emission", &bake.blackbodyEmission);
            if (bake.blackbodyEmission)
                changed |= ImGui::DragFloatRange2("Kelvin", &bake.blackbodyMinKelvin, &bake.blackbodyMaxKelvin,
                                                  10.0f, 500.0f, 15000.0f, "%.0f K");
            ImGui::TreePop();
        }
    }
    ImGui::PopID();
    return changed;
}

/// @name 追加メニュー

bool AddSourceMenuItems(fluid::FluidRecipe& recipe, int& outNewIndex)
{
    const bool full = recipe.sources.size() >= static_cast<std::size_t>(fluid::kMaxFluidSources);
    bool added = false;
    ImGui::PushID("fluid_add_source");
    for (int s = 0; s < IM_ARRAYSIZE(kShapeNames); ++s) {
        if (ImGui::MenuItem(kShapeNames[s], nullptr, false, !full) && !added && !full) {
            recipe.sources.push_back(MakeDefaultSource(recipe.kind, static_cast<fluid::FluidSourceShape>(s)));
            outNewIndex = static_cast<int>(recipe.sources.size()) - 1;
            added = true;
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("%d / %d", static_cast<int>(recipe.sources.size()), fluid::kMaxFluidSources);
    ImGui::PopID();
    return added;
}

bool AddForceMenuItems(fluid::FluidRecipe& recipe, int& outNewIndex)
{
    const bool full = recipe.forces.size() >= static_cast<std::size_t>(fluid::kMaxFluidForces);
    bool added = false;
    ImGui::PushID("fluid_add_force");
    for (int t = 0; t < IM_ARRAYSIZE(kForceTypeNames); ++t) {
        if (ImGui::MenuItem(kForceTypeNames[t], nullptr, false, !full) && !added && !full) {
            recipe.forces.push_back(MakeDefaultForce(static_cast<fluid::FluidForceType>(t)));
            outNewIndex = static_cast<int>(recipe.forces.size()) - 1;
            added = true;
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("%d / %d", static_cast<int>(recipe.forces.size()), fluid::kMaxFluidForces);
    ImGui::PopID();
    return added;
}

bool AddColliderMenuItems(fluid::FluidRecipe& recipe, int& outNewIndex)
{
    const bool full = recipe.colliders.size() >= static_cast<std::size_t>(fluid::kMaxFluidColliders);
    bool added = false;
    ImGui::PushID("fluid_add_collider");
    for (int s = 0; s < IM_ARRAYSIZE(kColliderShapeNames); ++s) {
        if (ImGui::MenuItem(kColliderShapeNames[s], nullptr, false, !full) && !added && !full) {
            recipe.colliders.push_back(MakeDefaultCollider(static_cast<fluid::FluidColliderShape>(s)));
            outNewIndex = static_cast<int>(recipe.colliders.size()) - 1;
            added = true;
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("%d / %d", static_cast<int>(recipe.colliders.size()), fluid::kMaxFluidColliders);
    ImGui::PopID();
    return added;
}

/// @name 部品の一覧操作

std::string PartDisplayName(const fluid::FluidRecipe& recipe, FluidSelectionKind list, int index)
{
    const auto format = [index](const std::string& name, const char* prefix, const char* kind) {
        char text[192];
        if (name.empty()) {
            std::snprintf(text, sizeof(text), "%s %d (%s)", prefix, index, kind);
        } else {
            std::snprintf(text, sizeof(text), "%s (%s)", name.c_str(), kind);
        }
        return std::string(text);
    };
    if (index < 0) {
        return {};
    }
    const auto at = static_cast<std::size_t>(index);
    switch (list) {
    case FluidSelectionKind::Source:
        if (at >= recipe.sources.size()) {
            return {};
        }
        return format(recipe.sources[at].name, "Source", ShapeName(recipe.sources[at].shape));
    case FluidSelectionKind::Force:
        if (at >= recipe.forces.size()) {
            return {};
        }
        return format(recipe.forces[at].name, "Force", ForceTypeName(recipe.forces[at].type));
    case FluidSelectionKind::Collider:
        if (at >= recipe.colliders.size()) {
            return {};
        }
        return format(recipe.colliders[at].name, "Collider", ColliderShapeName(recipe.colliders[at].shape));
    default:
        return {};
    }
}

bool* PartEnabled(fluid::FluidRecipe& recipe, FluidSelectionKind list, int index)
{
    if (index < 0) {
        return nullptr;
    }
    const auto at = static_cast<std::size_t>(index);
    switch (list) {
    case FluidSelectionKind::Source:
        return at < recipe.sources.size() ? &recipe.sources[at].enabled : nullptr;
    case FluidSelectionKind::Force:
        return at < recipe.forces.size() ? &recipe.forces[at].enabled : nullptr;
    case FluidSelectionKind::Collider:
        return at < recipe.colliders.size() ? &recipe.colliders[at].enabled : nullptr;
    default:
        return nullptr;
    }
}

int PartCount(const fluid::FluidRecipe& recipe, FluidSelectionKind list)
{
    return CountFluidParts(recipe, list);
}

bool DuplicatePart(fluid::FluidRecipe& recipe, FluidSelectionKind list, int index)
{
    return VisitPartList(recipe, list, [index](auto& parts, std::size_t limit) {
        if (index < 0 || index >= static_cast<int>(parts.size()) || parts.size() >= limit) {
            return false;
        }
        auto copy = parts[static_cast<std::size_t>(index)];
        parts.insert(parts.begin() + index + 1, std::move(copy));
        return true;
    });
}

bool RemovePart(fluid::FluidRecipe& recipe, FluidSelectionKind list, int index)
{
    return VisitPartList(recipe, list, [index](auto& parts, std::size_t  ) {
        if (index < 0 || index >= static_cast<int>(parts.size())) {
            return false;
        }
        parts.erase(parts.begin() + index);
        return true;
    });
}

bool MovePart(fluid::FluidRecipe& recipe, FluidSelectionKind list, int from, int to)
{
    return VisitPartList(recipe, list, [from, to](auto& parts, std::size_t  ) {
        const int count = static_cast<int>(parts.size());
        if (from < 0 || from >= count || to < 0 || to >= count || from == to) {
            return false;
        }
        const auto first = parts.begin();
        if (from < to) {
            std::rotate(first + from, first + from + 1, first + to + 1);
        } else {
            std::rotate(first + to, first + from, first + from + 1);
        }
        return true;
    });
}

} ///< namespace fbzz::editor::fluidui
