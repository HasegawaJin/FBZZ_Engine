/// @file    FluidInspector.cpp
/// @brief   .fluid (流体エフェクトのレシピ) の Inspector — 要約・焼き・焼いた出力への導線 (編集は Fluid Editor)
/// @author  Hasegawa Jin
/// @date    2026-09-11

#include <Editor/Fluid/Authoring/FluidInspector.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Fluid/Baking/FluidBaker.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

using fluid::FluidKind;
using fluid::FluidShading;

constexpr ImVec4 kErrorColor{ 1.0f, 0.40f, 0.30f, 1.0f };

/// @brief Inspector は編集しない。表示に要るレシピだけを覚え、ディスクが書き換わったら読み直す
/// @brief (書くのは Fluid Editor と AI)。
struct FluidSummaryState {
    std::string path; ///< 表示中の .fluid ファイルのパス。
    std::filesystem::file_time_type stamp{}; ///< 最後に読み込んだときのファイルの更新時刻。変わったら読み直す。
    fluid::FluidRecipe recipe; ///< 読み込んだレシピ。
    bool loaded = false; ///< レシピを読み込めたか。
    std::string loadError; ///< 読み込みに失敗したときのメッセージ。

    /// @brief 最後に焼き上がった結果 (2D / 3D)。«Create / Update Particle Material» がこれを写す。
    FluidMaterialSource lastBake;
    bool hasBake = false; ///< 焼き上がった結果を持つか。
    std::string status; ///< 状態メッセージ。
    bool statusIsError = false; ///< 状態メッセージがエラーか。

    /// @brief 隣にある焼いた出力 (表示名, 実パス)。毎フレーム stat しないよう 1 秒ごとに見直す。
    std::vector<std::pair<const char*, std::string>> outputs;
    std::chrono::steady_clock::time_point outputsCheckedAt{}; ///< 出力ファイルを最後に確認した時刻。
    bool outputsChecked = false; ///< 出力ファイルを確認済みか。
};

/// @brief Inspector は同時に 1 つのアセットしか開かないため、状態はファイル内 static で足りる。
FluidSummaryState s_state;

/// @brief 焼きは FluidBakeService のジョブ。別のアセットへ移っても追えるよう、s_state とは別に持つ。
EditorContext* s_context = nullptr;
std::uint32_t s_bakeJobId = 0;
std::string s_bakeJobPath;
std::chrono::steady_clock::time_point s_bakeStarted;

std::string FileNameOf(const std::string& path)
{
    return util::path_util::ToUtf8(util::path_util::FromUtf8(path).filename());
}

std::filesystem::file_time_type FileStamp(const std::string& path)
{
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(util::path_util::FromUtf8(path), error);
    return error ? std::filesystem::file_time_type{} : stamp;
}

/// @brief 焼きのサービスを返す。
/// @return コンテキストが無い、またはサービスが無いなら nullptr。
[[nodiscard]] FluidBakeService* BakeService()
{
    return s_context != nullptr ? s_context->fluidBake : nullptr;
}

/// @brief このインスペクターが始めた焼きのジョブが実行中か。
/// @return ジョブが存在し、まだ終わっていなければ true。
[[nodiscard]] bool BakeJobActive()
{
    FluidBakeService* service = BakeService();
    if (s_bakeJobId == 0 || service == nullptr) {
        return false;
    }
    const FluidJobStatus* status = service->Find(s_bakeJobId);
    return status != nullptr && !status->Finished();
}

void SetStatus(std::string text, bool isError)
{
    s_state.status = std::move(text);
    s_state.statusIsError = isError;
}

void DrawStatus()
{
    if (s_state.status.empty()) {
        return;
    }
    if (s_state.statusIsError) {
        ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
    }
    widgets::TextWrapped("%s", loc::RuntimeText(s_state.status.c_str()));
    if (s_state.statusIsError) {
        ImGui::PopStyleColor();
    }
}

