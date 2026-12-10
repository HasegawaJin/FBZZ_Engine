/// @file    ModelImportOperators.cpp
/// @brief   モデル原本の検査・設定・変換をMCPとパレットへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/ModelImport.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

constexpr const char* SOURCE_DCC[] = {"Auto", "Maya", "Blender"};
constexpr const char* UP_AXIS[] = {"Auto", "YUp", "ZUp"};
constexpr const char* NORMAL_CONVENTION[] = {"DirectX", "OpenGL"};
constexpr const char* COMPRESSION[] = {"Auto", "BC1", "BC3", "BC4", "BC5", "BC6H", "BC7", "None"};

OpData Strings(const std::vector<std::string>& values)
{
    OpData result = OpData::MakeArray();
    for (const auto& value : values) {
        result.Push(OpData(value));
    }
    return result;
}

template<std::size_t N, typename T>
bool ReadEnum(const OpData& data, T& output, const char* const (&values)[N])
{
    if (!data.IsString()) {
        return false;
    }
    for (std::size_t i = 0; i < N; ++i) {
        if (data.AsString() != values[i]) {
            continue;
        }
        output = static_cast<T>(i);
        return true;
    }
    return false;
}

bool ReadStrings(const OpData& data, std::vector<std::string>& output)
{
    if (!data.IsArray() || data.AsArray().size() > 1024) {
        return false;
    }
    std::vector<std::string> result;
    for (const auto& item : data.AsArray()) {
        if (!item.IsString() || item.AsString().empty()) {
            return false;
        }
        if (std::find(result.begin(), result.end(), item.AsString()) != result.end()) {
            return false;
        }
        result.push_back(item.AsString());
    }
    output = std::move(result);
    return true;
}

bool ReadNumber(const OpData& data, double& output)
{
    if (!data.IsInt() && !data.IsFloat()) {
        return false;
    }
    const double value = data.IsInt() ? static_cast<double>(data.AsInt64()) : data.AsDouble();
    if (!std::isfinite(value)) {
        return false;
    }
    output = value;
    return true;
}

