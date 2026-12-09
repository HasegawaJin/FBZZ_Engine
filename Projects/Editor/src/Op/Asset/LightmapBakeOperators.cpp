/// @file    LightmapBakeOperators.cpp
/// @brief   Editor から静的な直接光の照度ベイクを操作する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Rendering/Extraction/Lighting/SceneLightmapInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace fbzz::editor {
namespace {

struct LightmapJob {
    std::vector<asset::LightmapVertex> m_vertices; ///< 受光メッシュから取得したワールド空間の頂点。
    std::vector<uint32_t> m_indices; ///< 受光メッシュの頂点を参照する三角形索引。
    std::vector<asset::LightmapLight> m_lights; ///< 選択ライトの固定値。書き出すタイルと同順。
    std::vector<asset::LightmapTriangle> m_occluders; ///< 選択した静的遮蔽物のワールド三角形。
    std::vector<std::string> m_lightIds; ///< タイル順に並ぶシーン内の光源 UUID。
    std::vector<std::string> m_occluderIds; ///< ベイクに使用した静的遮蔽物の UUID。
    std::string m_receiverId; ///< 受光ノードの永続 UUID。
    std::string m_projectRoot; ///< ベイクを依頼したプロジェクトの絶対パス。
    uint32_t m_resolution = 256; ///< ライトタイルの一辺 [texel]。
    uint32_t m_padding = 4; ///< UV 島の余白の幅 [texel]。
    uint64_t m_sceneGeneration = 0; ///< 実行中にシーンを切り替えたことを検出する識別子。
    std::atomic<float> m_progress = 0.0f; ///< ワーカースレッドが公開する全体進捗 [0,1]。
    std::atomic<bool> m_ready = false; ///< ワーカーが結果と時間を確定した場合に true。
    asset::LightmapBakeResult m_result; ///< 完了したベイクの照度と検査結果。
    double m_seconds = 0.0; ///< ワーカーがベイクにかけた実時間 [s]。
    std::jthread m_worker; ///< 最初に停止・合流してから、参照先のスナップショットを破棄する。

