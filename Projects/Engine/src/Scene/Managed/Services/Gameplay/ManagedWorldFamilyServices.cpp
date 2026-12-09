/// @file    ManagedWorldFamilyServices.cpp
/// @brief   Terrain/Water/VFX/Sequence の実行境界で packet と権限を検証し、実 row/proxy へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedWorldFamilyServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptSequenceProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptVFXProxy.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptTerrainProxy.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptWaterProxy.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Animation/Sequences/SequenceAsset.hpp>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
namespace fbzz::scene::managed_detail {
namespace {
bool Flag(int64_t value)
{
    return value == 0 || value == 1;
}
bool ParseIndex(const std::string& text, int& value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
bool MaterialPath(const std::string& reference, std::string& path)
{
    if (reference.empty()) {
        path.clear();
        return true;
    }
    if (reference.rfind("guid:", 0) != 0) {
        return false;
    }
    path = asset::AssetDatabase::PathFromGuid(reference.substr(5));
    if (path.empty()) {
        return false;
    }
    return asset::AssetManager::Get<asset::MaterialAsset>(asset::AssetManager::Load<asset::MaterialAsset>(path)) != nullptr;
}
bool DoubleText(double value, std::vector<std::string>& output)
{
    if (!std::isfinite(value)) {
        return false;
    }
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (result.ec != std::errc{}) {
        return false;
    }
    output.emplace_back(buffer, result.ptr);
    return true;
}
/// @brief Terrain・Water・VFX の selector が契約の表に宣言され、読み取りの区別と実行条件が合っているかを検査する。
/// @param[in] request 検査する要求。op と index を見る。
/// @param[in] read 要求の flags が読み取りを示すなら true。
/// @param[in] fixedUpdate 固定更新の中の呼び出しなら true。
/// @return 宣言が無い・読み取りの区別が違う場合は INVALID_ARGUMENT、実行条件を満たさない場合は INVALID_SCOPE、通れば OK。
ManagedBridgeStatus CheckTerrainWaterVfxSelector(const ManagedBridgeRequest& request, bool read, bool fixedUpdate)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
ManagedBridgeStatus RunWorldFamilyServices(Scene& scene, Script& view, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result, bool fixedUpdate)
{
    if (request.flags > 1 || !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    ManagedServiceResult output;
    const auto grid = std::bit_cast<uint64_t>(integer);
    // Terrain の selector は integer に格子座標を詰める。下位 32 ビットが X、上位 32 ビットが Z。
    const int gridX = std::bit_cast<int32_t>(static_cast<uint32_t>(grid));
    const int gridZ = std::bit_cast<int32_t>(static_cast<uint32_t>(grid >> 32));
    switch (request.op) {
    // Terrain: 高さ・法線・層・穴の読み書き。格子座標は integer に詰める (gridX・gridZ)。書き込みの実行条件は契約の属性表が決める。
    case ManagedBridgeOp::SERVICE_TERRAIN: {
        auto* terrain = target.GetComponent<TerrainComponent>();
        if (!terrain || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::TERRAIN))) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedBridgeStatus selectorStatus = CheckTerrainWaterVfxSelector(request, read, fixedUpdate);
        if (selectorStatus != ManagedBridgeStatus::OK) {
            return selectorStatus;
        }
        const auto selector = static_cast<TerrainSelector>(request.index);
        switch (selector) {
        // 読み取り: 有効状態・格子の大きさ・最大の高さ・層数。
        case TerrainSelector::GET_ENABLED:
        case TerrainSelector::GET_COLUMNS:
        case TerrainSelector::GET_ROWS:
        case TerrainSelector::GET_CELL_SIZE:
        case TerrainSelector::GET_MAX_HEIGHT:
        case TerrainSelector::GET_LAYER_COUNT:
            if (integer || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            case TerrainSelector::GET_ENABLED:
                output.integer = terrain->enabled;
                break;
            case TerrainSelector::GET_COLUMNS:
                output.integer = terrain->columns;
                break;
            case TerrainSelector::GET_ROWS:
                output.integer = terrain->rows;
                break;
            case TerrainSelector::GET_CELL_SIZE:
                output.values = {terrain->cellSize};
                break;
            case TerrainSelector::GET_MAX_HEIGHT:
                output.values = {terrain->maxHeight};
                break;
            default:
                output.integer = terrain->LayerCount();
                break;
            }
            break;
        // 書き込み: 有効状態。
        case TerrainSelector::SET_ENABLED:
            if (!Flag(integer) || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            terrain->enabled = integer != 0;
            break;
        // 高さと法線の標本化。ローカルとワールド、床と天井を扱う。
        case TerrainSelector::GET_HEIGHT_LOCAL:
        case TerrainSelector::GET_NORMAL_LOCAL:
        case TerrainSelector::TRY_SAMPLE_WORLD: {
            if (integer || values.size() != 2 || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == TerrainSelector::TRY_SAMPLE_WORLD) {
                math::Vector3 position, normal;
                output.integer = ScriptProxyFor<ScriptTerrainProxy>(view).TryGetSurfaceWorld(values[0], values[1], position, normal);
                if (output.integer) {
                    output.values = {position.x, position.y, position.z, normal.x, normal.y, normal.z};
                }
                break;
            }
            if (terrain->columns < 2 || terrain->rows < 2 || (!terrain->heightData.empty() && terrain->heightData.size() != terrain->VertexCount())
                || !std::isfinite(terrain->cellSize) || terrain->cellSize <= 0 || !std::isfinite(terrain->maxHeight)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == TerrainSelector::GET_HEIGHT_LOCAL) {
                output.values = {terrain->GetHeightAt(values[0], values[1])};
            } else {
                const auto normal = terrain->GetNormalAt((std::clamp)(values[0], 0.0f, (terrain->columns - 1) * terrain->cellSize),
                    (std::clamp)(values[1], 0.0f, (terrain->rows - 1) * terrain->cellSize));
                output.values = {normal.x, normal.y, normal.z};
            }
            break;
        }
        case TerrainSelector::TRY_SAMPLE_FLOOR_WORLD:
        case TerrainSelector::TRY_SAMPLE_CEILING_WORLD: {
            if (integer || values.size() != 4 || !text.empty() || values[3] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            math::Vector3 position, normal;
            const math::Vector3 reference{values[0], values[1], values[2]};
            output.integer = selector == TerrainSelector::TRY_SAMPLE_FLOOR_WORLD
                ? ScriptProxyFor<ScriptTerrainProxy>(view).TryGetFloorWorld(reference, values[3], position, normal)
                : ScriptProxyFor<ScriptTerrainProxy>(view).TryGetCeilingWorld(reference, values[3], position, normal);
            if (output.integer) {
                output.values = {position.x, position.y, position.z, normal.x, normal.y, normal.z};
            }
            break;
        }
        // 格子単位の高さ・層の重み・穴・層のマテリアルの読み書き。
        case TerrainSelector::SET_HEIGHT_AT_GRID:
            if (values.size() != 1 || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = terrain->SetHeightAtGrid(gridX, gridZ, values[0]);
            break;
        case TerrainSelector::GET_LAYER_WEIGHT_AT_GRID:
        case TerrainSelector::PAINT_LAYER_AT_GRID: {
            int layer = 0;
            const bool painting = selector == TerrainSelector::PAINT_LAYER_AT_GRID;
            if (text.size() != 1 || !ParseIndex(text[0], layer) || values.size() != (painting ? 1U : 0U)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (painting) {
                if (values[0] < 0 || values[0] > 1) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = terrain->PaintLayerAtGrid(gridX, gridZ, layer, values[0]);
            } else {
                output.values = {terrain->GetLayerWeightAtGrid(gridX, gridZ, layer)};
            }
            break;
        }
        case TerrainSelector::IS_HOLE_CELL:
            if (!values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = terrain->IsHoleCell(gridX, gridZ);
            break;
        case TerrainSelector::SET_HOLE_CELL: {
            if (values.size() != 1 || (values[0] != 0 && values[0] != 1) || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const bool old = terrain->IsHoleCell(gridX, gridZ);
            output.integer = terrain->SetHoleCell(gridX, gridZ, values[0] != 0);
            if (output.integer && old != (values[0] != 0)) {
                terrain->RequestHoleRebuild();
            }
            break;
        }
        case TerrainSelector::SET_LAYER_MATERIAL: {
            if (!values.empty() || text.size() != 1 || integer < 0 || integer > std::numeric_limits<int>::max()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            std::string path;
            if (!MaterialPath(text[0], path)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = terrain->SetLayerMaterial(static_cast<int>(integer), path);
            break;
        }
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // Water: 波・浮力・流れの読み書きと、水面の波紋・飛沫・接触演出。波紋・飛沫・接触演出は契約の属性表で Play 中だけ。
    case ManagedBridgeOp::SERVICE_WATER: {
        auto* water = target.GetComponent<WaterComponent>();
        if (!water || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::WATER))) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (related || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedBridgeStatus selectorStatus = CheckTerrainWaterVfxSelector(request, read, fixedUpdate);
        if (selectorStatus != ManagedBridgeStatus::OK) {
            return selectorStatus;
        }
        const auto selector = static_cast<WaterSelector>(request.index);
        switch (selector) {
        // 読み取り: 有効状態・波の振幅・Gerstner 波・浮力・流れ。
        case WaterSelector::GET_ENABLED:
        case WaterSelector::GET_WAVE_AMPLITUDE_SCALE:
        case WaterSelector::GET_GERSTNER_ENABLED:
        case WaterSelector::GET_BUOYANCY_ENABLED:
        case WaterSelector::GET_CURRENT:
            if (integer || !values.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            case WaterSelector::GET_ENABLED:
                output.integer = water->enabled;
                break;
            case WaterSelector::GET_WAVE_AMPLITUDE_SCALE:
                output.values = {water->waveAmplitudeScale};
                break;
            case WaterSelector::GET_GERSTNER_ENABLED:
                output.integer = water->enableGerstnerWaves;
                break;
            case WaterSelector::GET_BUOYANCY_ENABLED:
                output.integer = water->buoyancyEnabled;
                break;
            default:
                output.values = {water->current.x, water->current.y};
                break;
            }
            break;
        // 書き込み: 有効状態・Gerstner 波・浮力・波の振幅。
        case WaterSelector::SET_ENABLED:
        case WaterSelector::SET_GERSTNER_ENABLED:
        case WaterSelector::SET_BUOYANCY_ENABLED:
            if (!Flag(integer) || !values.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == WaterSelector::SET_ENABLED) {
                water->enabled = integer != 0;
            } else if (selector == WaterSelector::SET_GERSTNER_ENABLED) {
                water->enableGerstnerWaves = integer != 0;
            } else {
                water->buoyancyEnabled = integer != 0;
            }
            break;
        case WaterSelector::SET_WAVE_AMPLITUDE_SCALE:
            if (integer || values.size() != 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptWaterProxy>(view).SetWaveAmplitudeScale(values[0]);
            break;
        // 水面の高さと変位の問い合わせ。
        case WaterSelector::GET_SURFACE_HEIGHT_WORLD:
        case WaterSelector::GET_SURFACE_DISPLACEMENT_LOCAL:
            if (integer || values.size() != 3) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.values = {selector == WaterSelector::GET_SURFACE_HEIGHT_WORLD
                ? ScriptProxyFor<ScriptWaterProxy>(view).GetSurfaceHeightWorld(values[0], values[1], values[2])
                : ScriptProxyFor<ScriptWaterProxy>(view).GetSurfaceHeightLocal(values[0], values[1], values[2])};
            break;
        // 波紋・水しぶき・相互作用の発生。
        case WaterSelector::ADD_RIPPLE:
        case WaterSelector::SPLASH:
            if (integer || values.size() != 4 || values[3] < 0 || values[3] > 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == WaterSelector::ADD_RIPPLE) {
                ScriptProxyFor<ScriptWaterProxy>(view).AddRipple({values[0], values[1], values[2]}, values[3]);
                static_cast<void>(QueueWaterSurfaceInteraction(scene, target.GetID(), {values[0], values[1], values[2]}, values[3]));
            } else {
                ScriptProxyFor<ScriptWaterProxy>(view).Splash({values[0], values[1], values[2]}, values[3]);
            }
            break;
        case WaterSelector::EMIT_INTERACTION: {
            // integer は接触演出の種類。values は位置 3・速度 3・半径・強度・寿命。
            // 種類と引数の個数が正しい場合だけ、末尾の半径・強度・寿命を読む。
            if (integer < 0 || integer > static_cast<int64_t>(WaterInteractionKind::SEDIMENT) || values.size() != 9) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const float radius = values[6];
            const float strength = values[7];
            const float lifetime = values[8];
            if (radius <= 0 || radius > 32 || strength <= 0 || strength > 1 || lifetime <= 0 || lifetime > 60) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }

            const WaterInteractionImpulse impulse{static_cast<WaterInteractionKind>(integer),
                {values[0], values[1], values[2]}, {values[3], values[4], values[5]}, radius, strength, lifetime};
            output.integer = QueueWaterInteraction(scene, target.GetID(), impulse);
            break;
        }
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // VFX: 速度・再生状態の読み書きと、再生・一時停止・再開・停止・トリガー。再生の操作は契約の属性表で Play 中だけ。
    case ManagedBridgeOp::SERVICE_VFX: {
        auto* vfx = target.GetComponent<VFXComponent>();
        if (!vfx || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::VFX))) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedBridgeStatus selectorStatus = CheckTerrainWaterVfxSelector(request, read, fixedUpdate);
        if (selectorStatus != ManagedBridgeStatus::OK) {
            return selectorStatus;
        }
        const auto selector = static_cast<VFXSelector>(request.index);
        switch (selector) {
        // 読み取り: 有効状態・速度・再生状態・時間・長さ。
        case VFXSelector::GET_ENABLED:
        case VFXSelector::GET_SPEED:
        case VFXSelector::GET_IS_PLAYING:
        case VFXSelector::GET_TIME:
        case VFXSelector::GET_DURATION:
            if (integer || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            case VFXSelector::GET_ENABLED:
                output.integer = vfx->enabled;
                break;
            case VFXSelector::GET_SPEED:
                output.values = {vfx->speed};
                break;
            case VFXSelector::GET_IS_PLAYING:
                output.integer = vfx->playing;
                break;
            case VFXSelector::GET_TIME:
                output.values = {vfx->time};
                break;
            default:
                output.values = {vfx->duration > 0 ? vfx->duration : vfx->resolvedDuration};
                break;
            }
            break;
        // 書き込み: 有効化と速度。
        case VFXSelector::SET_ENABLED:
            if (!Flag(integer) || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            vfx->enabled = integer != 0;
            break;
        case VFXSelector::SET_SPEED:
            if (integer || values.size() != 1 || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptVFXProxy>(view).SetSpeed(values[0]);
            break;
        // 再生・一時停止・再開・停止・トリガー。
        case VFXSelector::PLAY:
            if (!Flag(integer) || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptVFXProxy>(view).Play(integer != 0);
            break;
        case VFXSelector::PAUSE:
        case VFXSelector::RESUME:
        case VFXSelector::STOP:
            if (integer || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == VFXSelector::PAUSE) {
                vfx->Pause();
            } else if (selector == VFXSelector::RESUME) {
                vfx->Resume();
            } else {
                vfx->Stop();
            }
            break;
        case VFXSelector::TRIGGER:
            if (integer || !values.empty() || text.size() != 1 || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            vfx->Trigger(text[0]);
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_SEQUENCE: {
        auto* sequence = target.GetComponent<SequencePlayerComponent>();
        if (!sequence || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::SEQUENCE))) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        // 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
        const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
        const auto selector = static_cast<SequencePlayerSelector>(request.index);
        if (!info || (related && selector != SequencePlayerSelector::BIND) || read != (info->access == ManagedSelectorAccess::READ)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        // PLAY・STOP・PAUSE・RESUME・SEEK だけが Play 中に限られる。この条件は属性表から引く。
        if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        switch (selector) {
        // 読み取り: 有効状態・速度・再生状態・位置・長さ。
        case SequencePlayerSelector::GET_ENABLED:
        case SequencePlayerSelector::GET_SPEED:
        case SequencePlayerSelector::GET_IS_PLAYING:
        case SequencePlayerSelector::GET_IS_PAUSED:
        case SequencePlayerSelector::GET_TIME:
        case SequencePlayerSelector::GET_DURATION:
            if (integer || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SequencePlayerSelector::GET_ENABLED) {
                output.integer = sequence->enabled;
            }
            if (selector == SequencePlayerSelector::GET_SPEED) {
                output.values = {sequence->speed};
            }
            if (selector == SequencePlayerSelector::GET_IS_PLAYING) {
                output.integer = sequence->playing;
            }
            if (selector == SequencePlayerSelector::GET_IS_PAUSED) {
                output.integer = sequence->paused;
            }
            if (selector == SequencePlayerSelector::GET_TIME && !DoubleText(sequence->time, output.text)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SequencePlayerSelector::GET_DURATION) {
                const auto* source = sequence->authoringSequence.get();
                if (!source && !sequence->sequencePath.empty()) {
                    // queryはasset import/pinを開始しない。SequenceSystemまたは明示loaderが取得済みの値だけを読む。
                    const auto& store = asset::AssetStore<asset::SequenceAsset>::Get();
                    const auto found = store.cache.find(asset::AssetManager::CanonicalKey(sequence->sequencePath));
                    source = found == store.cache.end() ? nullptr : asset::AssetManager::Get<asset::SequenceAsset>(found->second);
                    if (!source) {
                        return ManagedBridgeStatus::NOT_FOUND;
                    }
                }
                if (!DoubleText(source ? source->GetDurationSeconds() : 0, output.text)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
            }
            break;
        // 書き込み: 有効状態と速度。
        case SequencePlayerSelector::SET_ENABLED:
            if (!Flag(integer) || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            sequence->enabled = integer != 0;
            break;
        case SequencePlayerSelector::SET_SPEED:
            if (integer || values.size() != 1 || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            sequence->speed = values[0];
            break;
        // 再生・停止・一時停止・再開と、バインドの消去。
        case SequencePlayerSelector::PLAY:
        case SequencePlayerSelector::STOP:
        case SequencePlayerSelector::PAUSE:
        case SequencePlayerSelector::RESUME:
        case SequencePlayerSelector::CLEAR_BINDINGS:
            if (integer || !values.empty() || !text.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SequencePlayerSelector::PLAY) {
                sequence->Play();
            }
            if (selector == SequencePlayerSelector::STOP) {
                sequence->Stop();
            }
            if (selector == SequencePlayerSelector::PAUSE) {
                sequence->Pause();
            }
            if (selector == SequencePlayerSelector::RESUME) {
                sequence->Resume();
            }
            if (selector == SequencePlayerSelector::CLEAR_BINDINGS) {
                sequence->bindings.clear();
            }
            break;
        // 再生位置の移動と、バインドの設定。
        case SequencePlayerSelector::SEEK: {
            if (integer || !values.empty() || text.size() != 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            double seconds = 0;
            const auto parsed = std::from_chars(text[0].data(), text[0].data() + text[0].size(), seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != text[0].data() + text[0].size() || !std::isfinite(seconds)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            sequence->SetTime(seconds);
            break;
        }
        case SequencePlayerSelector::BIND:
            if (integer || !values.empty() || text.size() != 1 || text[0].empty() || (related && related->GetScene() != &scene)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSequenceProxy>(view).Bind(text[0], related);
            break;
        }
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