bool ReadClips(const OpData& data, std::vector<AnimationClipImportSettings>& output)
{
    if (!data.IsArray() || data.AsArray().size() > 1024) {
        return false;
    }
    std::vector<AnimationClipImportSettings> result;
    for (const auto& row : data.AsArray()) {
        if (!row.IsObject()) {
            return false;
        }
        AnimationClipImportSettings clip;
        for (const auto& [key, value] : row.AsObject()) {
            if (key == "name") {
                if (!value.IsString() || value.AsString().empty()) {
                    return false;
                }
                clip.name = value.AsString();
            } else if (key == "loop") {
                if (!value.IsBool()) {
                    return false;
                }
                clip.loop = value.AsBool();
            } else if (key == "startFrame") {
                if (!ReadNumber(value, clip.startFrame) || clip.startFrame < 0.0) {
                    return false;
                }
            } else if (key == "endFrame") {
                if (!ReadNumber(value, clip.endFrame) || clip.endFrame < -1.0) {
                    return false;
                }
            } else if (key == "outputName") {
                if (!value.IsString()) {
                    return false;
                }
                clip.outputName = value.AsString();
                if (clip.outputName.find_first_of("/\\:") != std::string::npos || clip.outputName == "." || clip.outputName == "..") {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (clip.name.empty() || (clip.endFrame >= 0.0 && clip.endFrame <= clip.startFrame)) {
            return false;
        }
        for (const auto& previous : result)
            if (previous.name == clip.name || (!clip.outputName.empty() && previous.outputName == clip.outputName)) {
                return false;
            }
        result.push_back(std::move(clip));
    }
    output = std::move(result);
    return true;
}

/// @note 未指定項目は保存済み設定を保持し、不正入力は原本・設定・生成物へ触れる前に拒否する。
bool PatchOptions(const OpData& data, FbxImportOptions& options)
{
    if (!data.IsObject()) {
        return false;
    }
    FbxImportOptions staged = options;
    for (const auto& [key, value] : data.AsObject()) {
        if (key == "sourceDcc") {
            if (!ReadEnum(value, staged.sourceDcc, SOURCE_DCC)) {
                return false;
            }
        } else if (key == "upAxis") {
            if (!ReadEnum(value, staged.upAxis, UP_AXIS)) {
                return false;
            }
        } else if (key == "normalMapConvention") {
            if (!ReadEnum(value, staged.normalMapConvention, NORMAL_CONVENTION)) {
                return false;
            }
        } else if (key == "defaultCompression") {
            if (!ReadEnum(value, staged.defaultCompression, COMPRESSION)) {
                return false;
            }
        } else if (key == "unitScaleMultiplier") {
            double scale = 0.0;
            if (!ReadNumber(value, scale) || scale <= 0.0 || scale > 10000.0) {
                return false;
            }
            staged.unitScaleMultiplier = static_cast<float>(scale);
        } else if (key == "generateNormals" || key == "generateTangents" || key == "generateTexDescriptors") {
            if (!value.IsBool()) {
                return false;
            }
            if (key == "generateNormals") {
                staged.generateNormals = value.AsBool();
            } else if (key == "generateTangents") {
                staged.generateTangents = value.AsBool();
            } else {
                staged.generateTexDescriptors = value.AsBool();
            }
        } else if (key == "rootMotionNodeName") {
            if (!value.IsString()) {
                return false;
            }
            staged.rootMotionNodeName = value.AsString();
        } else if (key == "selectedMeshNames") {
            if (!ReadStrings(value, staged.selectedMeshNames)) {
                return false;
            }
        } else if (key == "selectedAnimNames") {
            if (!ReadStrings(value, staged.selectedAnimNames)) {
                return false;
            }
        } else if (key == "clipSettings") {
            if (!ReadClips(value, staged.clipSettings)) {
                return false;
            }
        } else {
            return false;
        }
    }
    options = std::move(staged);
    return true;
}

OpData DescribeOptions(const FbxImportOptions& options)
{
    OpData data = OpData::MakeObject();
    data.Set("sourceDcc", OpData(SOURCE_DCC[static_cast<int>(options.sourceDcc)]));
    data.Set("upAxis", OpData(UP_AXIS[static_cast<int>(options.upAxis)]));
    data.Set("normalMapConvention", OpData(NORMAL_CONVENTION[static_cast<int>(options.normalMapConvention)]));
    data.Set("defaultCompression", OpData(COMPRESSION[static_cast<int>(options.defaultCompression)]));
    data.Set("unitScaleMultiplier", OpData(options.unitScaleMultiplier));
    data.Set("generateNormals", OpData(options.generateNormals));
    data.Set("generateTangents", OpData(options.generateTangents));
    data.Set("generateTexDescriptors", OpData(options.generateTexDescriptors));
    data.Set("rootMotionNodeName", OpData(options.rootMotionNodeName));
    data.Set("selectedMeshNames", Strings(options.selectedMeshNames));
    data.Set("selectedAnimNames", Strings(options.selectedAnimNames));
    OpData clips = OpData::MakeArray();
    for (const auto& clip : options.clipSettings) {
        OpData row = OpData::MakeObject();
        row.Set("name", OpData(clip.name));
        row.Set("loop", OpData(clip.loop));
        row.Set("startFrame", OpData(clip.startFrame));
        row.Set("endFrame", OpData(clip.endFrame));
        row.Set("outputName", OpData(clip.outputName));
        clips.Push(std::move(row));
    }
    data.Set("clipSettings", std::move(clips));
    return data;
}

/// @note canonicalなAssets配下の原本だけを受け、Library派生物と外部SDKを書き換えない。
std::string ResolveModelSource(const EditorContext& ctx, const std::string& input)
{
    namespace fs = std::filesystem;
    if (input.empty() || ctx.projectRoot.empty()) {
        return {};
    }
    std::string path = input;
    if (path.starts_with("guid:")) {
        path = asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(path));
    }
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    fs::path source = util::path_util::FromUtf8(path);
    const fs::path root = fs::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(ctx.projectRoot)), error);
    if (error) {
        return {};
    }
    if (source.is_relative()) {
        source = util::path_util::FromUtf8(ctx.projectRoot) / source;
    }
    source = fs::weakly_canonical(source, error);
    if (error || !fs::is_regular_file(source, error) || error) {
        return {};
    }
    const fs::path relative = fs::relative(source, root, error);
    if (error || relative.empty() || relative.is_absolute()) {
        return {};
    }
    for (const auto& part : relative) if (part == "..") return {};
    if (!asset::IsModelSourcePath(util::path_util::ToUtf8(source))) {
        return {};
    }
    return util::path_util::ToUtf8(source);
}

