/// @file    FluidBakeOperators.cpp
/// @brief   .fluid の焼き・プレビューの受付、ジョブの取消、素材から演出 (.fluid と .vfx) までの作成 Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの fluid.bake / fluid.preview / fluid.cancel / fluid.createEffect の実体。焼きはジョブを受け付けるだけで id を返し、結果は fluid.jobStatus で追う。Undo には載せない (同名の既存アセットを壊しうるため)。
/// @note fluid.asset.create_effect は .fluid の書き込みだけを Undo 履歴へ積み、焼きのジョブは積まない。
/// @see Docs/design/editor-operator-model.md
#include "FluidAssetSupport.hpp"
#include "Op/OperatorSupport.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

constexpr const char* JOB_POLL_TOOL = "fluid_job_status";

OpResult FluidServiceUnavailable()
{
    return OpResult::Err("SERVICE_UNAVAILABLE", "The fluid bake service is unavailable (it can only be used in the editor itself).");
}

/// @brief seed は 0〜4294967295 に収める。数値でなければ 0 (指定なし)。
std::uint32_t ReadSeed(const OpArgs& args)
{
    const OpData* seed = args.GetData("seed");
    double number = 0.0;
    if (seed == nullptr || !FluidNumber(*seed, number)) {
        return 0;
    }
    return static_cast<std::uint32_t>(std::clamp(number, 0.0, 4294967295.0));
}

/// @brief createEffect の name はそのままファイル名になる。区切り文字を許すと dir の外へ書けてしまう。
bool IsFluidEffectName(const std::string& name)
{
    if (name.empty() || name.size() > 64 || name.front() == '.') {
        return false;
    }
    // Windows は末尾の空白とドットを黙って落とすため、書いた名前と実ファイル名がずれる。
    if (name.back() == '.' || name.back() == ' ') {
        return false;
    }
    for (const char character : name) {
        if (static_cast<unsigned char>(character) < 0x20) {
            return false;
        }
        if (std::string_view("\\/:*?\"<>|").find(character) != std::string_view::npos) {
            return false;
        }
    }
    return true;
}

/// @brief fluid.bake.preview / fluid.bake.start の共通の前半。サービスとファイルを確かめる。
bool PrepareFluidJob(const OpContext& context, const OpArgs& args, std::filesystem::path& file, std::string& relative,
                     OpResult& err)
{
    if (context.ctx.fluidBake == nullptr) {
        err = FluidServiceUnavailable();
        return false;
    }
    if (!ResolveFluidPath(context.ctx, args.GetString("path"), file, relative, err)) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        err = OpResult::Err("FLUID_NOT_FOUND", ".fluid not found: " + relative);
        return false;
    }
    return true;
}

OpResult AcceptedJob(std::uint32_t id, const std::string& relative)
{
    OpResult result;
    result.data.Set("job", OpData(static_cast<std::int64_t>(id)));
    result.data.Set("async", OpData(true));
    result.data.Set("poll", OpData(JOB_POLL_TOOL));
    result.data.Set("path", OpData(relative));
    return result;
}

/// @brief fluid.bake.preview。1 コマ (または連番の比較シート) を描くジョブを受け付ける。
OpResult PreviewFluid(OpContext& context, const OpArgs& args)
{
    std::filesystem::path file;
    std::string relative;
    OpResult err;
    if (!PrepareFluidJob(context, args, file, relative, err)) {
        return err;
    }
    if (args.GetBool("dryRun")) {
        OpResult preview = DryRunResult("fluid.preview");
        preview.data.Set("path", OpData(relative));
        return preview;
    }
    FluidPreviewRequest request;
    request.fluidPath = FluidAbsolutePath(file);
    double number = 0.0;
    // コマ番号が第一級。秒しか来なければ一番近いコマへ吸着させる (どのコマでもない絵を作らない)。
    if (const OpData* frame = args.GetData("frame"); frame != nullptr && FluidNumber(*frame, number)) {
        request.frame = std::clamp(FluidExactInt(*frame), 0, 1023);
    } else if (const OpData* time = args.GetData("time"); time != nullptr && FluidNumber(*time, number)) {
        request.frame = -1;
        request.time = std::clamp(static_cast<float>(number), 0.0f, 600.0f);
    }
    if (const OpData* size = args.GetData("size"); size != nullptr && FluidNumber(*size, number)) {
        request.size = std::clamp(FluidExactInt(*size), 32, 2048);
    }
    request.contactSheet = args.GetBool("contactSheet", false);
    if (const OpData* variants = args.GetData("variants"); variants != nullptr && FluidNumber(*variants, number)) {
        request.variants = std::clamp(FluidExactInt(*variants), 1, 16);
    }
    if (args.GetData("seed") != nullptr) {
        request.seed = ReadSeed(args);
    }
    if (request.variants > 1) {
        request.contactSheet = true;
    }
    FluidJobError jobError;
    const std::uint32_t id = context.ctx.fluidBake->EnqueuePreview(context.ctx, request, jobError);
    if (id == 0) {
        return OpResult::Err(jobError.code.empty() ? "FLUID_BAKE_FAILED" : jobError.code, jobError.message);
    }
    return AcceptedJob(id, relative);
}