void Tooltip(const char* text)
{
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

void LoadIfNeeded(const std::string& absPath)
{
    const std::filesystem::file_time_type stamp = FileStamp(absPath);
    if (s_state.path == absPath && stamp == s_state.stamp) {
        return;
    }
    if (s_state.path != absPath) {
        s_state = FluidSummaryState{};
    }
    s_state.path = absPath;
    s_state.stamp = stamp;
    s_state.outputsChecked = false;
    fluid::FluidRecipe recipe;
    std::string error;
    if (asset::LoadFluidRecipe(absPath, recipe, &error)) {
        s_state.recipe = std::move(recipe);
        s_state.loaded = true;
        s_state.loadError.clear();
    } else {
        s_state.loaded = false;
        s_state.loadError = error;
    }
}

/// @brief レシピの陰影の表示名を返す。
/// @param[in] recipe 対象のレシピ。
/// @return 液体なら Liquid、それ以外は陰影の種類の名前。
[[nodiscard]] const char* ShadingName(const fluid::FluidRecipe& recipe)
{
    if (IsLiquidKind(recipe.kind)) {
        return "Liquid";
    }
    switch (recipe.render.shading) {
    case FluidShading::Smoke:
        return "Smoke";
    case FluidShading::Fire:
        return "Fire";
    case FluidShading::Glow:
        return "Glow";
    case FluidShading::Distortion:
        return "Distortion";
    case FluidShading::Liquid:
        return "Smoke";
    }
    return "?";
}

/// @name 隣の焼いた出力

/// @brief 名前の規則は FluidBaker (2D: `<stem>`_Flipbook / _MV / _Velocity.png) と VolumeFlipbookBaker (3D: `<stem>` / _mv / _6way*)。
/// @note Windows のファイル名は大文字小文字を区別しないので、2D の _MV と 3D の _mv は同じファイルを指す。
void RefreshSiblingOutputs()
{
    const auto now = std::chrono::steady_clock::now();
    if (s_state.outputsChecked && now - s_state.outputsCheckedAt < std::chrono::seconds(1)) {
        return;
    }
    s_state.outputsChecked = true;
    s_state.outputsCheckedAt = now;
    s_state.outputs.clear();

    const std::string base =
        util::path_util::ToUtf8(util::path_util::FromUtf8(s_state.path).replace_extension());
    const auto addFirst = [&base](const char* label, std::initializer_list<const char*> suffixes) {
        for (const char* suffix : suffixes) {
            std::string candidate = base + suffix;
            if (util::file_io::Exists(candidate)) {
                s_state.outputs.emplace_back(label, std::move(candidate));
                return;
            }
        }
    };
    addFirst("Flipbook", { "_Flipbook.dds", "_Flipbook.png" });
    addFirst("Flipbook (3D)", { ".dds", ".png" });
    addFirst("Motion Vectors", { "_MV.dds", "_MV.png" });
    addFirst("6-way +", { "_6wayP.dds", "_6wayP.png" });
    addFirst("6-way -", { "_6wayN.dds", "_6wayN.png" });
    addFirst("Vector Field", { "_Velocity.png" });
    addFirst("VFX", { ".vfx" });
    if (std::string material = SiblingMaterialPath(s_state.path); util::file_io::Exists(material)) {
        s_state.outputs.emplace_back("Material", std::move(material));
    }
}

void DrawSiblingOutputs()
{
    RefreshSiblingOutputs();
    ImGui::SeparatorText(LOC("Baked Outputs"));
    if (s_state.outputs.empty()) {
        widgets::NoteText(LOCT("Not baked yet (no output next to the .fluid)."));
        return;
    }
    if (!ImGui::BeginTable("##outputs", 2, ImGuiTableFlags_SizingStretchProp)) {
        return;
    }
    ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7.0f);
    ImGui::TableSetupColumn("##file", ImGuiTableColumnFlags_WidthStretch);
    for (const auto& [label, path] : s_state.outputs) {
        ImGui::PushID(label);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", label);
        ImGui::TableNextColumn();
        if (ImGui::SmallButton(FileNameOf(path).c_str())) {
            widgets::RequestAssetReveal(NormalizeAssetPath(path), false);
        }
        Tooltip(LOCT("Shown in the Asset Browser."));
        ImGui::PopID();
    }
    ImGui::EndTable();
}

/// @name 要約

void SummaryRow(const char* label, const char* format, ...) IM_FMTARGS(2);

void SummaryRow(const char* label, const char* format, ...)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", LOCT(label));
    ImGui::TableNextColumn();
    va_list args;
    va_start(args, format);
    ImGui::TextV(format, args);
    va_end(args);
}

template <typename Part>
int CountEnabled(const std::vector<Part>& parts)
{
    return static_cast<int>(std::count_if(parts.begin(), parts.end(), [](const Part& part) { return part.enabled; }));
}