OpData Outputs(const std::string& projectRoot, const std::string& sourceGuid)
{
    namespace fs = std::filesystem;
    OpData outputs = OpData::MakeArray();
    const fs::path root = util::path_util::FromUtf8(projectRoot) / "Library" / "Baked" / sourceGuid;
    std::error_code error;
    std::vector<std::string> keys;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error) || error) {
            continue;
        }
        const fs::path relative = fs::relative(it->path(), root, error);
        if (error) {
            break;
        }
        keys.push_back(util::path_util::ToUtf8(relative));
    }
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys) {
        OpData row = OpData::MakeObject();
        row.Set("path", OpData(util::path_util::ToUtf8(root / util::path_util::FromUtf8(key))));
        row.Set("subKey", OpData(key));
        const std::string extension = fs::path(key).extension().string();
        const asset::AssetKind kind = asset::ClassifyAssetExtension(extension);
        if (kind == asset::AssetKind::Animation || kind == asset::AssetKind::Material || extension == ".png") {
            row.Set("reference", OpData("guid:" + asset::AssetDatabase::DeriveGuid(sourceGuid, key)));
        }
        outputs.Push(std::move(row));
    }
    return outputs;
}

/// @brief 非同期に走る取り込み 1 件の記録。
/// @note スレッド: ワーカー (TaskSystem のスレッド) が触るのは future の戻り値だけ。status・finished など他のメンバーは、Operator を実行するメインスレッドだけが読み書きする。
/// @note そのため mutex も atomic も持たず、ワーカーとの受け渡しは future の get() が唯一の同期点になる。
struct ModelImportJob {
    int id = 0; ///< ジョブの ID。
    std::string projectRoot; ///< プロジェクトルート。
    std::string path; ///< 取り込み元のパス。
    std::string sourceGuid; ///< 取り込み元アセットの GUID。
    /// @note ワーカーが ImportModelSource の結果を書き込む口。メインは wait_for(0) で完了を調べ、完了済みのときだけ get() で受け取る (待たない)。
    /// @note future は std::async 以外 (TaskSystem::Submit) の生成物なので、破棄しても完了を待たない。待つのは ModelImportJobs のデストラクターと waitForModelImports だけ。
    std::future<ModelImportResult> future; ///< 非同期の取り込み結果。
    OpData status; ///< 応答に返す状態。
    bool finished = false; ///< 完了したか。
};

/// @note 登録簿の実行と状態照会が共有所有し、ワーカーはリクエスト値だけを保持する。
/// @brief 取り込みジョブの一覧。Operator の exec (メインスレッド) からだけ触る。
struct ModelImportJobs {
    int nextId = 1; ///< 次に発行するジョブ ID。
    std::vector<ModelImportJob> jobs; ///< 実行中と完了済みのジョブ。
    /// @brief 実行中の取り込みが終わるまで待つ。
    ~ModelImportJobs()
    {
        // スレッドの寿命: ワーカーはこの一覧の外へ参照を持たない (ソースとオプションは値コピーで渡している)。
        // それでもワーカーが書き込みの途中でプロセスが終わらないよう、破棄時に未完了の future を全て待つ。待たずに破棄すると、取り込み途中のファイルが残る。
        for (auto& job : jobs) if (job.future.valid()) job.future.wait();
    }
};

} // namespace