    asset::LightmapBakeInput Input() const
    {
        return {m_vertices, m_indices, m_lights, m_occluders, m_resolution, m_padding};
    }
};

const char* StatusName(asset::LightmapBakeStatus status)
{
    switch (status) {
    case asset::LightmapBakeStatus::COMPLETE:
        return "complete";
    case asset::LightmapBakeStatus::INVALID_INPUT:
        return "invalidInput";
    case asset::LightmapBakeStatus::INVALID_UV2:
        return "invalidUv2";
    case asset::LightmapBakeStatus::OVERLAPPING_UV2:
        return "overlappingUv2";
    case asset::LightmapBakeStatus::INSUFFICIENT_PADDING:
        return "insufficientPadding";
    case asset::LightmapBakeStatus::CANCELLED:
        return "cancelled";
    }
    return "invalidInput";
}

bool CaptureNodes(scene::Scene& scene, const OpData* nodes, LightmapJob& job, bool lights)
{
    if (!nodes || !nodes->IsArray()) {
        return false;
    }
    std::unordered_set<std::string> visited;
    auto& ids = lights ? job.m_lightIds : job.m_occluderIds;
    for (const auto& entry : nodes->AsArray()) {
        if (!entry.IsString() || !visited.insert(entry.AsString()).second) {
            return false;
        }
        auto* node = scene.FindByGuid(entry.AsString());
        if (!node) {
            return false;
        }
        if (lights) {
            asset::LightmapLight light{};
            if (!scene::CaptureLightmapLight(*node, light)) {
                return false;
            }
            job.m_lights.push_back(light);
        } else if (!scene::AppendLightmapOccluder(*node, job.m_occluders)) {
            return false;
        }
        ids.push_back(node->instanceId);
    }
    return true;
}

OpResult StartBake(OpContext& context, const OpArgs& args, std::unique_ptr<LightmapJob>& active)
{
    if (active && !active->m_ready.load(std::memory_order_acquire)) {
        return OpResult::Err("LIGHTMAP_BUSY", "Finish or cancel the bake in progress.");
    }
    auto& editor = context.ctx;
    auto& scene = *editor.activeScene;
    const auto receiverId = args.GetString("receiver");
    auto* receiver = receiverId.empty() ? editor.GetSelectedGO() : scene.FindByGuid(receiverId);
    if (!receiver) {
        return OpResult::Err("BAD_RECEIVER", "Specify the static mesh that receives light.");
    }

    // スレッドに渡すのは値だけにし、実行中の Scene とアセット再読込から切り離す。
    scene::FlushWorldTransforms(scene);
    auto job = std::make_unique<LightmapJob>();
    if (!scene::CaptureLightmapReceiver(*receiver, job->m_vertices, job->m_indices)) {
        return OpResult::Err("MISSING_UV2", "A valid static MeshRenderer and UV2 are required.");
    }
    if (!CaptureNodes(scene, args.GetData("lights"), *job, true) || job->m_lights.empty()) {
        return OpResult::Err("BAD_LIGHTS", "Specify the UUIDs of fixed Point / Spot lights without duplicates.");
    }
    if (const auto* blockers = args.GetData("occluders"); blockers && !CaptureNodes(scene, blockers, *job, false)) {
        return OpResult::Err("BAD_OCCLUDERS", "A static mesh with Cast Shadows and Bake Static Shadow enabled is required.");
    }
    job->m_projectRoot = editor.projectRoot;
    job->m_sceneGeneration = scene.GetRenderSceneGeneration();
    job->m_receiverId = receiver->instanceId;
    job->m_resolution = static_cast<uint32_t>(args.GetInt("resolution", 256));
    job->m_padding = static_cast<uint32_t>(args.GetInt("padding", 4));
    job->m_worker = std::jthread([worker = job.get()](std::stop_token stop) {
        const auto start = std::chrono::steady_clock::now();
        worker->m_result = asset::BakeDirectLightmap(worker->Input(), [&](float progress) {
            worker->m_progress.store(progress, std::memory_order_relaxed);
            return !stop.stop_requested();
        });
        worker->m_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        worker->m_ready.store(true, std::memory_order_release);
    });
    active = std::move(job);
    return OpResult::Ok();
}

toml::array Float3(math::Vector3 value)
{
    return toml::array{value.x, value.y, value.z};
}

OpResult SaveBake(OpContext& context, const OpArgs& args, const LightmapJob* job)
{
    if (!job || !job->m_ready.load(std::memory_order_acquire)
        || job->m_result.status != asset::LightmapBakeStatus::COMPLETE) {
        return OpResult::Err("LIGHTMAP_NOT_READY", "There is no bake result to save.");
    }
    auto& editor = context.ctx;
    if (editor.projectRoot != job->m_projectRoot || editor.activeScene->GetRenderSceneGeneration() != job->m_sceneGeneration) {
        return OpResult::Err("SCENE_CHANGED", "The scene in which the bake was run is not open.");
    }
    const auto name = args.GetString("name");
    const bool validName = !name.empty() && name.size() <= 64 && name.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
    if (!validName) {
        return OpResult::Err("BAD_NAME", "Use only alphanumeric characters, hyphens and underscores in the name.");
    }

    // 公開済みのアトラスを上書きせず、DDS と GUID がそろってから対応表を保存する。
    const auto project = util::path_util::FromUtf8(editor.projectRoot);
    std::error_code error;
    const auto assetRoot = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(project), error);
    if (error) {
        return OpResult::Err("BAD_PATH", "Could not resolve Assets.");
    }
    const auto directory = std::filesystem::weakly_canonical(assetRoot / "Lightmaps", error);
    if (error || directory != assetRoot / "Lightmaps") {
        return OpResult::Err("BAD_PATH", "Could not resolve Assets/Lightmaps.");
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
        return OpResult::Err("BAD_PATH", "Could not create Assets/Lightmaps.");
    }
    const std::string basename = name + "-" + asset::AssetDatabase::GenerateGuid();
    const auto dds = directory / (basename + ".dds");
    const auto ddsPath = util::path_util::ToUtf8(dds);
    asset::LightmapAtlasLayout layout;
    if (!asset::SaveLightmapAtlas(job->Input(), job->m_result, ddsPath, layout)) {
        return OpResult::Err("DDS_FAILED", "Failed to save the HDR atlas.");
    }
    const auto guid = asset::AssetDatabase::GuidFromPath(ddsPath);
    if (guid.empty()) {
        return OpResult::Err("META_FAILED", "Could not save the GUID of the HDR atlas.");
    }
    const std::string atlasRef = "guid:" + guid + "|Assets/Lightmaps/" + basename + ".dds";
    toml::array lights;
    for (uint32_t tile = 0; tile < job->m_lights.size(); ++tile) {
        const auto& light = job->m_lights[tile];
        lights.push_back(toml::table{
            {"node", job->m_lightIds[tile]}, {"tile", tile}, {"spot", light.spot},
            {"signature", scene::LightmapLightSignature(light)},
            {"position", Float3(light.position)}, {"direction", Float3(light.direction)}, {"color", Float3(light.color)},
            {"intensity", light.intensity}, {"range", light.range}, {"innerCos", light.innerCos},
            {"outerCos", light.outerCos}, {"shadowStrength", light.shadowStrength}});
    }
    toml::array occluders;
    for (const auto& id : job->m_occluderIds) {
        occluders.push_back(id);
    }
    const toml::table description{
        {"version", 1}, {"atlas", atlasRef}, {"receiver", job->m_receiverId},
        {"receiverSignature", scene::LightmapReceiverSignature(job->m_vertices, job->m_indices)},
        {"occluderSignature", scene::LightmapOccluderSignature(job->m_occluders)},
        {"resolution", job->m_resolution}, {"padding", job->m_padding}, {"columns", layout.columns},
        {"rows", layout.rows}, {"mipCount", layout.mipCount}, {"textureBytes", static_cast<int64_t>(layout.gpuBytes)},
        {"texelsPerMeter", job->m_result.texelsPerMeter}, {"bakeSeconds", job->m_seconds},
        {"lights", std::move(lights)}, {"occluders", std::move(occluders)}};
    std::ostringstream text;
    text << description;
    const auto descriptionPath = util::path_util::ToUtf8(directory / (basename + ".lightmap.toml"));
    if (!util::file_io::WriteTextAtomic(descriptionPath, text.str())) {
        return OpResult::Err("MANIFEST_FAILED", "Could not save the light-to-atlas mapping table.");
    }
    const auto manifestGuid = asset::AssetDatabase::GuidFromPath(descriptionPath);
    if (manifestGuid.empty()) {
        return OpResult::Err("META_FAILED", "Could not save the GUID of the mapping table.");
    }
    editor.requests.Post(request::RevealAsset{ ddsPath, true });
    OpData result = OpData::MakeObject();
    result.Set("atlas", OpData(atlasRef));
    result.Set("description", OpData(descriptionPath));
    result.Set("manifest", OpData("guid:" + manifestGuid + "|Assets/Lightmaps/" + basename + ".lightmap.toml"));
    result.Set("columns", OpData(layout.columns));
    result.Set("rows", OpData(layout.rows));
    result.Set("mipCount", OpData(layout.mipCount));
    result.Set("textureBytes", OpData(static_cast<int64_t>(layout.gpuBytes)));
    return OpResult::Data(std::move(result));
}

} // namespace

