/// @file    AssetImportOperators.cpp
/// @brief   外部ファイルを projectRoot 配下へコピーして取り込む Operator (asset.import)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの asset.import のコピーの実体は、この Operator が持つ。バスは引数を読んで呼ぶだけ。
/// @note ファイルのコピーは Undo に載せない Action。取り込み元を失う操作ではないため、Undo は不要。
#include "AssetImportOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>

#include <string>
#include <system_error>
#include <utility>

namespace fbzz::editor {

OpResult PlanAssetImport(const EditorContext& ctx, const std::string& src, const std::string& dst, AssetImportPlan& plan)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty()) {
        return OpResult::Err("NO_PROJECT", "projectRoot is not set");
    }
    if (src.empty() || dst.empty()) {
        return OpResult::Err("BAD_ARG", "src and dst are required");
    }
    std::error_code ec;
    const fs::path srcPath = fs::weakly_canonical(fs::path(src), ec);
    const fs::path dstPath = fs::weakly_canonical(fs::path(ctx.projectRoot) / fs::path(dst), ec);
    const fs::path rootPath = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    if (ec) {
        return OpResult::Err("BAD_PATH", "Failed to resolve the path");
    }
    // 取り込み先は projectRoot 配下限定 (取り込み元は任意許可)。
    if (dstPath.generic_string().rfind(rootPath.generic_string(), 0) != 0) {
        return OpResult::Err("BAD_PATH", "dst is outside projectRoot");
    }
    if (!fs::exists(srcPath, ec) || fs::is_directory(srcPath, ec)) {
        return OpResult::Err("SRC_NOT_FOUND", "src file not found: " + src);
    }
    plan.source = srcPath;
    plan.destination = dstPath;
    return OpResult::Ok();
}

void RegisterAssetImportOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id       = "asset.import";
    op.label    = "Import Asset File";
    op.category = "Assets";
    op.desc     = "Imports an external file by copying it to dst under projectRoot. An existing file is overwritten.";
    op.caution  = "Overwrites a file of the same name at dst. Not recorded in Undo.";
    op.kind     = OpKind::Action;

    OpParam srcParam;
    srcParam.name     = "src";
    srcParam.type     = OpParamType::String;
    srcParam.desc     = "Source file to import (any location)";
    srcParam.required = false;
    OpParam dstParam;
    dstParam.name     = "dst";
    dstParam.type     = OpParamType::String;
    dstParam.desc     = "Import destination, relative to projectRoot";
    dstParam.required = false;
    OpParam dryRunParam;
    dryRunParam.name         = "dryRun";
    dryRunParam.type         = OpParamType::Bool;
    dryRunParam.desc         = "If true, writes nothing and only returns the validation and a preview of the import destination";
    dryRunParam.required     = false;
    dryRunParam.defaultValue = false;
    op.params = { srcParam, dstParam, dryRunParam };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        namespace fs = std::filesystem;
        EditorContext& ctx = context.ctx;
        const std::string dst = args.GetString("dst");
        AssetImportPlan plan;
        if (OpResult planned = PlanAssetImport(ctx, args.GetString("src"), dst, plan); !planned.ok) {
            return planned;
        }
        std::error_code ec;
        if (args.GetBool("dryRun")) {
            OpData preview = OpData::MakeObject();
            preview.Set("dryRun", OpData(true));
            preview.Set("would", OpData("asset.import"));
            preview.Set("dst", OpData(plan.destination.generic_string()));
            return OpResult::Data(std::move(preview));
        }
        fs::create_directories(plan.destination.parent_path(), ec);
        fs::copy_file(plan.source, plan.destination, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            return OpResult::Err("IMPORT_FAILED", "Copy failed: " + ec.message());
        }
        // 取り込み後に AssetBrowser を更新させる。
        ctx.requests.Post(request::RefreshAssetBrowser{});
        OpData data = OpData::MakeObject();
        data.Set("imported", OpData(dst));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
