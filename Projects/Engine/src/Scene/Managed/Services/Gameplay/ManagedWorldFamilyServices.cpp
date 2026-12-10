/// @file    ManagedWorldFamilyServices.cpp
/// @brief   Terrain/Water/VFX/Sequence の実行境界で packet と権限を検証し、実 row/proxy へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedWorldFamilyServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServiceCall.hpp"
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
/// @brief 呼び出しの selector 番号を、サービス固有の selector 列挙へ変換する。
template <class Selector>
Selector SelectorOf(const ManagedServiceCall& call)
{
    return static_cast<Selector>(call.request.index);
}
/// @brief 整数引数が 0 で、数値と文字列の個数が期待どおりかを返す。
bool ArgsAre(const ManagedServiceCall& call, size_t valueCount, size_t textCount)
{
    return !call.integer && call.values.size() == valueCount && call.text.size() == textCount;
}
/// @brief 整数引数が 0 か 1 で、数値と文字列が空かを返す。
bool FlagArgs(const ManagedServiceCall& call)
{
    return Flag(call.integer) && call.values.empty() && call.text.empty();
}
/// @brief 位置と法線の問い合わせ結果を output へ書く。失敗なら整数 0 だけを書く。
void StoreSurface(ManagedServiceResult& output, bool hit, const math::Vector3& position, const math::Vector3& normal)
{
    output.integer = hit;
    if (hit) {
        output.values = {position.x, position.y, position.z, normal.x, normal.y, normal.z};
    }
}
/// @brief selector グループの処理関数。扱わない selector なら UNSUPPORTED を返す。
template <class ComponentT>
using SelectorGroup = ManagedBridgeStatus (*)(const ManagedServiceCall&, ComponentT&, ManagedServiceResult&);
/// @brief 対象 Component の入場検査を通し、グループの処理関数を順に試す。
/// @return 入場検査の失敗か、最初に UNSUPPORTED 以外を返したグループの結果。どれも扱わなければ UNSUPPORTED。
template <class ComponentT, size_t N>
ManagedBridgeStatus RunSelectorGroups(const ManagedServiceCall& call, ManagedNativeComponentKind kind, bool badArguments,
    const SelectorGroup<ComponentT> (&groups)[N], ManagedServiceResult& output)
{
    auto* component = call.target.GetComponent<ComponentT>();
    const ManagedComponentEntry entry{static_cast<uint32_t>(kind), component != nullptr, badArguments, call.request.flags == 1, call.fixedUpdate};
    const ManagedBridgeStatus entered = EnterManagedComponentService(call.target, call.request, entry);
    if (entered != ManagedBridgeStatus::OK) {
        return entered;
    }
    for (const auto group : groups) {
        const ManagedBridgeStatus status = group(call, *component, output);
        if (status != ManagedBridgeStatus::UNSUPPORTED) {
            return status;
        }
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}
/// @brief Terrain の格子座標。integer の下位 32 ビットが X、上位 32 ビットが Z。
struct TerrainCell {
    int x;
    int z;
};
/// @brief integer に詰められた Terrain の格子座標を取り出す。
TerrainCell TerrainCellOf(int64_t integer)
{
    const auto grid = std::bit_cast<uint64_t>(integer);
    return {std::bit_cast<int32_t>(static_cast<uint32_t>(grid)), std::bit_cast<int32_t>(static_cast<uint32_t>(grid >> 32))};
}
/// @brief Terrain の有効状態と、格子の大きさなどの読み取り、有効状態の書き込みを行う。
ManagedBridgeStatus TerrainFields(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    const auto selector = SelectorOf<TerrainSelector>(call);
    if (selector == TerrainSelector::SET_ENABLED) {
        if (!FlagArgs(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        terrain.enabled = call.integer != 0;
        return ManagedBridgeStatus::OK;
    }
    switch (selector) {
    case TerrainSelector::GET_ENABLED:
    case TerrainSelector::GET_COLUMNS:
    case TerrainSelector::GET_ROWS:
    case TerrainSelector::GET_CELL_SIZE:
    case TerrainSelector::GET_MAX_HEIGHT:
    case TerrainSelector::GET_LAYER_COUNT:
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!ArgsAre(call, 0, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (selector) {
    case TerrainSelector::GET_ENABLED:
        output.integer = terrain.enabled;
        break;
    case TerrainSelector::GET_COLUMNS:
        output.integer = terrain.columns;
        break;
    case TerrainSelector::GET_ROWS:
        output.integer = terrain.rows;
        break;
    case TerrainSelector::GET_CELL_SIZE:
        output.values = {terrain.cellSize};
        break;
    case TerrainSelector::GET_MAX_HEIGHT:
        output.values = {terrain.maxHeight};
        break;
    default:
        output.integer = terrain.LayerCount();
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Terrain のローカル高さ・ローカル法線・ワールド標本化を行う。
ManagedBridgeStatus TerrainSampleLocal(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    const auto selector = SelectorOf<TerrainSelector>(call);
    if (selector != TerrainSelector::GET_HEIGHT_LOCAL && selector != TerrainSelector::GET_NORMAL_LOCAL
        && selector != TerrainSelector::TRY_SAMPLE_WORLD) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!ArgsAre(call, 2, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == TerrainSelector::TRY_SAMPLE_WORLD) {
        math::Vector3 position, normal;
        const bool hit = ScriptProxyFor<ScriptTerrainProxy>(call.view).TryGetSurfaceWorld(call.values[0], call.values[1], position, normal);
        StoreSurface(output, hit, position, normal);
        return ManagedBridgeStatus::OK;
    }
    if (terrain.columns < 2 || terrain.rows < 2 || (!terrain.heightData.empty() && terrain.heightData.size() != terrain.VertexCount())
        || !std::isfinite(terrain.cellSize) || terrain.cellSize <= 0 || !std::isfinite(terrain.maxHeight)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == TerrainSelector::GET_HEIGHT_LOCAL) {
        output.values = {terrain.GetHeightAt(call.values[0], call.values[1])};
        return ManagedBridgeStatus::OK;
    }
    const auto normal = terrain.GetNormalAt((std::clamp)(call.values[0], 0.0f, (terrain.columns - 1) * terrain.cellSize),
        (std::clamp)(call.values[1], 0.0f, (terrain.rows - 1) * terrain.cellSize));
    output.values = {normal.x, normal.y, normal.z};
    return ManagedBridgeStatus::OK;
}
/// @brief 基準位置から下 (床) か上 (天井) の地形を標本化する。
ManagedBridgeStatus TerrainSampleReference(const ManagedServiceCall& call, TerrainComponent&, ManagedServiceResult& output)
{
    const auto selector = SelectorOf<TerrainSelector>(call);
    if (selector != TerrainSelector::TRY_SAMPLE_FLOOR_WORLD && selector != TerrainSelector::TRY_SAMPLE_CEILING_WORLD) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!ArgsAre(call, 4, 0) || call.values[3] < 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    math::Vector3 position, normal;
    const math::Vector3 reference{call.values[0], call.values[1], call.values[2]};
    auto proxy = ScriptProxyFor<ScriptTerrainProxy>(call.view);
    const bool hit = selector == TerrainSelector::TRY_SAMPLE_FLOOR_WORLD
        ? proxy.TryGetFloorWorld(reference, call.values[3], position, normal)
        : proxy.TryGetCeilingWorld(reference, call.values[3], position, normal);
    StoreSurface(output, hit, position, normal);
    return ManagedBridgeStatus::OK;
}
/// @brief 格子の層の重みの読み取りか塗りを行う。層の番号は文字列で届く。
ManagedBridgeStatus TerrainLayerWeight(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    const auto cell = TerrainCellOf(call.integer);
    int layer = 0;
    const bool painting = SelectorOf<TerrainSelector>(call) == TerrainSelector::PAINT_LAYER_AT_GRID;
    if (call.text.size() != 1 || !ParseIndex(call.text[0], layer) || call.values.size() != (painting ? 1U : 0U)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!painting) {
        output.values = {terrain.GetLayerWeightAtGrid(cell.x, cell.z, layer)};
        return ManagedBridgeStatus::OK;
    }
    if (call.values[0] < 0 || call.values[0] > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    output.integer = terrain.PaintLayerAtGrid(cell.x, cell.z, layer, call.values[0]);
    return ManagedBridgeStatus::OK;
}
/// @brief 格子の穴の読み書きを行う。穴の状態が変わったら再構築を要求する。
ManagedBridgeStatus TerrainHoleCell(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    const auto cell = TerrainCellOf(call.integer);
    if (SelectorOf<TerrainSelector>(call) == TerrainSelector::IS_HOLE_CELL) {
        if (!call.values.empty() || !call.text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = terrain.IsHoleCell(cell.x, cell.z);
        return ManagedBridgeStatus::OK;
    }
    if (call.values.size() != 1 || (call.values[0] != 0 && call.values[0] != 1) || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool old = terrain.IsHoleCell(cell.x, cell.z);
    output.integer = terrain.SetHoleCell(cell.x, cell.z, call.values[0] != 0);
    if (output.integer && old != (call.values[0] != 0)) {
        terrain.RequestHoleRebuild();
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 層のマテリアルを GUID 参照から設定する。
ManagedBridgeStatus TerrainLayerMaterial(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    if (!call.values.empty() || call.text.size() != 1 || call.integer < 0 || call.integer > std::numeric_limits<int>::max()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::string path;
    if (!MaterialPath(call.text[0], path)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    output.integer = terrain.SetLayerMaterial(static_cast<int>(call.integer), path);
    return ManagedBridgeStatus::OK;
}
/// @brief 格子単位の高さ・層の重み・穴・層のマテリアルの selector を処理関数へ振り分ける。
ManagedBridgeStatus TerrainGridCells(const ManagedServiceCall& call, TerrainComponent& terrain, ManagedServiceResult& output)
{
    const auto cell = TerrainCellOf(call.integer);
    switch (SelectorOf<TerrainSelector>(call)) {
    case TerrainSelector::SET_HEIGHT_AT_GRID:
        if (call.values.size() != 1 || !call.text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = terrain.SetHeightAtGrid(cell.x, cell.z, call.values[0]);
        return ManagedBridgeStatus::OK;
    case TerrainSelector::GET_LAYER_WEIGHT_AT_GRID:
    case TerrainSelector::PAINT_LAYER_AT_GRID:
        return TerrainLayerWeight(call, terrain, output);
    case TerrainSelector::IS_HOLE_CELL:
    case TerrainSelector::SET_HOLE_CELL:
        return TerrainHoleCell(call, terrain, output);
    case TerrainSelector::SET_LAYER_MATERIAL:
        return TerrainLayerMaterial(call, terrain, output);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief Terrain の高さ・法線・層・穴の読み書き。書き込みの実行条件は契約の属性表が決める。
ManagedBridgeStatus RunTerrainService(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    static constexpr SelectorGroup<TerrainComponent> GROUPS[] = {TerrainFields, TerrainSampleLocal, TerrainSampleReference, TerrainGridCells};
    return RunSelectorGroups(call, ManagedNativeComponentKind::TERRAIN, call.related != nullptr, GROUPS, output);
}
/// @brief Water の有効状態・波の振幅・Gerstner 波・浮力・流れの読み取り。
ManagedBridgeStatus WaterGetField(const ManagedServiceCall& call, WaterComponent& water, ManagedServiceResult& output)
{
    if (call.integer || !call.values.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (SelectorOf<WaterSelector>(call)) {
    case WaterSelector::GET_ENABLED:
        output.integer = water.enabled;
        break;
    case WaterSelector::GET_WAVE_AMPLITUDE_SCALE:
        output.values = {water.waveAmplitudeScale};
        break;
    case WaterSelector::GET_GERSTNER_ENABLED:
        output.integer = water.enableGerstnerWaves;
        break;
    case WaterSelector::GET_BUOYANCY_ENABLED:
        output.integer = water.buoyancyEnabled;
        break;
    default:
        output.values = {water.current.x, water.current.y};
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Water の有効状態・Gerstner 波・浮力の書き込み。
ManagedBridgeStatus WaterSetFlag(const ManagedServiceCall& call, WaterComponent& water)
{
    if (!Flag(call.integer) || !call.values.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto selector = SelectorOf<WaterSelector>(call);
    if (selector == WaterSelector::SET_ENABLED) {
        water.enabled = call.integer != 0;
    } else if (selector == WaterSelector::SET_GERSTNER_ENABLED) {
        water.enableGerstnerWaves = call.integer != 0;
    } else {
        water.buoyancyEnabled = call.integer != 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Water のフィールドの読み書きと波の振幅の設定を処理関数へ振り分ける。
ManagedBridgeStatus WaterFields(const ManagedServiceCall& call, WaterComponent& water, ManagedServiceResult& output)
{
    switch (SelectorOf<WaterSelector>(call)) {
    case WaterSelector::GET_ENABLED:
    case WaterSelector::GET_WAVE_AMPLITUDE_SCALE:
    case WaterSelector::GET_GERSTNER_ENABLED:
    case WaterSelector::GET_BUOYANCY_ENABLED:
    case WaterSelector::GET_CURRENT:
        return WaterGetField(call, water, output);
    case WaterSelector::SET_ENABLED:
    case WaterSelector::SET_GERSTNER_ENABLED:
    case WaterSelector::SET_BUOYANCY_ENABLED:
        return WaterSetFlag(call, water);
    case WaterSelector::SET_WAVE_AMPLITUDE_SCALE:
        if (call.integer || call.values.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptWaterProxy>(call.view).SetWaveAmplitudeScale(call.values[0]);
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief 水面の高さと変位の問い合わせ、波紋と水しぶきの発生。
ManagedBridgeStatus WaterSurface(const ManagedServiceCall& call, WaterComponent&, ManagedServiceResult& output)
{
    const auto selector = SelectorOf<WaterSelector>(call);
    auto proxy = ScriptProxyFor<ScriptWaterProxy>(call.view);
    const auto& v = call.values;
    switch (selector) {
    case WaterSelector::GET_SURFACE_HEIGHT_WORLD:
    case WaterSelector::GET_SURFACE_DISPLACEMENT_LOCAL:
        if (call.integer || v.size() != 3) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {selector == WaterSelector::GET_SURFACE_HEIGHT_WORLD ? proxy.GetSurfaceHeightWorld(v[0], v[1], v[2])
                                                                             : proxy.GetSurfaceHeightLocal(v[0], v[1], v[2])};
        return ManagedBridgeStatus::OK;
    case WaterSelector::ADD_RIPPLE:
    case WaterSelector::SPLASH:
        if (call.integer || v.size() != 4 || v[3] < 0 || v[3] > 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == WaterSelector::SPLASH) {
            proxy.Splash({v[0], v[1], v[2]}, v[3]);
            return ManagedBridgeStatus::OK;
        }
        proxy.AddRipple({v[0], v[1], v[2]}, v[3]);
        static_cast<void>(QueueWaterSurfaceInteraction(call.scene, call.target.GetID(), {v[0], v[1], v[2]}, v[3]));
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief 水面の接触演出を発生させる。integer は種類、values は位置 3・速度 3・半径・強度・寿命。
ManagedBridgeStatus WaterEmitInteraction(const ManagedServiceCall& call, WaterComponent&, ManagedServiceResult& output)
{
    if (SelectorOf<WaterSelector>(call) != WaterSelector::EMIT_INTERACTION) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const auto& v = call.values;
    // 種類と引数の個数が正しい場合だけ、末尾の半径・強度・寿命を読む。
    if (call.integer < 0 || call.integer > static_cast<int64_t>(WaterInteractionKind::SEDIMENT) || v.size() != 9) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const float radius = v[6];
    const float strength = v[7];
    const float lifetime = v[8];
    if (radius <= 0 || radius > 32 || strength <= 0 || strength > 1 || lifetime <= 0 || lifetime > 60) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const WaterInteractionImpulse impulse{static_cast<WaterInteractionKind>(call.integer), {v[0], v[1], v[2]}, {v[3], v[4], v[5]},
        radius, strength, lifetime};
    output.integer = QueueWaterInteraction(call.scene, call.target.GetID(), impulse);
    return ManagedBridgeStatus::OK;
}
/// @brief Water の波・浮力・流れの読み書きと、水面の波紋・飛沫・接触演出。波紋・飛沫・接触演出は契約の属性表で Play 中だけ。
ManagedBridgeStatus RunWaterService(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    static constexpr SelectorGroup<WaterComponent> GROUPS[] = {WaterFields, WaterSurface, WaterEmitInteraction};
    return RunSelectorGroups(call, ManagedNativeComponentKind::WATER, call.related || !call.text.empty(), GROUPS, output);
}
/// @brief VFX の有効状態・速度・再生状態・時間・長さの読み取り。
ManagedBridgeStatus VfxGetField(const ManagedServiceCall& call, VFXComponent& vfx, ManagedServiceResult& output)
{
    if (!ArgsAre(call, 0, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (SelectorOf<VFXSelector>(call)) {
    case VFXSelector::GET_ENABLED:
        output.integer = vfx.enabled;
        break;
    case VFXSelector::GET_SPEED:
        output.values = {vfx.speed};
        break;
    case VFXSelector::GET_IS_PLAYING:
        output.integer = vfx.playing;
        break;
    case VFXSelector::GET_TIME:
        output.values = {vfx.time};
        break;
    default:
        output.values = {vfx.duration > 0 ? vfx.duration : vfx.resolvedDuration};
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief VFX の読み取りと、有効化・速度の書き込みを処理する。
ManagedBridgeStatus VfxFields(const ManagedServiceCall& call, VFXComponent& vfx, ManagedServiceResult& output)
{
    switch (SelectorOf<VFXSelector>(call)) {
    case VFXSelector::GET_ENABLED:
    case VFXSelector::GET_SPEED:
    case VFXSelector::GET_IS_PLAYING:
    case VFXSelector::GET_TIME:
    case VFXSelector::GET_DURATION:
        return VfxGetField(call, vfx, output);
    case VFXSelector::SET_ENABLED:
        if (!FlagArgs(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        vfx.enabled = call.integer != 0;
        return ManagedBridgeStatus::OK;
    case VFXSelector::SET_SPEED:
        if (!ArgsAre(call, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptVFXProxy>(call.view).SetSpeed(call.values[0]);
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief VFX の再生・一時停止・再開・停止・トリガー。
ManagedBridgeStatus VfxPlayback(const ManagedServiceCall& call, VFXComponent& vfx, ManagedServiceResult&)
{
    const auto selector = SelectorOf<VFXSelector>(call);
    switch (selector) {
    case VFXSelector::PLAY:
        if (!FlagArgs(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptVFXProxy>(call.view).Play(call.integer != 0);
        return ManagedBridgeStatus::OK;
    case VFXSelector::PAUSE:
    case VFXSelector::RESUME:
    case VFXSelector::STOP:
        if (!ArgsAre(call, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == VFXSelector::PAUSE) {
            vfx.Pause();
        } else if (selector == VFXSelector::RESUME) {
            vfx.Resume();
        } else {
            vfx.Stop();
        }
        return ManagedBridgeStatus::OK;
    case VFXSelector::TRIGGER:
        if (!ArgsAre(call, 0, 1) || call.text[0].empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        vfx.Trigger(call.text[0]);
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief VFX の速度・再生状態の読み書きと、再生・一時停止・再開・停止・トリガー。再生の操作は契約の属性表で Play 中だけ。
ManagedBridgeStatus RunVfxService(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    static constexpr SelectorGroup<VFXComponent> GROUPS[] = {VfxFields, VfxPlayback};
    return RunSelectorGroups(call, ManagedNativeComponentKind::VFX, call.related != nullptr, GROUPS, output);
}
/// @brief Sequence の長さを秒の文字列で output へ書く。query は asset の import や pin を開始しない。
ManagedBridgeStatus SequenceDuration(const SequencePlayerComponent& sequence, ManagedServiceResult& output)
{
    const auto* source = sequence.authoringSequence.get();
    if (!source && !sequence.sequencePath.empty()) {
        // SequenceSystem か明示 loader が取得済みの値だけを読む。
        const auto& store = asset::AssetStore<asset::SequenceAsset>::Get();
        const auto found = store.cache.find(asset::AssetManager::CanonicalKey(sequence.sequencePath));
        source = found == store.cache.end() ? nullptr : asset::AssetManager::Get<asset::SequenceAsset>(found->second);
        if (!source) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
    }
    if (!DoubleText(source ? source->GetDurationSeconds() : 0, output.text)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Sequence の有効状態・速度・再生状態・一時停止・位置・長さの読み取り。
ManagedBridgeStatus SequenceGetField(const ManagedServiceCall& call, SequencePlayerComponent& sequence, ManagedServiceResult& output)
{
    if (!ArgsAre(call, 0, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (SelectorOf<SequencePlayerSelector>(call)) {
    case SequencePlayerSelector::GET_ENABLED:
        output.integer = sequence.enabled;
        break;
    case SequencePlayerSelector::GET_SPEED:
        output.values = {sequence.speed};
        break;
    case SequencePlayerSelector::GET_IS_PLAYING:
        output.integer = sequence.playing;
        break;
    case SequencePlayerSelector::GET_IS_PAUSED:
        output.integer = sequence.paused;
        break;
    case SequencePlayerSelector::GET_TIME:
        if (!DoubleText(sequence.time, output.text)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        break;
    default:
        return SequenceDuration(sequence, output);
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Sequence の読み取りと、有効状態・速度の書き込みを処理する。
ManagedBridgeStatus SequenceFields(const ManagedServiceCall& call, SequencePlayerComponent& sequence, ManagedServiceResult& output)
{
    switch (SelectorOf<SequencePlayerSelector>(call)) {
    case SequencePlayerSelector::GET_ENABLED:
    case SequencePlayerSelector::GET_SPEED:
    case SequencePlayerSelector::GET_IS_PLAYING:
    case SequencePlayerSelector::GET_IS_PAUSED:
    case SequencePlayerSelector::GET_TIME:
    case SequencePlayerSelector::GET_DURATION:
        return SequenceGetField(call, sequence, output);
    case SequencePlayerSelector::SET_ENABLED:
        if (!FlagArgs(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        sequence.enabled = call.integer != 0;
        return ManagedBridgeStatus::OK;
    case SequencePlayerSelector::SET_SPEED:
        if (!ArgsAre(call, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        sequence.speed = call.values[0];
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief Sequence の再生・停止・一時停止・再開・バインドの消去。
ManagedBridgeStatus SequenceTransport(const ManagedServiceCall& call, SequencePlayerComponent& sequence)
{
    if (!ArgsAre(call, 0, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (SelectorOf<SequencePlayerSelector>(call)) {
    case SequencePlayerSelector::PLAY:
        sequence.Play();
        break;
    case SequencePlayerSelector::STOP:
        sequence.Stop();
        break;
    case SequencePlayerSelector::PAUSE:
        sequence.Pause();
        break;
    case SequencePlayerSelector::RESUME:
        sequence.Resume();
        break;
    default:
        sequence.bindings.clear();
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Sequence の再生位置の移動 (秒は文字列で届く) とバインドの設定。
ManagedBridgeStatus SequenceSeekAndBind(const ManagedServiceCall& call, SequencePlayerComponent& sequence)
{
    if (SelectorOf<SequencePlayerSelector>(call) == SequencePlayerSelector::BIND) {
        if (!ArgsAre(call, 0, 1) || call.text[0].empty() || (call.related && call.related->GetScene() != &call.scene)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptSequenceProxy>(call.view).Bind(call.text[0], call.related);
        return ManagedBridgeStatus::OK;
    }
    if (!ArgsAre(call, 0, 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const std::string& text = call.text[0];
    double seconds = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), seconds);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(seconds)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    sequence.SetTime(seconds);
    return ManagedBridgeStatus::OK;
}
/// @brief Sequence の再生操作・位置の移動・バインドの selector を処理関数へ振り分ける。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus SequencePlayback(const ManagedServiceCall& call, SequencePlayerComponent& sequence, ManagedServiceResult&)
{
    switch (SelectorOf<SequencePlayerSelector>(call)) {
    case SequencePlayerSelector::PLAY:
    case SequencePlayerSelector::STOP:
    case SequencePlayerSelector::PAUSE:
    case SequencePlayerSelector::RESUME:
    case SequencePlayerSelector::CLEAR_BINDINGS:
        return SequenceTransport(call, sequence);
    case SequencePlayerSelector::SEEK:
    case SequencePlayerSelector::BIND:
        return SequenceSeekAndBind(call, sequence);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief Sequence の再生状態・速度の読み書きと、再生・停止・位置の移動・バインド。
/// @note 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
ManagedBridgeStatus RunSequenceService(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    auto* sequence = call.target.GetComponent<SequencePlayerComponent>();
    if (!sequence || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::SEQUENCE))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const ManagedSelectorInfo* info = FindManagedSelector(call.request.op, call.request.index);
    const auto selector = SelectorOf<SequencePlayerSelector>(call);
    const bool read = call.request.flags == 1;
    if (!info || (call.related && selector != SequencePlayerSelector::BIND) || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // PLAY・STOP・PAUSE・RESUME・SEEK だけが Play 中に限られる。この条件は属性表から引く。
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    static constexpr SelectorGroup<SequencePlayerComponent> GROUPS[] = {SequenceFields, SequencePlayback};
    for (const auto group : GROUPS) {
        const ManagedBridgeStatus status = group(call, *sequence, output);
        if (status != ManagedBridgeStatus::UNSUPPORTED) {
            return status;
        }
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
/// @brief packet と権限を検証して Terrain/Water/VFX/Sequence の処理関数へ振り分け、成功時だけ result を確定する。
ManagedBridgeStatus RunWorldFamilyServices(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    if (call.request.flags > 1 || !std::all_of(call.values.begin(), call.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ManagedServiceResult output;
    ManagedBridgeStatus status = ManagedBridgeStatus::UNSUPPORTED;
    switch (call.request.op) {
    case ManagedBridgeOp::SERVICE_TERRAIN:
        status = RunTerrainService(call, output);
        break;
    case ManagedBridgeOp::SERVICE_WATER:
        status = RunWaterService(call, output);
        break;
    case ManagedBridgeOp::SERVICE_VFX:
        status = RunVfxService(call, output);
        break;
    case ManagedBridgeOp::SERVICE_SEQUENCE:
        status = RunSequenceService(call, output);
        break;
    default:
        break;
    }
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
