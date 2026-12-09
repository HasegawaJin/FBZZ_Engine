/// @file    ManagedRenderComponentServices.cpp
/// @brief   描画Componentの実rowを検証し、型付きC#操作を転送する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedRenderComponentServices.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMeshProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptMeshTrailProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptTrailProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptGameplayProxy.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Serialization/SceneAssetReferences.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
namespace fbzz::scene::managed_detail {
namespace {
using Status = ManagedBridgeStatus;

/// @brief 1 回のサービス呼び出しの入力と出力をまとめる。
struct RenderCall {
    Script& view;                              ///< 対象に束縛済みの Script 文脈。
    GameObject& target;                        ///< 呼び出しの対象。
    const ManagedBridgeRequest& request;       ///< 受け取った要求。
    bool read;                                 ///< 読み取りの要求なら true。
    int64_t integer;                           ///< 整数引数。
    std::span<const float> values;             ///< 数値引数。
    std::span<const std::string> text;         ///< 文字列引数。
    ManagedServiceResult& out;                 ///< 成功時に呼び出し側へ返す結果。
};

/// @brief 削除予約中の Component かどうかを返す。
/// @param[in] target 対象のオブジェクト。
/// @param[in] kind 調べる Component の種類。
/// @return 削除予約中なら true。
bool IsPendingRemoval(GameObject& target, ManagedNativeComponentKind kind)
{
    return ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(kind));
}

/// @brief selector が契約の表に宣言されていて、読み取りの区別と実行条件が合っているかを検査する。
/// @param[in] call 呼び出しの入力。
/// @return 宣言が無い・読み取りの区別が違う場合は INVALID_ARGUMENT、実行条件を満たさない場合は INVALID_SCOPE、通れば OK。
Status CheckSelector(const RenderCall& call)
{
    const ManagedSelectorInfo* info = FindManagedSelector(call.request.op, call.request.index);
    if (!info || call.read != (info->access == ManagedSelectorAccess::READ)) {
        return Status::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return Status::INVALID_SCOPE;
    }
    return Status::OK;
}

/// @brief 引数の個数と整数引数の有無を検査する。
/// @param[in] call 呼び出しの入力。
/// @param[in] floats 期待する数値引数の個数。
/// @param[in] strings 期待する文字列引数の個数。
/// @param[in] allowInteger 整数引数を受け付けるなら true。false では 0 だけを許す。
/// @return 形が合えば true。
bool HasPacket(const RenderCall& call, size_t floats, size_t strings, bool allowInteger = false)
{
    return (allowInteger || call.integer == 0) && call.values.size() == floats && call.text.size() == strings;
}

/// @brief bool の値を読み書きする。書き込みの整数引数は 0 か 1。
Status Bool(bool& value, const RenderCall& call)
{
    if (!HasPacket(call, 0, 0, !call.read) || (!call.read && call.integer != 0 && call.integer != 1)) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        call.out.integer = value;
    } else {
        value = call.integer != 0;
    }
    return Status::OK;
}

/// @brief int の値を読み書きする。書き込みは [minimum, maximum] の範囲だけ受け付ける。
Status Int(int& value, const RenderCall& call,
    int minimum = (std::numeric_limits<int>::min)(), int maximum = (std::numeric_limits<int>::max)())
{
    if (!HasPacket(call, 0, 0, !call.read) || (!call.read && (call.integer < minimum || call.integer > maximum))) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        call.out.integer = value;
    } else {
        value = static_cast<int>(call.integer);
    }
    return Status::OK;
}

/// @brief float の値を読み書きする。書き込みは minimum 以上だけ受け付ける。
Status Float(float& value, const RenderCall& call, float minimum = -(std::numeric_limits<float>::max)())
{
    if (!HasPacket(call, call.read ? 0U : 1U, 0) || (!call.read && call.values[0] < minimum)) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        call.out.values = {value};
    } else {
        value = call.values[0];
    }
    return Status::OK;
}

/// @brief 2 次元ベクトルの値を読み書きする。書き込みは各成分が minimum 以上だけ受け付ける。
Status V2(math::Vector2& value, const RenderCall& call, float minimum = -(std::numeric_limits<float>::max)())
{
    if (!HasPacket(call, call.read ? 0U : 2U, 0) || (!call.read && (call.values[0] < minimum || call.values[1] < minimum))) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        call.out.values = {value.x, value.y};
    } else {
        value = {call.values[0], call.values[1]};
    }
    return Status::OK;
}

/// @brief 4 次元ベクトルの値を読み書きする。
Status V4(math::Vector4& value, const RenderCall& call)
{
    if (!HasPacket(call, call.read ? 0U : 4U, 0)) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        call.out.values = {value.x, value.y, value.z, value.w};
    } else {
        value = {call.values[0], call.values[1], call.values[2], call.values[3]};
    }
    return Status::OK;
}

/// @brief 列挙値を整数として読み書きする。書き込みは [minimum, maximum] の範囲だけ受け付ける。
template<class T> Status Enum(T& value, const RenderCall& call, int minimum, int maximum)
{
    int current = static_cast<int>(value);
    const Status status = Int(current, call, minimum, maximum);
    if (status == Status::OK && !call.read) {
        value = static_cast<T>(current);
    }
    return status;
}