void DrawRecipeSummary()
{
    const fluid::FluidRecipe& recipe = s_state.recipe;
    ImGui::SeparatorText(LOC("Recipe"));
    if (ImGui::BeginTable("##summary", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7.0f);
        ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
        SummaryRow("Kind", "%s", fluid::GetFluidKindTraits(recipe.kind).displayName);
        SummaryRow("Shading", "%s", ShadingName(recipe));

        const auto partRow = [](const char* label, int count, int enabled, int limit) {
            if (count == enabled) {
                SummaryRow(label, "%d / %d", count, limit);
            } else {
                SummaryRow(label, "%d / %d  (%d off)", count, limit, count - enabled);
            }
        };
        partRow("Sources", static_cast<int>(recipe.sources.size()), CountEnabled(recipe.sources),
                fluid::kMaxFluidSources);
        partRow("Forces", static_cast<int>(recipe.forces.size()), CountEnabled(recipe.forces), fluid::kMaxFluidForces);
        partRow("Colliders", static_cast<int>(recipe.colliders.size()), CountEnabled(recipe.colliders),
                fluid::kMaxFluidColliders);

        const fluid::FluidBakeSettings& bake = recipe.bake;
        if (bake.mode == fluid::FluidBakeMode::Volume3D)
            SummaryRow("Bake Mode", "3D (Volume)  %d^3  %s%s", bake.volumeResolution,
                       bake.solver == fluid::FluidBakeSolver::Gpu ? "GPU" : "CPU",
                       bake.sixWayLightmaps ? "  + 6-way" : "");
        else {
            SummaryRow("Bake Mode", "2D (Flat)");
        }

        const fluid::FluidOutputSettings& output = recipe.output;
        const int frames = fluid::FlipbookFrameCount(recipe);
        SummaryRow("Frame", "%d px  x%d supersampling", output.frameSize, output.supersampling);
        SummaryRow("Frames", "%d x %d = %d  (atlas %d x %d px)", output.columns, output.rows, frames,
                   output.frameSize * output.columns, output.frameSize * output.rows);
        SummaryRow("Duration", "%.2f s  |  %.1f fps%s", output.duration,
                   static_cast<float>(frames) / (std::max)(output.duration, 0.05f), output.loop ? "  |  loop" : "");
        SummaryRow("Extras", "%s%s", output.motionVectors ? "Motion Vectors " : "",
                   IsGasKind(recipe.kind) && output.vectorField ? "Vector Field" : "");
        ImGui::EndTable();
    }
    if (recipe.sources.empty() || CountEnabled(recipe.sources) == 0) {
        ImGui::TextColored(kErrorColor, LOCT("There is no valid source. Baking will show nothing."));
    }
}

/// @name 焼き

/// @brief 焼いた結果を Particle 用 .mat (.fluid と同名) へ書く。既にあればテクスチャとコマ割りだけ追従させる。
bool WriteParticleMaterial(const std::string& fluidPath, const FluidMaterialSource& bake,
                           std::string& outRelativePath)
{
    const std::string materialDisk = SiblingMaterialPath(fluidPath);
    bool created = false;
    std::string error;
    if (!WriteFluidParticleMaterial(materialDisk, bake, created, error)) {
        SetStatus(error, true);
        return false;
    }
    asset::AssetManager::ReloadPath(materialDisk);
    asset::AssetManager::FlushFailed();
    if (s_context != nullptr) {
        s_context->requests.Post(request::RefreshAssetBrowser{});
    }
    s_state.outputsChecked = false;
    outRelativePath = NormalizeAssetPath(materialDisk);
    return true;
}

void StartBake()
{
    FluidBakeService* service = BakeService();
    if (service == nullptr) {
        SetStatus(LOCT("The bake gateway (FluidBakeService) is not connected."), true);
        return;
    }
    if (BakeJobActive()) {
        return;
    }
    FluidBakeRequest request;
    request.fluidPath = s_state.path;
    FluidJobError error;
    const std::uint32_t id = service->EnqueueBake(*s_context, request, error);
    if (id == 0) {
        SetStatus(error.message, true);
        return;
    }
    s_bakeJobId = id;
    s_bakeJobPath = s_state.path;
    s_bakeStarted = std::chrono::steady_clock::now();
    SetStatus(s_state.recipe.bake.mode == fluid::FluidBakeMode::Volume3D ? LOCT("Baking in 3D...") : LOCT("Baking ..."),
              false);
}

/// @brief 焼き上がりは次の描画フレームで拾う (テクスチャの差し替えと .mat の追従はサービスが済ませている)。
void PollBake()
{
    FluidBakeService* service = BakeService();
    if (s_bakeJobId == 0 || service == nullptr) {
        return;
    }
    const FluidJobStatus* status = service->Find(s_bakeJobId);
    if (status == nullptr) {
        s_bakeJobId = 0;
        return;
    }
    if (!status->Finished()) {
        return;
    }
    const std::uint32_t id = s_bakeJobId;
    s_bakeJobId = 0;
    // 焼いている間に別のアセットへ移った
    if (s_bakeJobPath != s_state.path) {
        return;
    }

    s_state.outputsChecked = false;
    SetStatus(status->message, status->state != FluidJobState::Done);
    if (status->state != FluidJobState::Done) {
        return;
    }
    if (const asset::FluidBakeResult* flat = service->FindFlatResult(id)) {
        s_state.lastBake = FluidMaterialSource::FromFlat(*flat);
        s_state.hasBake = flat->success;
    } else if (const asset::VolumeFlipbookBakeResult* volume = service->FindVolumeResult(id)) {
        const asset::VolumeFlipbookBakeSettings* settings = service->FindVolumeSettings(id);
        if (settings != nullptr) {
            s_state.lastBake = FluidMaterialSource::FromVolume(*volume, *settings);
            s_state.hasBake = volume->success;
        }
    }
}