void RegisterModelImportOperators(OperatorRegistry& registry)
{
    const auto jobs = std::make_shared<ModelImportJobs>();
    for (const char* id : {"asset.model.inspect", "asset.model.configure", "asset.model.import"}) {
        EditorOperator op;
        op.id = id;
        op.category = "AssetBrowser";
        op.label = id;
        const bool inspect = op.id == "asset.model.inspect";
        const bool configure = op.id == "asset.model.configure";
        op.kind = inspect ? OpKind::Query : OpKind::Action;
        op.dialog = OpDialog::NONE;
        op.desc = inspect ? "Reads the meshes, clips, saved conversion settings, generated outputs and GUIDs of a model source."
            : configure ? "Saves the specified items of the model conversion settings. The conversion is run with asset.model.import."
            : "Converts the model source with the saved settings and options, and updates the settings, cache and index on success.";
        OpParam path;
        path.name = "path";
        path.type = OpParamType::String;
        path.desc = "Path relative to Assets, absolute path inside the project, or a guid: reference to the source";
        op.params.push_back(std::move(path));
        if (!inspect) {
            OpParam options;
            options.name = "options";
            options.type = OpParamType::Data;
            options.required = configure;
            options.desc = "Partially specifies the same keys as the options of inspect. sourceDcc=Auto/Maya/Blender, upAxis=Auto/YUp/ZUp, normalMapConvention=DirectX/OpenGL. clipSettings is an array of name/loop/startFrame/endFrame/outputName.";
            op.params.push_back(std::move(options));
            op.caution = "Updates the meta of the source and the regenerable Library/Baked. File generation is not covered by Undo.";
        }
        op.poll = [inspect](const OpContext& context, const OpArgs&) {
            return !context.ctx.projectRoot.empty() && (inspect || !context.ctx.playMode || context.ctx.playMode->IsInEditor());
        };
        // この exec はメインスレッドで動く。jobs (shared_ptr) の中身はメインスレッドだけが触るので、ロックは要らない。
        // 取り込みは未完了のジョブがあれば新しく受け付けない (MODEL_IMPORT_BUSY)。ImportModelSource の内部も全体が 1 本のロックで直列なので、並べて走らせても速くならない。
        op.exec = [inspect, configure, jobs](OpContext& context, const OpArgs& args) {
            if (!inspect) for (const auto& job : jobs->jobs)
                if (!job.finished) {
                    return OpResult::Err("MODEL_IMPORT_BUSY", "Confirm the previous model conversion has finished with asset.model.status.");
                }
            const std::string source = ResolveModelSource(context.ctx, args.GetString("path"));
            if (source.empty()) {
                return OpResult::Err("MODEL_SOURCE_NOT_FOUND", "Specify an FBX/glTF/GLB/OBJ source under Assets.");
            }
            FbxImportOptions options;
            const bool savedSettings = FbxMetaSerializer::LoadOptions(source, options);
            if (const OpData* patch = args.GetData("options"); patch && !PatchOptions(*patch, options)) {
                return OpResult::Err("BAD_ARG", "A key, type, value or clip range in options is invalid. Check the current settings with asset.model.inspect.");
            }
            const FbxScanResult scan = FbxImportTool::Scan(source);
            if (!scan.valid) {
                return OpResult::Err("MODEL_SCAN_FAILED", "Could not analyze the model source.");
            }
            for (const auto& name : options.selectedMeshNames)
                if (std::find(scan.meshNames.begin(), scan.meshNames.end(), name) == scan.meshNames.end()) {
                    return OpResult::Err("BAD_ARG", "Mesh does not exist: " + name);
                }
            for (const auto& name : options.selectedAnimNames)
                if (std::find(scan.animNames.begin(), scan.animNames.end(), name) == scan.animNames.end()) {
                    return OpResult::Err("BAD_ARG", "Clip does not exist: " + name);
                }
            for (const auto& clip : options.clipSettings)
                if (std::find(scan.animNames.begin(), scan.animNames.end(), clip.name) == scan.animNames.end()) {
                    return OpResult::Err("BAD_ARG", "Clip setting does not exist: " + clip.name);
                }
            if (configure) {
                const auto saved = SaveModelImportOptions(source, options);
                if (saved == ModelSettingsWriteResult::BUSY) {
                    return OpResult::Err("MODEL_IMPORT_BUSY", "A model conversion is in progress.");
                }
                if (saved == ModelSettingsWriteResult::FAILED) {
                    return OpResult::Err("MODEL_SETTINGS_WRITE_FAILED", "Could not save the model settings.");
                }
            }
            if (!inspect && !configure) {
                for (const auto& job : jobs->jobs)
                    if (!job.finished) {
                        return OpResult::Err("MODEL_IMPORT_BUSY", "Confirm the previous model conversion has finished with asset.model.status.");
                    }
                if (jobs->jobs.size() >= 32) {
                    jobs->jobs.erase(jobs->jobs.begin());
                }
                static_cast<void>(asset::AssetDatabase::GuidFromPath(source));
                ModelImportJob job;
                job.id = jobs->nextId++;
                job.projectRoot = context.ctx.projectRoot;
                job.path = source;
                job.sourceGuid = asset::AssetDatabase::TryGetGuidFromPath(source);
                job.status = OpData::MakeObject();
                job.status.Set("job", OpData(job.id));
                job.status.Set("path", OpData(source));
                job.status.Set("state", OpData("running"));
                // エディター終了時など、他のコードが「取り込みが走っているか」を知るための窓口。
                // weak_ptr にしているのは、窓口を持つ EditorContext の方が長生きしても、破棄済みの jobs を触らないため (lock が失敗すれば false を返す)。
                context.ctx.modelImportBusy = [weak = std::weak_ptr<ModelImportJobs>(jobs)] {
                    if (const auto state = weak.lock())
                        for (const auto& active : state->jobs)
                            if (active.future.valid() && active.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                                return true;
                            }
                    return false;
                };
                // 終了処理から呼ばれ、走っているワーカーの完了を待つ。wait() はワーカーが終わるまでメインスレッドを眠らせる (起こすのはワーカーの終了)。
                // 待たずに ModelImportJobs ごと破棄してプロジェクトを閉じると、生成中のファイルが壊れる。
                context.ctx.waitForModelImports = [weak = std::weak_ptr<ModelImportJobs>(jobs)] {
                    if (const auto state = weak.lock())
                        for (auto& active : state->jobs) if (active.future.valid()) active.future.wait();
                };
                // ワーカーへ渡すのは source と options の値コピーだけ。jobs や context は渡さないので、Operator が終わってもワーカーは安全に動き続けられる。
                // ここから先、取り込みの進行 (ファイル生成) はワーカーが行い、メインは status Operator で完了を確認する。
                job.future = fbzz::TaskSystem::Submit([source, options] { return ImportModelSource(source, options); });
                OpData status = job.status;
                jobs->jobs.push_back(std::move(job));
                return OpResult::Data(std::move(status));
            }
            if (!inspect) {
                context.ctx.requests.Post(request::RefreshAssetBrowser{});
            }
            const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(source);
            OpData data = OpData::MakeObject();
            data.Set("path", OpData(source));
            data.Set("savedSettings", OpData(savedSettings || !inspect));
            data.Set("options", DescribeOptions(options));
            data.Set("meshNames", Strings(scan.meshNames));
            data.Set("animNames", Strings(scan.animNames));
            data.Set("detectedSourceDcc", OpData(SOURCE_DCC[static_cast<int>(scan.detectedSourceDcc)]));
            data.Set("reference", OpData(guid.empty() ? "" : "guid:" + guid));
            data.Set("outputs", guid.empty() ? OpData::MakeArray() : Outputs(context.ctx.projectRoot, guid));
            data.Set("imported", OpData(!inspect && !configure));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
    EditorOperator status;
    status.id = "asset.model.status";
    status.label = "Model Import Status";
    status.category = "AssetBrowser";
    status.kind = OpKind::Query;
    status.desc = "Returns completion, failure and generated-output GUIDs of conversion jobs. The latest 32 are kept.";
    OpParam jobParam;
    jobParam.name = "job";
    jobParam.type = OpParamType::Int;
    jobParam.desc = "Job number returned by asset.model.import";
    status.params.push_back(std::move(jobParam));
    // status はメインスレッドで動く。完了済みのジョブだけ get() で結果を受け取り、AssetDatabase などメインスレッド専用の更新をここで行う (ワーカーは触らない)。
    status.exec = [jobs](OpContext& context, const OpArgs& args) {
        for (auto& job : jobs->jobs) {
            if (job.id != args.GetInt("job")) {
                continue;
            }
            // wait_for(0 秒) は待たずに状態を返す。ready なら get() は待たずに戻るので、MCP の応答は止まらない。
            // get() 以降は、ワーカーが書いた結果をメインが安全に読める。
            if (!job.finished && job.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                const ModelImportResult result = job.future.get();
                const bool success = result.imported && result.optionsSaved && result.cacheSaved;
                job.status.Set("state", OpData(success ? "done" : "failed"));
                job.status.Set("imported", OpData(result.imported));
                job.status.Set("optionsSaved", OpData(result.optionsSaved));
                job.status.Set("cacheSaved", OpData(result.cacheSaved));
                if (!success) {
                    job.status.Set("errorCode", OpData(result.imported ? "MODEL_METADATA_WRITE_FAILED" : "MODEL_IMPORT_FAILED"));
                }
                if (result.imported && context.ctx.projectRoot == job.projectRoot) {
                    asset::AssetDatabase::IndexBakedLibrary(job.projectRoot + "/Library/Baked");
                    asset::AssetManager::FlushFailed();
                    asset::AssetManager::Unload<asset::ModelAsset>(job.path);
                    context.ctx.requests.Post(request::RefreshAssetBrowser{});
                }
                const std::string& guid = job.sourceGuid;
                job.status.Set("outputs", guid.empty() ? OpData::MakeArray() : Outputs(job.projectRoot, guid));
                job.finished = true;
            }
            return OpResult::Data(job.status);
        }
        return OpResult::Err("MODEL_IMPORT_JOB_NOT_FOUND", "There is no such model conversion job.");
    };
    registry.Register(std::move(status));
}

} // namespace fbzz::editor