/// @brief "guid:..." の参照を、種類の合う読み込み可能なアセットのパスへ解決する。
/// @param[in] reference 空、または "guid:" で始まる参照。
/// @param[in] kind 期待するアセットの種類。
/// @param[out] path 解決したパス。空の参照では空。
/// @return 解決できれば true。
bool AssetPath(const std::string& reference, SceneAssetKind kind, std::string& path)
{
    if (reference.empty()) {
        path.clear();
        return true;
    }
    if (!reference.starts_with("guid:") || reference.find('\0') != std::string::npos) {
        return false;
    }
    path = asset::AssetDatabase::PathFromGuid(reference.substr(5));
    const auto classified = ClassifySceneAssetReference(path);
    if (path.empty() || !classified || classified->kind != kind) {
        return false;
    }
    if (kind == SceneAssetKind::Material) {
        return asset::AssetManager::Load<asset::MaterialAsset>(path).IsValid();
    }
    if (kind == SceneAssetKind::Texture) {
        return asset::AssetManager::Load<asset::TextureAsset>(path).IsValid();
    }
    return asset::AssetManager::Load<asset::ModelAsset>(path).IsValid();
}

/// @brief アセットのパスを "guid:..." の参照にして結果へ入れる。
/// @param[in] path アセットのパス。空なら空の参照を返す。
/// @param[out] out 結果。
/// @return GUID を引けなければ NOT_FOUND。
Status Reference(const std::string& path, ManagedServiceResult& out)
{
    if (path.empty()) {
        out.text = {""};
        return Status::OK;
    }
    const auto resolved = asset::AssetManager::ResolveAssetPath(path);
    const auto guid = asset::AssetDatabase::TryGetGuidFromPath(resolved);
    if (guid.empty()) {
        return Status::NOT_FOUND;
    }
    out.text = {"guid:" + guid};
    return Status::OK;
}

/// @brief 共有マテリアルの参照を読み書きする。書き込みは種類と読み込みを確かめ、失敗では何も変えず 0 を返す。
Status Material(std::string& path, const RenderCall& call)
{
    if (!HasPacket(call, 0, call.read ? 0U : 1U)) {
        return Status::INVALID_ARGUMENT;
    }
    if (call.read) {
        return Reference(path, call.out);
    }
    std::string candidate;
    call.out.integer = AssetPath(call.text[0], SceneAssetKind::Material, candidate);
    if (call.out.integer) {
        path = std::move(candidate);
    }
    return Status::OK;
}

/// @brief Sprite に割り当てるテクスチャとスプライト名を検証し、割り当てるスプライト参照を作る。
/// @param[in] textureReference テクスチャの "guid:..." 参照。
/// @param[in] spriteName スプライト名または subasset ID。空ならテクスチャ全体。
/// @param[out] path 割り当てるパス。
/// @return 割り当てられれば true。
bool ResolveSpriteAssignment(const std::string& textureReference, const std::string& spriteName, std::string& path)
{
    if (!AssetPath(textureReference, SceneAssetKind::Texture, path)) {
        return false;
    }
    if (spriteName.empty()) {
        return true;
    }
    if (path.empty()) {
        return false;
    }
    const auto sprite = asset::ResolveSpriteReference(asset::MakeSpriteReference(path, spriteName), 1.f, 1.f);
    if (!sprite.resolved || sprite.IsBroken()) {
        return false;
    }
    const auto id = asset::LookupSpriteId(path, spriteName);
    if (id.empty()) {
        return false;
    }
    path = asset::MakeSpriteReference(path, id);
    return true;
}

