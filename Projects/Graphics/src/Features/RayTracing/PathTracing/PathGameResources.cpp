/// @file    PathGameResources.cpp
/// @brief   Path の Game プロファイル (輸送・表面・履歴バッファと再構成データ) の資源準備と、内容キーの組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/RayTracing/Passes/RayPathTracePass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayGameReconstructionPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../RayGraphDeclarations.hpp"
#include <algorithm>
#include <bit>
#include <limits>

#include "PathTracingInternal.hpp"

namespace fbzz::renderer::path_tracing_detail {

namespace {

template<class T>
void AppendGameWords(std::vector<uint32_t>& key, const T& value)
{
    const auto words = std::bit_cast<std::array<uint32_t, sizeof(T) / sizeof(uint32_t)>>(value);
    key.insert(key.end(), words.begin(), words.end());
}

/// Game 用の輸送・表面・履歴バッファと定数バッファを、欠けているときだけ作り直す。
/// @param[in,out] resources 資源管理。
/// @param[in,out] game Game プロファイルのビュー別資源。
/// @param[in] count 画素数。
void EnsureGameStorage(ResourceManager& resources, RayGameViewResources& game, uint32_t count)
{
    if (!resources.Get(game.transport) || !resources.Get(game.surface)
        || !resources.Get(game.reconstructionHistory[0]) || !resources.Get(game.reconstructionHistory[1])) {
        resources.Release(game.transport);
        resources.Release(game.surface);
        for (const auto history : game.reconstructionHistory) {
            resources.Release(history);
        }
        game.transport = resources.Buffers().CreateRWStructured(nullptr, count, sizeof(RayGameTransportRecord));
        game.surface = resources.Buffers().CreateRWStructured(nullptr, count, sizeof(RayReconstructionSurface));
        for (auto& history : game.reconstructionHistory) {
            history = resources.Buffers().CreateRWStructured(nullptr, count, sizeof(RayReconstructionHistoryRecord));
        }
        game.historyValid = false;
        game.historyReadIndex = 0;
    }
    if (!resources.Get(game.traceConstants)) {
        game.traceConstants = resources.Buffers().CreateConstant(sizeof(RayGameTraceConstants));
    }
    if (!resources.Get(game.reconstructionConstants)) {
        game.reconstructionConstants = resources.Buffers().CreateConstant(sizeof(RayReconstructionConstants));
    }
}

/// Game の履歴を使い回せるかを決める内容キーのうち、シーン全体の部分 (光源・定数・発光体) を足す。
/// @param[in,out] content 内容キー。
/// @param[in] resources 資源管理。
/// @param[in] state Path のビュー別資源。
void AppendGameSceneKey(std::vector<uint32_t>& content, ResourceManager& resources, const RayPathViewResources& state)
{
    AppendGameWords(content, state.scene.sceneGeneration);
    AppendGameWords(content, resources.Shaders().Version());
    AppendGameWords(content, state.pathScene.lighting.environmentContentVersion);
    // カメラ姿勢・サンプル番号・reset は内容版でない。通常の移動は再投影へ渡す。
    AppendGameWords(content, state.constantsData.lightDirection);
    AppendGameWords(content, state.constantsData.lightRadiance);
    AppendGameWords(content, state.constantsData.environmentRadiance);
    AppendGameWords(content, state.constantsData.environmentMode);
    AppendGameWords(content, state.constantsData.environmentRotation);
    AppendGameWords(content, state.constantsData.environmentIntensity);
    AppendGameWords(content, state.constantsData.maxBounces);
    AppendGameWords(content, state.constantsData.rouletteStart);
    AppendGameWords(content, state.constantsData.samplerSeed);
    AppendGameWords(content, static_cast<uint32_t>(state.pathScene.emitters.size()));
    AppendGameWords(content, static_cast<uint32_t>(state.pathScene.deltaLights.size()));
    AppendGameWords(content, static_cast<uint32_t>(state.scene.instances.size()));
    for (const auto& emitter : state.pathScene.emitters) {
        AppendGameWords(content, emitter);
    }
    for (const auto& light : state.pathScene.deltaLights) {
        AppendGameWords(content, light);
    }
}

/// インスタンス 1 つ分の内容キーを足し、前フレームとの対応を表すモーションレコードを追加する。
/// @param[in,out] content 内容キー。
/// @param[in,out] motion モーションレコードの列。
/// @param[in] frame このフレームのシーン入力 (インスタンスの元の描画項目とオブジェクト) とフレーム番号。
/// @param[in] state Path のビュー別資源。
/// @param[in] instance 対象のインスタンス。
void AppendGameInstanceKey(std::vector<uint32_t>& content, std::vector<RayGameMotionRecord>& motion,
    const RenderPassInputs& frame, const RayPathViewResources& state, const RaySceneInstance& instance)
{
    const auto& game = state.game;
    const auto& item = frame.renderInputs->items[instance.sourceItem];
    const auto& object = frame.renderInputs->Objects()[item.Geometry().objectIndex];
    const auto& geometry = state.scene.geometries[instance.geometryIndex].key;
    AppendGameWords(content, instance.objectId.sceneGeneration);
    AppendGameWords(content, instance.objectId.index);
    AppendGameWords(content, instance.objectId.generation);
    AppendGameWords(content, geometry.vertices.id);
    AppendGameWords(content, geometry.vertices.gen);
    AppendGameWords(content, geometry.indices.id);
    AppendGameWords(content, geometry.indices.gen);
    if (!object.skinned) {
        AppendGameWords(content, geometry.vertexContentVersion);
    }
    AppendGameWords(content, geometry.indexContentVersion);
    AppendGameWords(content, geometry.vertexCount);
    AppendGameWords(content, geometry.indexCount);
    AppendGameWords(content, geometry.vertexStride);
    AppendGameWords(content, geometry.positionOffset);
    AppendGameWords(content, geometry.firstVertex);
    AppendGameWords(content, geometry.firstIndex);
    AppendGameWords(content, instance.sourceSubmesh);
    AppendGameWords(content, instance.materialSlot);
    AppendGameWords(content, MakeRaySurfaceRecord(instance.surface));
    for (const auto& binding : instance.surface.textures) {
        AppendGameWords(content, binding.texture.id);
        AppendGameWords(content, binding.texture.gen);
        AppendGameWords(content, binding.contentVersion);
    }
    RayGameMotionRecord record;
    record.currentWorldInverse = math::Matrix4::Inverse(object.world);
    record.previousWorld = instance.previousWorld;
    // previous palette は previous deformed positions の保証ではない。Skinned は時間履歴を拒否する。
    record.temporalValid = !object.skinned && game.historyValid && frame.frameStamp == game.lastFrameStamp + 1;
    motion.push_back(record);
}

/// 再構成用の定数 (前フレームのカメラ・解像度・履歴リセット) を埋める。
/// @param[in,out] game Game プロファイルのビュー別資源。
/// @param[in] core ビューの共通部分 (現在のカメラ・解像度)。
/// @param[in] reset 履歴を捨てるか。
/// @return 前フレームのカメラ基底を作れなければ false。
bool FillGameReconstructionData(RayGameViewResources& game, const ViewCore& core, bool reset)
{
    game.reconstructed = false;
    game.temporalSucceeded = false;
    game.traceData.frameSampleIndex = game.frameSampleIndex;
    game.reconstructionData = {};
    RayPathTraceConstants previous;
    if (!MakeRayPathCameraConstants(reset ? core.GetCamera() : game.previousCamera, previous)) {
        return false;
    }
    game.reconstructionData.previousCameraPosition = previous.cameraPosition;
    game.reconstructionData.previousCameraRight = previous.cameraRight;
    game.reconstructionData.previousCameraUp = previous.cameraUp;
    game.reconstructionData.previousCameraForward = previous.cameraForward;
    game.reconstructionData.previousOrthographic = previous.orthographic;
    game.reconstructionData.width = core.Layout().width;
    game.reconstructionData.height = core.Layout().height;
    game.reconstructionData.resetHistory = reset;
    return true;
}

/// Game の全バッファが、遅延ディスクリプターを確保できて読み書きできる状態かを返す。
bool IsGameReady(ResourceManager& resources, const RayGameViewResources& game, bool noMotion)
{
    const auto readWriteReady = [&](ResourceHandle<StructuredBufferTag> handle) {
        const auto* buffer = resources.Get(handle);
        return buffer && buffer->GetBindlessIndex() != INVALID_BINDLESS_INDEX
            && buffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
    };
    const auto* motionBuffer = resources.Get(game.motionInstances);
    return readWriteReady(game.transport) && readWriteReady(game.surface)
        && readWriteReady(game.reconstructionHistory[0]) && readWriteReady(game.reconstructionHistory[1])
        && resources.Get(game.traceConstants) && resources.Get(game.reconstructionConstants)
        && (noMotion || (motionBuffer && motionBuffer->GetBindlessIndex() != INVALID_BINDLESS_INDEX));
}

} // namespace


bool PrepareGameResources(const ViewCore& core, RenderViewResources& view, CommonRenderResources& shared)
{
    // Game プロファイルの再構成 (時間方向の履歴) に使う資源を揃え、履歴を使い回せるかを内容キーで決める。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.path;
    auto& game = state.game;
    game.prepared = false;
    auto& resources = core.Resources();
    const auto& frame = core.PassInputs();
    const uint32_t count = core.Layout().width * core.Layout().height;
    if (!resources.Get(rayShared.gameReconstructionShader)) {
        rayShared.gameReconstructionShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayGameReconstruction.cs.hlsl");
    }
    if (!resources.Get(rayShared.gameReconstructionShader) || !resources.Get(view.gbuffer)
        || !resources.Get(OwnedHandle(resources, &DeferredResources::gbufferShader))) {
        return false;
    }
    EnsureGameStorage(resources, game, count);
    std::vector<RayGameMotionRecord> motion;
    std::vector<uint32_t> content;
    AppendGameSceneKey(content, resources, state);
    for (const auto& instance : state.scene.instances) {
        AppendGameInstanceKey(content, motion, frame, state, instance);
    }
    const bool reset = !game.historyValid || content != game.contentKey
        || IsRayGameCameraCut(game.previousCamera, core.GetCamera())
        || (game.historyValid && frame.frameStamp != game.lastFrameStamp + 1);
    game.contentKey = std::move(content);
    if (!FillGameReconstructionData(game, core, reset)) {
        return false;
    }
    resources.Release(game.motionInstances);
    game.motionInstances = {};
    // 毎フレームの変換表は immutable UPLOAD。default buffer 作成時の同期 Flush を避ける。
    if (!motion.empty()) {
        game.motionInstances = resources.Buffers().CreateStructured(motion.data(),
            static_cast<uint32_t>(motion.size()), sizeof(RayGameMotionRecord));
    }
    // 遅延ディスクリプターを確保できたビューだけを Game で利用可能とする。
    game.prepared = IsGameReady(resources, game, motion.empty());
    return game.prepared;
}

} // namespace fbzz::renderer::path_tracing_detail
