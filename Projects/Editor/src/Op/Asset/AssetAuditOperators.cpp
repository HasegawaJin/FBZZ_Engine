/// @file    AssetAuditOperators.cpp
/// @brief   アセット検査の開始と結果の読み取りを、画面と同じ検査の上で操作として公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/Panels/AssetBrowser/AssetAuditPanel.hpp>
#include "Asset/Audit/AssetAuditSession.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

using assetaudit::AuditReport;

OpData AuditNumber(std::uint64_t value)
{
    return OpData(static_cast<std::int64_t>(value));
}

/// @brief ファイル名の一覧を、件数と先頭の数件にする。
OpData AuditPaths(const std::vector<std::string>& paths)
{
    constexpr std::size_t MAX_PATHS = 50;
    OpData names = OpData::MakeArray();
    for (std::size_t index = 0; index < (std::min)(paths.size(), MAX_PATHS); ++index) {
        names.Push(OpData(paths[index]));
    }
    OpData data = OpData::MakeObject();
    data.Set("count", AuditNumber(paths.size()));
    data.Set("paths", std::move(names));
    return data;
}

const char* AuditStageName(assetaudit::AuditStage stage)
{
    switch (stage) {
    case assetaudit::AuditStage::LISTING:
        return "listing";
    case assetaudit::AuditStage::REFERENCES:
        return "references";
    case assetaudit::AuditStage::DUPLICATES:
        return "duplicates";
    case assetaudit::AuditStage::TEXTURES:
        return "textures";
    case assetaudit::AuditStage::MODELS:
        return "models";
    }
    return "";
}

OpData DescribeUnused(const assetaudit::UnusedAsset& entry)
{
    OpData row = OpData::MakeObject();
    row.Set("path", OpData(entry.path));
    row.Set("kind", OpData(std::string(asset::AssetKindName(entry.kind))));
    row.Set("bytes", AuditNumber(entry.bytes));
    row.Set("referencedOnlyBy", OpData(entry.referrer));
    return row;
}

OpData DescribeDuplicates(const assetaudit::DuplicateGroup& group)
{
    OpData files = OpData::MakeArray();
    for (const auto& file : group.files) {
        OpData entry = OpData::MakeObject();
        entry.Set("path", OpData(file.path));
        entry.Set("used", OpData(file.used));
        files.Push(std::move(entry));
    }
    OpData row = OpData::MakeObject();
    row.Set("bytes", AuditNumber(group.bytes));
    row.Set("wastedBytes", AuditNumber(group.WastedBytes()));
    row.Set("files", std::move(files));
    return row;
}

OpData DescribeTexture(const assetaudit::TextureCost& texture)
{
    OpData row = OpData::MakeObject();
    row.Set("path", OpData(texture.path));
    row.Set("width", AuditNumber(texture.width));
    row.Set("height", AuditNumber(texture.height));
    row.Set("format", OpData(texture.format));
    row.Set("gpuBytes", AuditNumber(texture.gpuBytes));
    row.Set("bc7Bytes", AuditNumber(texture.compressedBytes));
    row.Set("used", OpData(texture.used));
    return row;
}

OpData DescribeModel(const assetaudit::ModelWithoutLod& model)
{
    OpData row = OpData::MakeObject();
    row.Set("path", OpData(model.path));
    row.Set("triangles", AuditNumber(model.triangles));
    row.Set("placements", AuditNumber(model.placements));
    row.Set("placedTriangles", AuditNumber(model.placedTriangles));
    row.Set("placedIn", AuditPaths(model.owners));
    return row;
}

/// @brief 一覧の offset から limit 件を、1 件ずつ describe に通して並べる。
template <typename Rows, typename Describe>
OpData AuditPage(const Rows& rows, std::size_t total, const OpArgs& args, const Describe& describe)
{
    const auto first = (std::min)(total, static_cast<std::size_t>(args.GetInt("offset")));
    const auto last = (std::min)(total, first + static_cast<std::size_t>(args.GetInt("limit")));
    OpData page = OpData::MakeArray();
    for (std::size_t index = first; index < last; ++index) {
        page.Push(describe(rows[index]));
    }
    OpData data = OpData::MakeObject();
    data.Set("total", AuditNumber(total));
    data.Set("offset", AuditNumber(first));
    data.Set("rows", std::move(page));
    return data;
}