/// @brief InstancedMesh のサービス。Play 中だけの操作 (SET_TRANSFORM など) は契約の表の実行条件で制限される。
Status RunInstancedMesh(const RenderCall& call)
{
    auto* row = call.target.GetComponent<InstancedMeshComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::INSTANCED_MESH)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    switch (static_cast<InstancedMeshSelector>(call.request.index)) {
    case InstancedMeshSelector::GET_ENABLED:
    case InstancedMeshSelector::SET_ENABLED:
        return Bool(row->m_enabled, call);
    case InstancedMeshSelector::GET_CAST_SHADOWS:
    case InstancedMeshSelector::SET_CAST_SHADOWS:
        return Bool(row->m_castShadows, call);
    case InstancedMeshSelector::GET_INSTANCE_COUNT: {
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        const auto data = row->Snapshot();
        const auto isActive = [](const auto& placement) { return placement.active; };
        call.out.integer = data ? std::count_if(data->placements.begin(), data->placements.end(), isActive) : 0;
        return Status::OK;
    }
    case InstancedMeshSelector::GET_SHARED_INSTANCES:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        return Reference(row->m_instanceSetRef.path, call.out);
    case InstancedMeshSelector::TRY_SET_SHARED_INSTANCES: {
        if (!HasPacket(call, 0, 1)) {
            return Status::INVALID_ARGUMENT;
        }
        const auto* candidate = asset::ResolveMeshInstanceDefinition(call.text[0]);
        call.out.integer = candidate && candidate->Snapshot() != nullptr;
        if (call.out.integer) {
            row->m_instanceSetRef.path = call.text[0];
            row->ResetOverrides();
        }
        return Status::OK;
    }
    case InstancedMeshSelector::SET_TRANSFORM:
        if (!HasPacket(call, 9, 0, true) || call.integer <= 0 || call.integer > INT32_MAX) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row->SetTransform(static_cast<uint32_t>(call.integer),
            {call.values[0], call.values[1], call.values[2]},
            {call.values[3], call.values[4], call.values[5]},
            {call.values[6], call.values[7], call.values[8]});
        return Status::OK;
    case InstancedMeshSelector::REMOVE:
        if (!HasPacket(call, 0, 0, true) || call.integer <= 0 || call.integer > INT32_MAX) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row->Remove(static_cast<uint32_t>(call.integer));
        return Status::OK;
    case InstancedMeshSelector::RESET_OVERRIDES:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        row->ResetOverrides();
        return Status::OK;
    case InstancedMeshSelector::ADD:
        if (!HasPacket(call, 9, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row->Add({call.values[0], call.values[1], call.values[2]},
            {call.values[3], call.values[4], call.values[5]},
            {call.values[6], call.values[7], call.values[8]});
        return Status::OK;
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief LineRenderer のサービス。点列の一括転送 (BEGIN_POSITION_TRANSFER など) は ManagedRenderTransfers が扱う。
Status RunLineRenderer(const RenderCall& call)
{
    // 対象に LineRendererComponent が付いていて削除予約中でないことと、selector の範囲を確かめる。
    auto* row = call.target.GetComponent<LineRendererComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::LINE_RENDERER)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    switch (static_cast<LineRendererSelector>(call.request.index)) {
    // 有効状態・色・幅・座標系の読み書き。
    case LineRendererSelector::GET_ENABLED:
    case LineRendererSelector::SET_ENABLED:
        return Bool(row->enabled, call);
    case LineRendererSelector::GET_START_COLOR:
    case LineRendererSelector::SET_START_COLOR:
        return V4(row->startColor, call);
    case LineRendererSelector::GET_END_COLOR:
    case LineRendererSelector::SET_END_COLOR:
        return V4(row->endColor, call);
    case LineRendererSelector::GET_START_WIDTH:
    case LineRendererSelector::SET_START_WIDTH:
        return Float(row->startWidth, call, 0);
    case LineRendererSelector::GET_END_WIDTH:
    case LineRendererSelector::SET_END_WIDTH:
        return Float(row->endWidth, call, 0);
    case LineRendererSelector::GET_SPACE:
    case LineRendererSelector::SET_SPACE:
        return Enum(row->space, call, 0, 1);
    // ループ・ビルボード・断面形状・ソート順の読み書き。
    case LineRendererSelector::GET_LOOP:
    case LineRendererSelector::SET_LOOP:
        return Bool(row->loop, call);
    case LineRendererSelector::GET_BILLBOARD:
    case LineRendererSelector::SET_BILLBOARD:
        return Bool(row->billboard, call);
    case LineRendererSelector::GET_SHAPE:
    case LineRendererSelector::SET_SHAPE:
        return Enum(row->shape, call, 0, 1);
    case LineRendererSelector::GET_RADIAL_SEGMENTS:
    case LineRendererSelector::SET_RADIAL_SEGMENTS:
        return Int(row->radialSegments, call, 3, 32);
    case LineRendererSelector::GET_SORTING_LAYER:
    case LineRendererSelector::SET_SORTING_LAYER:
        return Int(row->sortingLayer, call);
    case LineRendererSelector::GET_ORDER_IN_LAYER:
    case LineRendererSelector::SET_ORDER_IN_LAYER:
        return Int(row->orderInLayer, call);
    // 点列の読み取り。
    case LineRendererSelector::GET_POSITION_COUNT:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = static_cast<int64_t>(row->points.size());
        return Status::OK;
    case LineRendererSelector::GET_POSITION: {
        if (!HasPacket(call, 0, 0, true) || call.integer < 0 || static_cast<uint64_t>(call.integer) >= row->points.size()) {
            return Status::INVALID_ARGUMENT;
        }
        const auto& point = row->points[static_cast<size_t>(call.integer)];
        call.out.values = {point.x, point.y, point.z};
        return Status::OK;
    }
    // マテリアルの読み書き。
    case LineRendererSelector::GET_SHARED_MATERIAL:
    case LineRendererSelector::TRY_SET_SHARED_MATERIAL:
        return Material(row->materialPath, call);
    // 2 点の線分・色・幅をまとめて設定する。
    case LineRendererSelector::SET_LINE:
        if (!HasPacket(call, 6, 0, true) || (call.integer != 0 && call.integer != 1)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLine(
            {call.values[0], call.values[1], call.values[2]}, {call.values[3], call.values[4], call.values[5]}, call.integer != 0);
        return Status::OK;
    case LineRendererSelector::SET_COLORS:
        if (!HasPacket(call, 8, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLineColors(
            {call.values[0], call.values[1], call.values[2], call.values[3]},
            {call.values[4], call.values[5], call.values[6], call.values[7]});
        return Status::OK;
    case LineRendererSelector::SET_WIDTHS:
        if (!HasPacket(call, 2, 0) || call.values[0] < 0 || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLineWidth(call.values[0], call.values[1]);
        return Status::OK;
    // 点列をページ単位で読む。呼び出し側が持つ点数と一致するときだけ受け付ける。
    case LineRendererSelector::GET_POSITION_PAGE: {
        uint64_t count = 0;
        if (!HasPacket(call, 0, 1, true) || call.integer < 0) {
            return Status::INVALID_ARGUMENT;
        }
        const std::string& countText = call.text[0];
        const auto parsed = std::from_chars(countText.data(), countText.data() + countText.size(), count);
        if (parsed.ec != std::errc{} || parsed.ptr != countText.data() + countText.size() || count != row->points.size()
            || static_cast<uint64_t>(call.integer) > count) {
            return Status::INVALID_ARGUMENT;
        }
        constexpr size_t POINTS_PER_PAGE = 42;
        const size_t end = (std::min)(row->points.size(), static_cast<size_t>(call.integer) + POINTS_PER_PAGE);
        for (size_t index = static_cast<size_t>(call.integer); index < end; ++index) {
            const auto& point = row->points[index];
            call.out.values.insert(call.out.values.end(), {point.x, point.y, point.z});
        }
        return Status::OK;
    }
    default:
        // 点列の一括転送 (BEGIN_POSITION_TRANSFER など) は ManagedRenderTransfers が処理し、ここへは届かない。
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief SpriteRenderer のサービス。
Status RunSpriteRenderer(const RenderCall& call)
{
    auto* row = call.target.GetComponent<SpriteRendererComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::SPRITE_RENDERER)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    switch (static_cast<SpriteRendererSelector>(call.request.index)) {
    case SpriteRendererSelector::GET_ENABLED:
    case SpriteRendererSelector::SET_ENABLED:
        return Bool(row->enabled, call);
    case SpriteRendererSelector::GET_COLOR:
    case SpriteRendererSelector::SET_COLOR:
        return V4(row->color, call);
    case SpriteRendererSelector::GET_SIZE:
    case SpriteRendererSelector::SET_SIZE:
        return V2(row->size, call, 0);
    case SpriteRendererSelector::GET_PIVOT:
    case SpriteRendererSelector::SET_PIVOT:
        return V2(row->pivot, call);
    case SpriteRendererSelector::GET_DRAW_MODE:
    case SpriteRendererSelector::SET_DRAW_MODE:
        return Enum(row->drawMode, call, 0, 2);
    case SpriteRendererSelector::GET_FLIP_X:
    case SpriteRendererSelector::SET_FLIP_X:
        return Bool(row->flipX, call);
    case SpriteRendererSelector::GET_FLIP_Y:
    case SpriteRendererSelector::SET_FLIP_Y:
        return Bool(row->flipY, call);
    case SpriteRendererSelector::GET_RECEIVE_LIGHTING:
    case SpriteRendererSelector::SET_RECEIVE_LIGHTING:
        return Bool(row->receiveLighting, call);
    case SpriteRendererSelector::GET_USE_NATIVE_SIZE:
    case SpriteRendererSelector::SET_USE_NATIVE_SIZE:
        return Bool(row->useSpriteNativeSize, call);
    case SpriteRendererSelector::GET_SORTING_LAYER:
    case SpriteRendererSelector::SET_SORTING_LAYER:
        return Int(row->sortingLayer, call);
    case SpriteRendererSelector::GET_ORDER_IN_LAYER:
    case SpriteRendererSelector::SET_ORDER_IN_LAYER:
        return Int(row->orderInLayer, call);
    case SpriteRendererSelector::GET_SPRITE_REFERENCE:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.text = {row->spritePath};
        return Status::OK;
    case SpriteRendererSelector::TRY_SET_SPRITE: {
        if (!HasPacket(call, 0, 2) || call.text[1].find("::") != std::string::npos) {
            return Status::INVALID_ARGUMENT;
        }
        std::string path;
        call.out.integer = ResolveSpriteAssignment(call.text[0], call.text[1], path);
        if (call.out.integer) {
            ScriptProxyFor<ScriptGameplayProxy>(call.view).SetSprite(path);
        }
        return Status::OK;
    }
    case SpriteRendererSelector::GET_SHARED_MATERIAL:
    case SpriteRendererSelector::TRY_SET_SHARED_MATERIAL:
        return Material(row->materialPath, call);
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief SortingGroup のサービス。
Status RunSortingGroup(const RenderCall& call)
{
    auto* row = call.target.GetComponent<SortingGroupComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::SORTING_GROUP)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    switch (static_cast<SortingGroupSelector>(call.request.index)) {
    case SortingGroupSelector::GET_ENABLED:
    case SortingGroupSelector::SET_ENABLED:
        return Bool(row->enabled, call);
    case SortingGroupSelector::GET_SORTING_LAYER:
    case SortingGroupSelector::SET_SORTING_LAYER:
        return Int(row->sortingLayer, call);
    case SortingGroupSelector::GET_ORDER_IN_LAYER:
    case SortingGroupSelector::SET_ORDER_IN_LAYER:
        return Int(row->orderInLayer, call);
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief TrailRenderer のサービス。書き込みは契約の表の実行条件により Play 中だけ。
Status RunTrailRenderer(const RenderCall& call)
{
    // 対象に TrailComponent が付いていて削除予約中でないことと、selector の範囲を確かめる。
    auto* row = call.target.GetComponent<TrailComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::TRAIL)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    auto proxy = ScriptProxyFor<ScriptTrailProxy>(call.view);
    switch (static_cast<TrailRendererSelector>(call.request.index)) {
    // 有効状態・持続時間・点数・クリア。
    case TrailRendererSelector::GET_ENABLED:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = proxy.IsEnabled();
        return Status::OK;
    case TrailRendererSelector::SET_ENABLED:
        if (!HasPacket(call, 1, 0, true) || (call.integer != 0 && call.integer != 1)
            || (call.values[0] != 0 && call.values[0] != 1)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetEnabled(call.integer != 0, call.values[0] != 0);
        return Status::OK;
    case TrailRendererSelector::GET_DURATION:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->duration};
        return Status::OK;
    case TrailRendererSelector::SET_DURATION:
        if (!HasPacket(call, 1, 0) || call.values[0] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetDuration(call.values[0]);
        return Status::OK;
    case TrailRendererSelector::GET_POINT_COUNT:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = proxy.GetPointCount();
        return Status::OK;
    case TrailRendererSelector::CLEAR:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.Clear();
        return Status::OK;
    case TrailRendererSelector::CLEAR_ATTACH_BONE:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.ClearAttachBone();
        return Status::OK;
    // 最大点数・サンプリング間隔・幅・色。
    case TrailRendererSelector::GET_MAX_POINTS:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row->maxPoints;
        return Status::OK;
    case TrailRendererSelector::SET_MAX_POINTS:
        if (!HasPacket(call, 0, 0, true) || call.integer < 2 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetMaxPoints(static_cast<int>(call.integer));
        return Status::OK;
    case TrailRendererSelector::GET_SAMPLING:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->sampleInterval, row->minVertexDist};
        return Status::OK;
    case TrailRendererSelector::SET_SAMPLING:
        if (!HasPacket(call, 2, 0) || call.values[0] < 0 || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetSampling(call.values[0], call.values[1]);
        return Status::OK;
    case TrailRendererSelector::GET_WIDTHS:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->widthStart, row->widthEnd};
        return Status::OK;
    case TrailRendererSelector::SET_WIDTHS:
        if (!HasPacket(call, 2, 0) || call.values[0] < 0 || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetWidth(call.values[0], call.values[1]);
        return Status::OK;
    case TrailRendererSelector::GET_COLORS:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->colorStart.x, row->colorStart.y, row->colorStart.z, row->colorStart.w,
            row->colorEnd.x, row->colorEnd.y, row->colorEnd.z, row->colorEnd.w};
        return Status::OK;
    case TrailRendererSelector::SET_COLORS:
        if (!HasPacket(call, 8, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetColor({call.values[0], call.values[1], call.values[2], call.values[3]},
            {call.values[4], call.values[5], call.values[6], call.values[7]});
        return Status::OK;
    // 補間・整列・UV・分割数の列挙値と整数値。
    case TrailRendererSelector::GET_WIDTH_EASING:
    case TrailRendererSelector::SET_WIDTH_EASING:
        return Enum(row->widthEasing, call, 0, 3);
    case TrailRendererSelector::GET_ALIGNMENT:
    case TrailRendererSelector::SET_ALIGNMENT:
        return Enum(row->alignment, call, 0, 1);
    case TrailRendererSelector::GET_UV_MODE:
    case TrailRendererSelector::SET_UV_MODE:
        return Enum(row->uvMode, call, 0, 1);
    case TrailRendererSelector::GET_SMOOTH_SUBDIVISIONS:
    case TrailRendererSelector::SET_SMOOTH_SUBDIVISIONS:
        return Int(row->smoothSubdivisions, call, 0, 8);
    // ボーンへの取り付け。
    case TrailRendererSelector::GET_ATTACH_BONE:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.text = {row->attachBone};
        call.out.values = {row->attachOffset.x, row->attachOffset.y, row->attachOffset.z};
        return Status::OK;
    case TrailRendererSelector::SET_ATTACH_BONE:
        if (!HasPacket(call, 3, 1) || call.text[0].empty()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetAttachBone(call.text[0], {call.values[0], call.values[1], call.values[2]});
        return Status::OK;
    // マテリアル・途切れ距離・UV。
    case TrailRendererSelector::GET_SHARED_MATERIAL:
    case TrailRendererSelector::TRY_SET_SHARED_MATERIAL:
        return Material(row->materialPath, call);
    case TrailRendererSelector::GET_BREAK_DISTANCE:
    case TrailRendererSelector::SET_BREAK_DISTANCE:
        return Float(row->breakDistance, call, 0);
    case TrailRendererSelector::GET_UV:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->uvScrollSpeed, row->uvTiling};
        return Status::OK;
    case TrailRendererSelector::SET_UV:
        if (!HasPacket(call, 2, 0) || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        row->uvScrollSpeed = call.values[0];
        row->uvTiling = call.values[1];
        return Status::OK;
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief MeshTrail のサービス。書き込みは契約の表の実行条件により Play 中だけ。
Status RunMeshTrail(const RenderCall& call)
{
    // 対象に MeshTrailComponent が付いていて削除予約中でないことと、selector の範囲を確かめる。
    auto* row = call.target.GetComponent<MeshTrailComponent>();
    if (!row || IsPendingRemoval(call.target, ManagedNativeComponentKind::MESH_TRAIL)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    auto proxy = ScriptProxyFor<ScriptMeshTrailProxy>(call.view);
    switch (static_cast<MeshTrailSelector>(call.request.index)) {
    // 有効状態・持続時間・サンプル数・クリア。
    case MeshTrailSelector::GET_ENABLED:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = proxy.IsEnabled();
        return Status::OK;
    case MeshTrailSelector::SET_ENABLED:
        if (!HasPacket(call, 1, 0, true) || (call.integer != 0 && call.integer != 1)
            || (call.values[0] != 0 && call.values[0] != 1)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetEnabled(call.integer != 0, call.values[0] != 0);
        return Status::OK;
    case MeshTrailSelector::GET_DURATION:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->duration};
        return Status::OK;
    case MeshTrailSelector::SET_DURATION:
        if (!HasPacket(call, 1, 0) || call.values[0] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetDuration(call.values[0]);
        return Status::OK;
    case MeshTrailSelector::GET_SAMPLE_COUNT:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = proxy.GetSampleCount();
        return Status::OK;
    case MeshTrailSelector::CLEAR:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.Clear();
        return Status::OK;
    case MeshTrailSelector::CLEAR_EXCLUDED_MESH_INDICES:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.ClearExcludedMeshIndices();
        return Status::OK;
    // 最大サンプル数・サンプリング間隔・色。
    case MeshTrailSelector::GET_MAX_SAMPLES:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row->maxSamples;
        return Status::OK;
    case MeshTrailSelector::SET_MAX_SAMPLES:
        if (!HasPacket(call, 0, 0, true) || call.integer < 1 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetMaxSamples(static_cast<int>(call.integer));
        return Status::OK;
    case MeshTrailSelector::GET_SAMPLING:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->sampleInterval, row->minVertexDist};
        return Status::OK;
    case MeshTrailSelector::SET_SAMPLING:
        if (!HasPacket(call, 2, 0) || call.values[0] < 0 || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetSampling(call.values[0], call.values[1]);
        return Status::OK;
    case MeshTrailSelector::GET_COLORS:
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.values = {row->colorStart.x, row->colorStart.y, row->colorStart.z, row->colorStart.w,
            row->colorEnd.x, row->colorEnd.y, row->colorEnd.z, row->colorEnd.w};
        return Status::OK;
    case MeshTrailSelector::SET_COLORS:
        if (!HasPacket(call, 8, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetColor({call.values[0], call.values[1], call.values[2], call.values[3]},
            {call.values[4], call.values[5], call.values[6], call.values[7]});
        return Status::OK;
    // 両面描画・除外メッシュ・マテリアル。
    case MeshTrailSelector::GET_DOUBLE_SIDED:
    case MeshTrailSelector::SET_DOUBLE_SIDED:
        return Bool(row->doubleSided, call);
    case MeshTrailSelector::ADD_EXCLUDED_MESH_INDEX:
        if (!HasPacket(call, 0, 0, true) || call.integer < 0 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.AddExcludedMeshIndex(static_cast<int>(call.integer));
        return Status::OK;
    case MeshTrailSelector::GET_SHARED_MATERIAL:
    case MeshTrailSelector::TRY_SET_SHARED_MATERIAL:
        return Material(row->materialPath, call);
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief SkinnedMeshRenderer のサービス。
Status RunSkinnedMeshRenderer(const RenderCall& call)
{
    auto* skin = call.target.GetComponent<SkinnedMeshRenderer>();
    if (!skin || IsPendingRemoval(call.target, ManagedNativeComponentKind::SKINNED_MESH_RENDERER)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    switch (static_cast<SkinnedMeshRendererSelector>(call.request.index)) {
    case SkinnedMeshRendererSelector::GET_ENABLED:
    case SkinnedMeshRendererSelector::SET_ENABLED: {
        bool enabled = skin->enabled;
        const Status status = Bool(enabled, call);
        if (status == Status::OK && !call.read) {
            skin->enabled = enabled;
        }
        return status;
    }
    case SkinnedMeshRendererSelector::GET_CAST_SHADOWS:
    case SkinnedMeshRendererSelector::SET_CAST_SHADOWS:
        return Bool(skin->castShadows, call);
    case SkinnedMeshRendererSelector::TRY_SET_MODEL: {
        if (!HasPacket(call, 0, 1)) {
            return Status::INVALID_ARGUMENT;
        }
        std::string path;
        call.out.integer = AssetPath(call.text[0], SceneAssetKind::Model, path);
        if (call.out.integer && !path.empty()) {
            const auto* model = asset::AssetManager::Get<asset::ModelAsset>(asset::AssetManager::Load<asset::ModelAsset>(path));
            if (!model || !model->IsSkinned()) {
                call.out.integer = 0;
            }
        }
        if (call.out.integer) {
            ScriptProxyFor<ScriptMeshProxy>(call.view).SetModelPath(path);
        }
        return Status::OK;
    }
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief MeshRenderer の頂点・添字の件数と、ページ単位の読み出しを処理する。
/// @param[in] call 呼び出しの入力。selector は GET_VERTEX_COUNT / GET_INDEX_COUNT / GET_VERTEX_PAGE / GET_INDEX_PAGE のどれか。
/// @param[in] mesh 対象の MeshRenderer。
/// @return 引数が不正なら INVALID_ARGUMENT、成功なら OK。
Status ReadMeshGeometry(const RenderCall& call, MeshRenderer& mesh)
{
    const auto selector = static_cast<MeshRendererSelector>(call.request.index);
    const auto* procedural = call.target.GetComponent<ProceduralMeshComponent>();
    const std::vector<MeshVertex>* vertices = nullptr;
    const std::vector<uint32_t>* indices = nullptr;
    if (procedural) {
        vertices = &procedural->builder.Vertices();
        indices = &procedural->builder.Indices();
    } else if (mesh.mesh) {
        vertices = &mesh.mesh->cpuVertices;
        indices = &mesh.mesh->cpuIndices;
    }
    const bool vertexSelector = selector == MeshRendererSelector::GET_VERTEX_COUNT || selector == MeshRendererSelector::GET_VERTEX_PAGE;
    size_t count = 0;
    if (vertexSelector && vertices) {
        count = vertices->size();
    } else if (!vertexSelector && indices) {
        count = indices->size();
    }
    if (selector == MeshRendererSelector::GET_VERTEX_COUNT || selector == MeshRendererSelector::GET_INDEX_COUNT) {
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = static_cast<int64_t>(count);
        return Status::OK;
    }
    uint64_t expected = 0;
    if (!HasPacket(call, 0, 1, true) || call.integer < 0) {
        return Status::INVALID_ARGUMENT;
    }
    const std::string& countText = call.text[0];
    const auto parsed = std::from_chars(countText.data(), countText.data() + countText.size(), expected);
    if (parsed.ec != std::errc{} || parsed.ptr != countText.data() + countText.size() || expected != count
        || static_cast<uint64_t>(call.integer) > count) {
        return Status::INVALID_ARGUMENT;
    }
    constexpr size_t VERTICES_PER_PAGE = 8;
    constexpr size_t INDICES_PER_PAGE = 128;
    const size_t pageSize = vertexSelector ? VERTICES_PER_PAGE : INDICES_PER_PAGE;
    const size_t end = (std::min)(count, static_cast<size_t>(call.integer) + pageSize);
    for (size_t index = static_cast<size_t>(call.integer); index < end; ++index) {
        if (!vertexSelector) {
            call.out.text.push_back(std::to_string((*indices)[index]));
            continue;
        }
        const auto& vertex = (*vertices)[index];
        call.out.values.insert(call.out.values.end(), {vertex.position.x, vertex.position.y, vertex.position.z,
            vertex.normal.x, vertex.normal.y, vertex.normal.z, vertex.tangent.x, vertex.tangent.y, vertex.tangent.z,
            vertex.uv.x, vertex.uv.y, vertex.color.x, vertex.color.y, vertex.color.z, vertex.color.w});
    }
    return Status::OK;
}

/// @brief MeshRenderer の TRY_SET_MODEL。モデルとサブメッシュを確かめ、失敗では何も変えず 0 を返す。
Status TrySetMeshModel(const RenderCall& call)
{
    if (!HasPacket(call, 0, 1, true) || call.integer < 0 || call.integer > (std::numeric_limits<int>::max)()) {
        return Status::INVALID_ARGUMENT;
    }
    std::string path;
    call.out.integer = AssetPath(call.text[0], SceneAssetKind::Model, path);
    if (call.out.integer && !path.empty()) {
        const auto* model = asset::AssetManager::Get<asset::ModelAsset>(asset::AssetManager::Load<asset::ModelAsset>(path));
        if (!model || model->lods.empty() || static_cast<uint64_t>(call.integer) >= model->lods[0].submeshes.size()) {
            call.out.integer = 0;
        }
    }
    if (call.out.integer) {
        call.target.RemoveComponent<ProceduralMeshComponent>();
        ScriptProxyFor<ScriptMeshProxy>(call.view).SetMeshPath(path.empty() ? path : path + ":" + std::to_string(call.integer));
    }
    return Status::OK;
}

/// @brief MeshRenderer の selector を実行する。
Status RunMeshSelector(const RenderCall& call, MeshRenderer& mesh)
{
    switch (static_cast<MeshRendererSelector>(call.request.index)) {
    case MeshRendererSelector::GET_ENABLED:
    case MeshRendererSelector::SET_ENABLED: {
        bool enabled = mesh.enabled;
        const Status status = Bool(enabled, call);
        if (status == Status::OK && !call.read) {
            mesh.enabled = enabled;
        }
        return status;
    }
    case MeshRendererSelector::GET_CAST_SHADOWS:
    case MeshRendererSelector::SET_CAST_SHADOWS:
        return Bool(mesh.castShadows, call);
    case MeshRendererSelector::TRY_SET_MODEL:
        return TrySetMeshModel(call);
    case MeshRendererSelector::SET_PRIMITIVE: {
        if (!HasPacket(call, 0, 0, true) || call.integer < 0 || call.integer > 7) {
            return Status::INVALID_ARGUMENT;
        }
        static constexpr const char* PRIMITIVES[] = {"cube", "sphere", "plane", "quad", "cylinder", "cone", "torus", "capsule"};
        call.target.RemoveComponent<ProceduralMeshComponent>();
        ScriptProxyFor<ScriptMeshProxy>(call.view).SetMeshPath(std::string("primitive:") + PRIMITIVES[call.integer]);
        return Status::OK;
    }
    case MeshRendererSelector::GET_VERTEX_COUNT:
    case MeshRendererSelector::GET_INDEX_COUNT:
    case MeshRendererSelector::GET_VERTEX_PAGE:
    case MeshRendererSelector::GET_INDEX_PAGE:
        return ReadMeshGeometry(call, mesh);
    case MeshRendererSelector::CLEAR: {
        if (!HasPacket(call, 0, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        const bool enabled = mesh.enabled;
        ScriptProxyFor<ScriptMeshProxy>(call.view).Clear();
        mesh.enabled = enabled;
        mesh.mesh = nullptr;
        mesh.meshPath.clear();
        mesh.meshPathDirty = false;
        return Status::OK;
    }
    case MeshRendererSelector::TRY_SET_PROCEDURAL_MATERIAL: {
        if (!HasPacket(call, 0, 1)) {
            return Status::INVALID_ARGUMENT;
        }
        std::string path;
        call.out.integer = AssetPath(call.text[0], SceneAssetKind::Material, path);
        if (call.out.integer) {
            ScriptProxyFor<ScriptMeshProxy>(call.view).SetProceduralMaterial(path);
        }
        return Status::OK;
    }
    default:
        // 手続き Mesh の一括転送 (BEGIN_MESH_TRANSFER など) は ManagedRenderTransfers が処理し、ここへは届かない。
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief MeshRenderer のサービス。変更に成功したら描画入力のキャッシュを無効にする。
Status RunMeshRenderer(const RenderCall& call)
{
    auto* const ownerScene = call.target.GetScene();
    const auto ownerId = call.target.GetID();
    auto* mesh = call.target.GetComponent<MeshRenderer>();
    if (!mesh || IsPendingRemoval(call.target, ManagedNativeComponentKind::MESH_RENDERER)) {
        return Status::NOT_FOUND;
    }
    const Status checked = CheckSelector(call);
    if (checked != Status::OK) {
        return checked;
    }
    const Status status = RunMeshSelector(call, *mesh);
    if (status == Status::OK && !call.read) {
        InvalidateCachedMeshInputs(*ownerScene, ownerId);
    }
    return status;
}

} // namespace

ManagedBridgeStatus RunRenderComponentServices(Scene& scene, Script& view, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result)
{
    if (!target.IsValid() || target.GetScene() != &scene) {
        return Status::NOT_FOUND;
    }
    if (related || request.flags > 1 || !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })
        || std::any_of(text.begin(), text.end(), [](const auto& value) { return value.find('\0') != std::string::npos; })) {
        return Status::INVALID_ARGUMENT;
    }
    ManagedServiceResult out;
    const RenderCall call{view, target, request, request.flags == 1, integer, values, text, out};
    Status status = Status::UNSUPPORTED;
    switch (request.op) {
    case ManagedBridgeOp::SERVICE_INSTANCES:
        status = RunInstancedMesh(call);
        break;
    case ManagedBridgeOp::SERVICE_LINE:
        status = RunLineRenderer(call);
        break;
    case ManagedBridgeOp::SERVICE_SPRITE:
        status = RunSpriteRenderer(call);
        break;
    case ManagedBridgeOp::SERVICE_SORTING_GROUP:
        status = RunSortingGroup(call);
        break;
    case ManagedBridgeOp::SERVICE_TRAIL:
        status = RunTrailRenderer(call);
        break;
    case ManagedBridgeOp::SERVICE_MESH_TRAIL:
        status = RunMeshTrail(call);
        break;
    case ManagedBridgeOp::SERVICE_MESH:
        status = RunMeshRenderer(call);
        break;
    case ManagedBridgeOp::SERVICE_SKINNED_MESH:
        status = RunSkinnedMeshRenderer(call);
        break;
    default:
        return Status::UNSUPPORTED;
    }
    if (status != Status::OK) {
        return status;
    }
    if (!std::all_of(out.values.begin(), out.values.end(), [](float value) { return std::isfinite(value); })) {
        return Status::INVALID_ARGUMENT;
    }
    result = std::move(out);
    return Status::OK;
}
} // namespace fbzz::scene::managed_detail