void DrawBakeProgress()
{
    FluidBakeService* service = BakeService();
    if (s_bakeJobId == 0 || service == nullptr) {
        return;
    }
    const FluidJobStatus* status = service->Find(s_bakeJobId);
    if (status == nullptr || status->Finished()) {
        return;
    }
    const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_bakeStarted).count();
    const char* stage = status->state == FluidJobState::Queued     ? LOCT("  Queued")
                      : status->state == FluidJobState::Encoding   ? LOCT("  Writing")
                                                                   : "";
    char label[64];
    std::snprintf(label, sizeof(label), "%.0f%%  (%.1f s)%s", status->progress * 100.0f, elapsed, stage);
    ImGui::ProgressBar(status->progress, { -1.0f, 0.0f }, label);
    if (s_bakeJobPath != s_state.path) {
        ImGui::TextDisabled(LOCT("Baking: %s."), FileNameOf(s_bakeJobPath).c_str());
    }
    if (ImGui::SmallButton(LOC("Cancel Bake"))) {
        (void)service->Cancel(s_bakeJobId);
    }
    Tooltip(LOCT("2D baking cannot be stopped midway, so the export continues to the end (the result is discarded)."));
}

/// @brief 焼き上がった直後だけ出す。.mat が既にあれば焼きのたびにサービスが追従させているので、ここは «作る» ための入口。
void DrawMaterialButton()
{
    if (!s_state.hasBake) {
        return;
    }
    ImGui::BeginDisabled(BakeJobActive());
    if (ImGui::Button(LOC("Create / Update Particle Material"), { -1.0f, 0.0f })) {
        std::string materialPath;
        if (WriteParticleMaterial(s_state.path, s_state.lastBake, materialPath)) {
            SetStatus(materialPath + LOCT(" written. Assign it to the Material of a ParticleEmitter to use it."), false);
            widgets::RequestAssetReveal(materialPath, false);
        }
    }
    ImGui::EndDisabled();
    Tooltip(LOCT("Sets the frame layout, playback mode, FPS, Motion Vector strength and blending exactly as baked."));
}

void DrawBakeSection()
{
    ImGui::SeparatorText(LOC("Bake"));
    const bool volumeMode = s_state.loaded && s_state.recipe.bake.mode == fluid::FluidBakeMode::Volume3D;
    ImGui::BeginDisabled(BakeJobActive() || BakeService() == nullptr || !s_state.loaded);
    if (ImGui::Button(volumeMode ? LOC("Bake (3D)") : LOC("Bake (2D)"), { -1.0f, 0.0f })) {
        StartBake();
    }
    ImGui::EndDisabled();
    if (volumeMode)
        Tooltip(LOCT("Re-solves the saved recipe in 3D and bakes it by raymarching, writing <name>.dds / _mv.dds next to the .fluid.\n"
                     "Unsaved changes in the Fluid Editor are not included. It bakes in the background, so the editor stays usable."));
    else
        Tooltip(LOCT("Re-solves the saved recipe and writes _Flipbook.png / _MV.png / _Velocity.png next to the .fluid.\n"
                     "Unsaved changes in the Fluid Editor are not included. It bakes in the background, so the editor stays usable."));
    DrawBakeProgress();
    DrawStatus();
    DrawMaterialButton();
}

} // namespace

void BindFluidInspectorContext(EditorContext* ctx)
{
    s_context = ctx;
}

void DrawFluidAssetInspector(const std::string& absPath,
                             renderer::ResourceManager* /*resources*/,
                             renderer::IImGuiRenderer* /*imguiRenderer*/,
                             std::string* /*volumeBakeRequest*/)
{
    LoadIfNeeded(absPath);
    PollBake();
    ImGui::PushID("fluid_asset_summary");

    ImGui::BeginDisabled(s_context == nullptr);
    if (ImGui::Button(LOC("Open in Fluid Editor"), { -1.0f, ImGui::GetFrameHeight() * 1.8f })) {
        s_context->requests.Post(request::OpenFluidEditor{ absPath });
    }
    ImGui::EndDisabled();
    Tooltip(LOCT("Editing sources, forces, obstacles, look and output, and the live preview, are done in the Fluid Editor.\n"
                 "Double-clicking a .fluid in the Asset Browser also opens it."));

    if (s_state.loaded) {
        DrawRecipeSummary();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
        widgets::TextWrapped(LOCT("Failed to load: %s"), s_state.loadError.c_str());
        ImGui::PopStyleColor();
    }
    DrawBakeSection();
    DrawSiblingOutputs();

    ImGui::PopID();
}

} // namespace fbzz::editor