void RegisterLightmapBakeOperators(OperatorRegistry& registry)
{
    // 操作登録簿がジョブを所有する。Editor 終了時は jthread が中止要求と合流を行う。
    auto active = std::make_shared<std::unique_ptr<LightmapJob>>();
    const auto canEdit = [](const OpContext& context, const OpArgs&) {
        return context.ctx.activeScene && (!context.ctx.playMode || context.ctx.playMode->IsInEditor());
    };
    EditorOperator bake;
    bake.id = "asset.lightmap.bake";
    bake.label = "Bake Direct Lightmap";
    bake.category = "Assets";
    bake.desc = "Bakes the linear HDR incident irradiance of the given Point / Spot lights into the UV2 of the static mesh.";
    bake.kind = OpKind::Action;
    bake.params = {
        {"receiver", OpParamType::NodeId, "Defaults to the selected static mesh", false},
        {"lights", OpParamType::Data, "Array of UUIDs of Point / Spot nodes"},
        {"occluders", OpParamType::Data, "Array of UUIDs of explicit static occluders", false},
        {"resolution", OpParamType::Int, "Tile resolution. A power of two from 16 to 2048", false, 256},
        {"padding", OpParamType::Int, "UV island padding. 0 to 16 texels", false, 4}};
    bake.poll = canEdit;
    bake.exec = [active](OpContext& context, const OpArgs& args) { return StartBake(context, args, *active); };
    registry.Register(std::move(bake));

    EditorOperator status;
    status.id = "asset.lightmap.status";
    status.label = "Direct Lightmap Status";
    status.category = "Assets";
    status.desc = "Shows the progress, the UV2 inspection result, the used texel count, the density and the bake time.";
    status.kind = OpKind::Query;
    status.exec = [active](OpContext&, const OpArgs&) {
        OpData result = OpData::MakeObject();
        const auto* job = active->get();
        if (!job) {
            result.Set("status", OpData("idle"));
        } else {
            const bool ready = job->m_ready.load(std::memory_order_acquire);
            result.Set("status", OpData(ready ? StatusName(job->m_result.status) : "baking"));
            result.Set("progress", OpData(job->m_progress.load(std::memory_order_relaxed)));
            result.Set("resolution", OpData(job->m_resolution));
            result.Set("padding", OpData(job->m_padding));
            if (ready) {
                result.Set("coveredTexels", OpData(job->m_result.coveredTexels));
                result.Set("texelsPerMeter", OpData(job->m_result.texelsPerMeter));
                result.Set("seconds", OpData(job->m_seconds));
            }
        }
        return OpResult::Data(std::move(result));
    };
    registry.Register(std::move(status));

    EditorOperator cancel;
    cancel.id = "asset.lightmap.cancel";
    cancel.label = "Cancel Direct Lightmap Bake";
    cancel.category = "Assets";
    cancel.desc = "Cancels the irradiance bake in progress.";
    cancel.kind = OpKind::Action;
    cancel.exec = [active](OpContext&, const OpArgs&) {
        if (*active && !(*active)->m_ready.load(std::memory_order_acquire)) {
            (*active)->m_worker.request_stop();
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(cancel));

    EditorOperator save;
    save.id = "asset.lightmap.save";
    save.label = "Save Direct Lightmap Atlas";
    save.category = "Assets";
    save.desc = "Saves the finished irradiance atlas and the light mapping table to Assets/Lightmaps.";
    save.kind = OpKind::Action;
    save.params = {{"name", OpParamType::String, "Name of the output asset"}};
    save.poll = canEdit;
    save.exec = [active](OpContext& context, const OpArgs& args) { return SaveBake(context, args, active->get()); };
    registry.Register(std::move(save));
}

} // namespace fbzz::editor