/// @brief fluid.bake.start。.fluid を焼き、隣へ .mat を作るジョブを受け付ける。
OpResult BakeFluid(OpContext& context, const OpArgs& args)
{
    std::filesystem::path file;
    std::string relative;
    OpResult err;
    if (!PrepareFluidJob(context, args, file, relative, err)) {
        return err;
    }
    if (args.GetBool("dryRun")) {
        OpResult preview = DryRunResult("fluid.bake");
        preview.data.Set("path", OpData(relative));
        return preview;
    }
    FluidBakeRequest request;
    request.fluidPath = FluidAbsolutePath(file);
    request.seed = ReadSeed(args);
    FluidJobError jobError;
    const std::uint32_t id = context.ctx.fluidBake->EnqueueBake(context.ctx, request, jobError);
    if (id == 0) {
        return OpResult::Err(jobError.code.empty() ? "FLUID_BAKE_FAILED" : jobError.code, jobError.message);
    }
    std::filesystem::path materialRelative(relative);
    materialRelative.replace_extension(".mat");
    OpResult result = AcceptedJob(id, relative);
    result.data.Set("materialPath", OpData(materialRelative.generic_string()));
    return result;
}

/// @brief fluid.bake.cancel。ジョブの取消を要求する。
OpResult CancelFluidJob(OpContext& context, const OpArgs& args)
{
    double number = 0.0;
    const OpData* job = args.GetData("job");
    if (job == nullptr || !FluidNumber(*job, number) || number < 1.0 || number > 4294967295.0
        || std::floor(number) != number) {
        return OpResult::Err("BAD_ARG", "job (an integer of 1 or more) is required.");
    }
    if (context.ctx.fluidBake == nullptr) {
        return FluidServiceUnavailable();
    }
    if (args.GetBool("dryRun")) {
        return DryRunResult("fluid.cancel");
    }
    const auto id = static_cast<std::uint32_t>(number);
    OpResult result;
    result.data.Set("job", OpData(static_cast<std::int64_t>(id)));
    result.data.Set("cancelled", OpData(context.ctx.fluidBake->Cancel(id)));
    return result;
}

/// @brief fluid.asset.create_effect。プリセットから .fluid を書き、必要なら焼いて .vfx まで作るジョブを受け付ける。
OpResult CreateFluidEffect(OpContext& context, const OpArgs& args)
{
    namespace fs = std::filesystem;
    EditorContext& ctx = context.ctx;
    const std::string name = args.GetString("name");
    if (!IsFluidEffectName(name)) {
        return OpResult::Err("BAD_ARG", "name must be a single file name (up to 64 characters; no separators or leading '.').");
    }
    std::string dir = args.GetString("dir");
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) {
        dir.pop_back();
    }
    if (dir.empty()) {
        dir = "Assets/VFX/Fluid";
    }

    fs::path file;
    std::string relative;
    OpResult err;
    if (!ResolveFluidPath(ctx, dir + "/" + name + ".fluid", file, relative, err)) {
        return err;
    }
    std::error_code ec;
    if (fs::exists(file, ec)) {
        return OpResult::Err("FLUID_EXISTS", "Already exists: " + relative);
    }

    std::string presetName = args.GetString("preset");
    if (presetName.empty()) {
        presetName = "Smoke";
    }
    asset::FluidPreset preset = asset::FluidPreset::Smoke;
    if (!FindFluidPreset(presetName, preset)) {
        return OpResult::Err("UNKNOWN_PRESET", "Unknown preset: " + presetName + " (" + FluidPresetIdList() + ")");
    }
    fluid::FluidRecipe recipe = asset::MakeFluidPreset(preset);
    std::vector<std::string> changed;
    std::vector<std::string> clamped;
    std::vector<std::string> warnings;
    if (const OpData* fields = args.GetData("fields")) {
        if (!fields->IsObject()) {
            return OpResult::Err("BAD_ARG", "fields must be an object.");
        }
        if (!ApplyFluidFields(recipe, *fields, changed, err, &clamped)) {
            return err;
        }
        if (!CheckFluidTextureSources(ctx, recipe, changed, warnings, err)) {
            return err;
        }
    }

    const bool bake = args.GetBool("bake", true);
    // 焼けないと分かっているのに .fluid だけ書くと、成功に見えて何も出ない。書く前に止める。
    if (bake && ctx.fluidBake == nullptr) {
        return FluidServiceUnavailable();
    }

    fs::path vfxFile = file;
    vfxFile.replace_extension(".vfx");
    fs::path vfxRelative(relative);
    vfxRelative.replace_extension(".vfx");
    fs::path materialRelative(relative);
    materialRelative.replace_extension(".mat");

    OpData result = OpData::MakeObject();
    result.Set("fluidPath", OpData(relative));
    result.Set("preset", OpData(presetName));
    result.Set("changed", FluidStringList(changed));
    if (!clamped.empty()) {
        result.Set("clamped", FluidStringList(clamped));
    }
    if (!warnings.empty()) {
        result.Set("warnings", FluidStringList(warnings));
    }
    if (bake) {
        result.Set("materialPath", OpData(materialRelative.generic_string()));
        result.Set("vfxPath", OpData(vfxRelative.generic_string()));
    }

    if (args.GetBool("dryRun")) {
        OpResult preview = DryRunResult("fluid.createEffect");
        preview.data.Set("detail", std::move(result));
        return preview;
    }
    const std::string label = HistoryLabel(context, "Create Fluid Effect");
    if (!context.undo.Execute(MakeFluidReplaceCommand(ctx, label, file, recipe, relative))) {
        return OpResult::Err("FLUID_WRITE_FAILED", "Cannot write the .fluid: " + relative);
    }
    if (!bake) {
        return OpResult::Data(std::move(result));
    }

    FluidBakeRequest request;
    request.fluidPath = FluidAbsolutePath(file);
    request.vfxPath = FluidAbsolutePath(vfxFile);
    request.vfxRootName = name;
    FluidJobError jobError;
    const std::uint32_t id = ctx.fluidBake->EnqueueBake(ctx, request, jobError);
    if (id == 0) {
        // .fluid は書けているので失敗にはしない。焼きだけを fluid_bake でやり直せる。
        OpData bakeError = OpData::MakeObject();
        bakeError.Set("code", OpData(jobError.code.empty() ? std::string("FLUID_BAKE_FAILED") : jobError.code));
        bakeError.Set("message", OpData(jobError.message));
        result.Set("bakeError", std::move(bakeError));
        return OpResult::Data(std::move(result));
    }
    result.Set("job", OpData(static_cast<std::int64_t>(id)));
    result.Set("async", OpData(true));
    result.Set("poll", OpData(JOB_POLL_TOOL));
    return OpResult::Data(std::move(result));
}