/// @brief 検査の結果から、4 つの一覧の件数と、選ばれた一覧の 1 ページを作る。
void DescribeReport(const AuditReport& report, const OpArgs& args, OpData& data)
{
    const std::size_t textures = report.CountTexturesAtLeast(static_cast<std::uint64_t>(args.GetInt("textureMinMiB")) * assetaudit::BYTES_PER_MIB);
    const auto models = report.ModelsAtLeast(static_cast<std::uint64_t>(args.GetInt("minTriangles")));
    OpData summary = OpData::MakeObject();
    summary.Set("unused", AuditNumber(report.unused.size()));
    summary.Set("unusedBytes", AuditNumber(report.UnusedBytes()));
    summary.Set("duplicateGroups", AuditNumber(report.duplicates.size()));
    summary.Set("duplicateBytes", AuditNumber(report.WastedBytes()));
    summary.Set("heavyTextures", AuditNumber(textures));
    summary.Set("modelsWithoutLod", AuditNumber(models.size()));
    data.Set("summary", std::move(summary));

    OpData coverage = OpData::MakeObject();
    coverage.Set("files", AuditNumber(report.coverage.files));
    coverage.Set("filesWithReferences", AuditNumber(report.coverage.references));
    coverage.Set("unreadable", AuditPaths(report.coverage.unreadable));
    coverage.Set("unknownTextures", AuditPaths(report.coverage.unknownTextures));
    coverage.Set("unmeasuredModels", AuditPaths(report.coverage.unmeasuredModels));
    data.Set("coverage", std::move(coverage));

    const std::string list = args.GetString("list");
    data.Set("list", OpData(list));
    if (list == "duplicates") {
        data.Set("page", AuditPage(report.duplicates, report.duplicates.size(), args, DescribeDuplicates));
    } else if (list == "textures") {
        data.Set("page", AuditPage(report.textures, textures, args, DescribeTexture));
    } else if (list == "models") {
        data.Set("page", AuditPage(models, models.size(), args, [](const auto* model) { return DescribeModel(*model); }));
    } else {
        data.Set("page", AuditPage(report.unused, report.unused.size(), args, DescribeUnused));
    }
}

OpParam AuditInteger(std::string name, std::string desc, int defaultValue, float minValue, float maxValue)
{
    OpParam value;
    value.name = std::move(name);
    value.type = OpParamType::Int;
    value.desc = std::move(desc);
    value.required = false;
    value.defaultValue = defaultValue;
    value.hasRange = true;
    value.minValue = minValue;
    value.maxValue = maxValue;
    return value;
}

} // namespace

void AssetAuditPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    EditorOperator start;
    start.id = "asset.audit.start";
    start.label = "Start Asset Audit";
    start.category = "Asset Audit";
    start.kind = OpKind::Query;
    start.dialog = OpDialog::NONE;
    start.desc = "Starts a read-only audit of the project assets: unused assets, identical files, GPU memory of textures and models placed without LOD. Repeat asset.audit.status until state is finished.";
    start.exec = [session = m_session](OpContext& context, const OpArgs&) {
        if (context.ctx.projectRoot.empty()) {
            return OpResult::Err("NO_PROJECT", "Open a project.");
        }
        session->Start(context.ctx.projectRoot);
        OpData data = OpData::MakeObject();
        data.Set("state", OpData("running"));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(start));

    EditorOperator status;
    status.id = "asset.audit.status";
    status.label = "Read Asset Audit";
    status.category = "Asset Audit";
    status.kind = OpKind::Query;
    status.dialog = OpDialog::NONE;
    status.desc = "Reads the progress of the asset audit, then one page of the chosen list. Rows are sorted by how much can be saved. Unused means that no saved scene, script, data file or project setting leads to the asset; names built at run time are not found. stale is true when assets changed after the audit started.";
    OpParam list;
    list.name = "list";
    list.type = OpParamType::String;
    list.desc = "The list to page through.";
    list.enumValues = {"unused", "duplicates", "textures", "models"};
    list.required = false;
    list.defaultValue = std::string("unused");
    status.params = {std::move(list),
        AuditInteger("offset", "Index of the first row.", 0, 0.0f, 1000000.0f),
        AuditInteger("limit", "Number of rows.", 50, 1.0f, 200.0f),
        AuditInteger("textureMinMiB", "Only textures using at least this much GPU memory.", assetaudit::DEFAULT_TEXTURE_LIMIT_MIB, 0.0f, 4096.0f),
        AuditInteger("minTriangles", "Only models with at least this many triangles.", assetaudit::DEFAULT_TRIANGLE_LIMIT, 0.0f, 100000000.0f)};
    status.exec = [session = m_session](OpContext& context, const OpArgs& args) {
        session->Update(context.ctx.projectRoot);
        OpData data = OpData::MakeObject();
        if (session->IsRunning()) {
            const auto& progress = session->Progress();
            data.Set("state", OpData("running"));
            data.Set("stage", OpData(AuditStageName(progress.stage.load(std::memory_order_relaxed))));
            data.Set("done", AuditNumber(progress.done.load(std::memory_order_relaxed)));
            data.Set("total", AuditNumber(progress.total.load(std::memory_order_relaxed)));
            return OpResult::Data(std::move(data));
        }
        const auto* report = session->Report();
        if (!report) {
            return OpResult::Err("AUDIT_NOT_STARTED", "Start the audit with asset.audit.start.");
        }
        data.Set("state", OpData("finished"));
        data.Set("stale", OpData(session->IsStale()));
        DescribeReport(*report, args, data);
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(status));
}

} // namespace fbzz::editor
