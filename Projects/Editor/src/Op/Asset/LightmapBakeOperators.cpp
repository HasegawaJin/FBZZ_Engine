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

/// @brief ライトマップ 1 回分のベイク作業。入力のスナップショットと、ワーカーが書く結果を 1 つにまとめる。
/// @note スレッド: メインスレッド (Operator) が入力を書き終えてから jthread を起動する。起動後、入力 (m_vertices〜m_padding) はワーカーが読むだけで、メインは書かない。
/// @note 結果 (m_result・m_seconds) を書くのはワーカーだけで、m_ready が true になるまでメインは読まない。進捗 (m_progress) は atomic で公開する。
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
    /// @note 表示専用の進捗。ワーカーが書き、メインの status Operator が読む。メモリオーダー (書き込みが他スレッドからいつ見えるかの約束) は relaxed: 他のデータを公開しないので順序の保証は要らない。
    std::atomic<float> m_progress = 0.0f; ///< ワーカースレッドが公開する全体進捗 [0,1]。
    /// @note 「結果が確定した」の印。ワーカーが m_result と m_seconds を書いてから release で true にし、メインは acquire で読む。
    /// @note acquire で true と見えた時点で、ワーカーがそれ以前に書いた全て (m_result など) がメインから見える。この順序が無いと、書きかけの結果を読むデータ競合 (2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込み) になる。
    std::atomic<bool> m_ready = false; ///< ワーカーが結果と時間を確定した場合に true。
    /// @note ワーカーだけが書く。m_ready が true になるまで、メインは読まない (読むと書きかけになる)。
    asset::LightmapBakeResult m_result; ///< 完了したベイクの照度と検査結果。
    double m_seconds = 0.0; ///< ワーカーがベイクにかけた実時間 [s]。
    /// @note jthread は破棄時に request_stop してから join する。メンバーの最後に置いているので、LightmapJob の破棄では最初にワーカーが止まり、その後で他のメンバー (ワーカーが参照する入力) が壊れる。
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
    // StartBake: メインスレッドで動く Operator。シーンから値をコピーして LightmapJob を作り、ベイク用の jthread を起動する。
    // ワーカーと共有するのは、作ったジョブ 1 つ (m_progress・m_ready・m_result) だけで、Scene やアセットへの参照は渡さない。
    // 同時に走るベイクは 1 つだけ。前のベイクが終わっていなければ LIGHTMAP_BUSY で断る。
    // 前のワーカーが動いている間は、新しいジョブで置き換えない (置き換えると、走っているワーカーの jthread を join して待つことになり UI が止まる)。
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
    // ここまでで入力のコピーが揃った。以降、この入力はワーカーが読むだけにする。
    // シーンの世代番号は、保存時に「ベイク中にシーンが切り替わっていないか」を確かめるために控える。
    job->m_projectRoot = editor.projectRoot;
    job->m_sceneGeneration = scene.GetRenderSceneGeneration();
    job->m_receiverId = receiver->instanceId;
    job->m_resolution = static_cast<uint32_t>(args.GetInt("resolution", 256));
    job->m_padding = static_cast<uint32_t>(args.GetInt("padding", 4));
    // ワーカーを起動する。jthread の構築は、それ以前のメインの書き込み (入力のコピー) をワーカーから見えるようにする同期点になる。
    // worker (生ポインタ) の寿命: ジョブは active (unique_ptr) が所有し、jthread が最後のメンバーとして先に join されるので、ワーカーが動いている間ジョブは破棄されない。
    // stop_token は中断の合図で、メインの Cancel が request_stop() するとワーカーに伝わる。
    job->m_worker = std::jthread([worker = job.get()](std::stop_token stop) {
        const auto start = std::chrono::steady_clock::now();
        // ベイク本体 (重い計算) はワーカーで走る。進捗コールバックはワーカーから呼ばれ、進捗を atomic に書き、戻り値の false で計算を中断させる (stop_requested なら中断)。
        worker->m_result = asset::BakeDirectLightmap(worker->Input(), [&](float progress) {
            // 進捗は表示用なので relaxed で書く。
            worker->m_progress.store(progress, std::memory_order_relaxed);
            return !stop.stop_requested();
        });
        worker->m_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        // 結果と時間を書き終えたので、最後に release で ready を立てる。これより後でワーカーが共有データを書くことは無い。
        worker->m_ready.store(true, std::memory_order_release);
    });
    // ジョブの所有権を active へ移す。以前のジョブがあれば、ここで破棄される (終わっていることは確認済みなので join はすぐ戻る)。
    active = std::move(job);
    return OpResult::Ok();
}

toml::array Float3(math::Vector3 value)
{
    return toml::array{value.x, value.y, value.z};
}

OpResult SaveBake(OpContext& context, const OpArgs& args, const LightmapJob* job)
{
    // SaveBake: メインスレッドで動く Operator。完了したベイクの結果を DDS と対応表として保存する。
    // ワーカーは既に終わっているので、結果の読み出しにロックは要らない (ready が acquire で確認できた場合だけ読む)。
    // acquire で ready を確認してから m_result を読む。ready が立っていなければ、ワーカーがまだ書いている最中なので、読まずに断る。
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
    // RegisterLightmapBakeOperators: ベイク・状態・中断・保存の 4 つの Operator を登録する。4 つとも、メインスレッドで動く。
    // 4 つが共有する active (shared_ptr<unique_ptr<LightmapJob>>) はメインスレッドだけが触る。ワーカーとの間は LightmapJob 内の atomic だけで結ぶ。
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
            // ready が true のときだけ m_result と m_seconds を読む。false (ベイク中) の間はワーカーが書いているので、触らない。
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
            // 中断を依頼するだけで、ここでは待たない (ワーカーは次の進捗コールバックで stop_requested に気づいて抜ける)。
            // ready が立つのは中断完了後 (CANCELLED の結果が確定したとき)。次のベイクはそのとき受け付ける。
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