EditorOperator MakeJobOperator(const char* id, const char* label, const char* description, std::vector<OpParam> params,
                               OpExec exec)
{
    EditorOperator op;
    op.id = id;
    op.label = label;
    op.category = "Fluid";
    op.desc = description;
    op.kind = OpKind::Action;
    op.dialog = OpDialog::NONE;
    op.params = std::move(params);
    op.exec = std::move(exec);
    return op;
}

} // namespace

void RegisterFluidBakeOperators(OperatorRegistry& registry)
{
    const OpParam path = MakeParam("path", OpParamType::String, "projectRoot-relative path of the .fluid");
    const OpParam seed = MakeParam("seed", OpParamType::Data, "Bake seed (0 means unspecified)");
    registry.Register(MakeJobOperator(
        "fluid.bake.preview", "Preview Fluid", "Accepts a job that renders one frame of a .fluid (or a comparison sheet of variants images) and returns a job.",
        { path, MakeParam("frame", OpParamType::Data, "Frame number (0-1023)"), MakeParam("time", OpParamType::Data, "Seconds (snapped to the nearest frame)"),
          MakeParam("size", OpParamType::Data, "Pixels per side (32-2048)"), MakeParam("contactSheet", OpParamType::Bool, "Make a comparison sheet"),
          MakeParam("variants", OpParamType::Data, "Number of images with varied seeds (1-16)"), seed,
          MakeParam("dryRun", OpParamType::Bool, "Only validates without executing, and returns what would be done (AI bus dryRun)") },
        PreviewFluid));
    registry.Register(MakeJobOperator(
        "fluid.bake.start", "Bake Fluid", "Accepts a job that bakes a .fluid and returns a job. Track completion with fluid_job_status.",
        { path, seed, MakeParam("dryRun", OpParamType::Bool, "Only validates without executing, and returns what would be done (AI bus dryRun)") }, BakeFluid));
    registry.Register(MakeJobOperator(
        "fluid.bake.cancel", "Cancel Fluid Job", "Requests cancellation of a bake or preview job.",
        { MakeParam("job", OpParamType::Data, "Job id (an integer of 1 or more)"), MakeParam("dryRun", OpParamType::Bool, "Only validates without executing, and returns what would be done (AI bus dryRun)") }, CancelFluidJob));
    registry.Register(MakeJobOperator(
        "fluid.asset.create_effect", "Create Fluid Effect", "Accepts a job that creates a .fluid from a preset, bakes it and creates a .vfx.",
        { MakeParam("name", OpParamType::String, "A single file name"), MakeParam("dir", OpParamType::String, "Output folder (default Assets/VFX/Fluid)"),
          MakeParam("preset", OpParamType::String, "Preset identifier (default Smoke)"), MakeParam("fields", OpParamType::Data, "Items to specify partially"),
          MakeParam("bake", OpParamType::Bool, "Whether to bake (default true)"), MakeParam("dryRun", OpParamType::Bool, "Only validates without executing, and returns what would be done (AI bus dryRun)") },
        CreateFluidEffect));
}

} // namespace fbzz::editor
