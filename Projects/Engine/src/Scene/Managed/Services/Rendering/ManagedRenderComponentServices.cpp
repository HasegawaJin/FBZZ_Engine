/// @file    ManagedRenderComponentServices.cpp
/// @brief   描画Componentの実rowを検証し、型付きC#操作を転送する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedRenderComponentServices.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../../Interop/ManagedPacketRead.hpp"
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
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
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

/// @brief 対象の Component を取り出し、削除予約中でないことと selector の宣言を確かめる。
/// @tparam Row 取り出す Component の型。
/// @param[in] call 呼び出しの入力。
/// @param[in] kind Component の種類。
/// @param[out] row 見つかった Component。
/// @return 無い・削除予約中なら NOT_FOUND、selector の検査に落ちたらその結果、通れば OK。
template<class Row> Status Enter(const RenderCall& call, ManagedNativeComponentKind kind, Row*& row)
{
    row = call.target.GetComponent<Row>();
    if (!row || IsPendingRemoval(call.target, kind)) {
        return Status::NOT_FOUND;
    }
    return CheckManagedSelector(call.request, call.read, false);
}

/// @brief 引数を取らない読み取りで、整数を 1 つ返す。
Status ReadInteger(const RenderCall& call, int64_t value)
{
    if (!HasPacket(call, 0, 0)) {
        return Status::INVALID_ARGUMENT;
    }
    call.out.integer = value;
    return Status::OK;
}

/// @brief 引数を取らない読み取りで、数値の並びを返す。
Status ReadValues(const RenderCall& call, std::initializer_list<float> values)
{
    if (!HasPacket(call, 0, 0)) {
        return Status::INVALID_ARGUMENT;
    }
    call.out.values = values;
    return Status::OK;
}

/// @brief 引数を取らない操作を、引数の形を確かめてから実行する。
template<class Action> Status Command(const RenderCall& call, Action&& action)
{
    if (!HasPacket(call, 0, 0)) {
        return Status::INVALID_ARGUMENT;
    }
    action();
    return Status::OK;
}

/// @brief count 個の数値引数がすべて 0 以上のときだけ、書き込みの操作を実行する。
template<class Action> Status WriteNonNegative(const RenderCall& call, size_t count, Action&& action)
{
    if (!HasPacket(call, count, 0) || std::any_of(call.values.begin(), call.values.end(), [](float value) { return value < 0; })) {
        return Status::INVALID_ARGUMENT;
    }
    action();
    return Status::OK;
}

/// @brief 数値引数の offset 番目から 3 つを 3 次元ベクトルにする。
math::Vector3 V3At(const RenderCall& call, size_t offset)
{
    return {call.values[offset], call.values[offset + 1], call.values[offset + 2]};
}

/// @brief 数値引数の offset 番目から 4 つを 4 次元ベクトルにする。
math::Vector4 V4At(const RenderCall& call, size_t offset)
{
    return {call.values[offset], call.values[offset + 1], call.values[offset + 2], call.values[offset + 3]};
}

/// @brief ページ読み出しの引数 (整数 = 開始位置、文字列 1 つ = 呼び出し側が持つ件数) が実際の件数と合うかを確かめる。
/// @param[in] call 呼び出しの入力。HasPacket で形は確認済みであること。
/// @param[in] count 実際の件数。
/// @return 開始位置が [0, count] で、件数の文字列が count と一致すれば true。
bool MatchesCountText(const RenderCall& call, size_t count)
{
    uint64_t expected = 0;
    const std::string& countText = call.text[0];
    const auto parsed = std::from_chars(countText.data(), countText.data() + countText.size(), expected);
    return call.integer >= 0 && parsed.ec == std::errc{} && parsed.ptr == countText.data() + countText.size()
        && expected == count && static_cast<uint64_t>(call.integer) <= count;
}

/// @brief Component の enabled を読み書きする。ビットフィールドでも使えるよう値を経由する。
template<class Row> Status EnabledOf(Row& row, const RenderCall& call)
{
    bool enabled = row.enabled;
    const Status status = Bool(enabled, call);
    if (status == Status::OK && !call.read) {
        row.enabled = enabled;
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

/// @brief InstancedMesh の個別インスタンスの追加・変更・削除。担当外の selector は nullopt。
std::optional<Status> EditInstances(const RenderCall& call, InstancedMeshComponent& row)
{
    switch (static_cast<InstancedMeshSelector>(call.request.index)) {
    case InstancedMeshSelector::SET_TRANSFORM:
        if (!HasPacket(call, 9, 0, true) || call.integer <= 0 || call.integer > INT32_MAX) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row.SetTransform(static_cast<uint32_t>(call.integer), V3At(call, 0), V3At(call, 3), V3At(call, 6));
        return Status::OK;
    case InstancedMeshSelector::REMOVE:
        if (!HasPacket(call, 0, 0, true) || call.integer <= 0 || call.integer > INT32_MAX) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row.Remove(static_cast<uint32_t>(call.integer));
        return Status::OK;
    case InstancedMeshSelector::RESET_OVERRIDES:
        return Command(call, [&] { row.ResetOverrides(); });
    case InstancedMeshSelector::ADD:
        if (!HasPacket(call, 9, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = row.Add(V3At(call, 0), V3At(call, 3), V3At(call, 6));
        return Status::OK;
    default:
        return std::nullopt;
    }
}

/// @brief InstancedMesh のサービス。Play 中だけの操作 (SET_TRANSFORM など) は契約の表の実行条件で制限される。
Status RunInstancedMesh(const RenderCall& call)
{
    InstancedMeshComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::INSTANCED_MESH, row);
    if (entered != Status::OK) {
        return entered;
    }
    switch (static_cast<InstancedMeshSelector>(call.request.index)) {
    case InstancedMeshSelector::GET_ENABLED:
    case InstancedMeshSelector::SET_ENABLED:
        return Bool(row->m_enabled, call);
    case InstancedMeshSelector::GET_CAST_SHADOWS:
    case InstancedMeshSelector::SET_CAST_SHADOWS:
        return Bool(row->m_castShadows, call);
    case InstancedMeshSelector::GET_INSTANCE_COUNT: {
        const auto data = row->Snapshot();
        const auto isActive = [](const auto& placement) { return placement.active; };
        return ReadInteger(call, data ? std::count_if(data->placements.begin(), data->placements.end(), isActive) : 0);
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
    default:
        return EditInstances(call, *row).value_or(Status::INVALID_ARGUMENT);
    }
}

/// @brief LineRenderer の有効状態・色・幅・座標系の読み書き。担当外の selector は nullopt。
std::optional<Status> AccessLineStyle(const RenderCall& call, LineRendererComponent& row)
{
    switch (static_cast<LineRendererSelector>(call.request.index)) {
    case LineRendererSelector::GET_ENABLED:
    case LineRendererSelector::SET_ENABLED:
        return Bool(row.enabled, call);
    case LineRendererSelector::GET_START_COLOR:
    case LineRendererSelector::SET_START_COLOR:
        return V4(row.startColor, call);
    case LineRendererSelector::GET_END_COLOR:
    case LineRendererSelector::SET_END_COLOR:
        return V4(row.endColor, call);
    case LineRendererSelector::GET_START_WIDTH:
    case LineRendererSelector::SET_START_WIDTH:
        return Float(row.startWidth, call, 0);
    case LineRendererSelector::GET_END_WIDTH:
    case LineRendererSelector::SET_END_WIDTH:
        return Float(row.endWidth, call, 0);
    case LineRendererSelector::GET_SPACE:
    case LineRendererSelector::SET_SPACE:
        return Enum(row.space, call, 0, 1);
    default:
        return std::nullopt;
    }
}

/// @brief LineRenderer のループ・ビルボード・断面形状・ソート順の読み書き。担当外の selector は nullopt。
std::optional<Status> AccessLineShape(const RenderCall& call, LineRendererComponent& row)
{
    switch (static_cast<LineRendererSelector>(call.request.index)) {
    case LineRendererSelector::GET_LOOP:
    case LineRendererSelector::SET_LOOP:
        return Bool(row.loop, call);
    case LineRendererSelector::GET_BILLBOARD:
    case LineRendererSelector::SET_BILLBOARD:
        return Bool(row.billboard, call);
    case LineRendererSelector::GET_SHAPE:
    case LineRendererSelector::SET_SHAPE:
        return Enum(row.shape, call, 0, 1);
    case LineRendererSelector::GET_RADIAL_SEGMENTS:
    case LineRendererSelector::SET_RADIAL_SEGMENTS:
        return Int(row.radialSegments, call, 3, 32);
    case LineRendererSelector::GET_SORTING_LAYER:
    case LineRendererSelector::SET_SORTING_LAYER:
        return Int(row.sortingLayer, call);
    case LineRendererSelector::GET_ORDER_IN_LAYER:
    case LineRendererSelector::SET_ORDER_IN_LAYER:
        return Int(row.orderInLayer, call);
    default:
        return std::nullopt;
    }
}

/// @brief LineRenderer の点列・マテリアル・線分・色・幅の操作。
Status RunLineOperations(const RenderCall& call, LineRendererComponent& row)
{
    switch (static_cast<LineRendererSelector>(call.request.index)) {
    // 点列の読み取り。
    case LineRendererSelector::GET_POSITION_COUNT:
        return ReadInteger(call, static_cast<int64_t>(row.points.size()));
    case LineRendererSelector::GET_POSITION: {
        if (!HasPacket(call, 0, 0, true) || call.integer < 0 || static_cast<uint64_t>(call.integer) >= row.points.size()) {
            return Status::INVALID_ARGUMENT;
        }
        const auto& point = row.points[static_cast<size_t>(call.integer)];
        call.out.values = {point.x, point.y, point.z};
        return Status::OK;
    }
    // マテリアルの読み書き。
    case LineRendererSelector::GET_SHARED_MATERIAL:
    case LineRendererSelector::TRY_SET_SHARED_MATERIAL:
        return Material(row.materialPath, call);
    // 2 点の線分・色・幅をまとめて設定する。
    case LineRendererSelector::SET_LINE:
        if (!HasPacket(call, 6, 0, true) || (call.integer != 0 && call.integer != 1)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLine(V3At(call, 0), V3At(call, 3), call.integer != 0);
        return Status::OK;
    case LineRendererSelector::SET_COLORS:
        if (!HasPacket(call, 8, 0)) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLineColors(V4At(call, 0), V4At(call, 4));
        return Status::OK;
    case LineRendererSelector::SET_WIDTHS:
        if (!HasPacket(call, 2, 0) || call.values[0] < 0 || call.values[1] < 0) {
            return Status::INVALID_ARGUMENT;
        }
        call.out.integer = ScriptProxyFor<ScriptGameplayProxy>(call.view).SetLineWidth(call.values[0], call.values[1]);
        return Status::OK;
    // 点列をページ単位で読む。呼び出し側が持つ点数と一致するときだけ受け付ける。
    case LineRendererSelector::GET_POSITION_PAGE: {
        if (!HasPacket(call, 0, 1, true) || !MatchesCountText(call, row.points.size())) {
            return Status::INVALID_ARGUMENT;
        }
        constexpr size_t POINTS_PER_PAGE = 42;
        const size_t end = (std::min)(row.points.size(), static_cast<size_t>(call.integer) + POINTS_PER_PAGE);
        for (size_t index = static_cast<size_t>(call.integer); index < end; ++index) {
            const auto& point = row.points[index];
            call.out.values.insert(call.out.values.end(), {point.x, point.y, point.z});
        }
        return Status::OK;
    }
    default:
        // 点列の一括転送 (BEGIN_POSITION_TRANSFER など) は ManagedRenderTransfers が処理し、ここへは届かない。
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief LineRenderer のサービス。点列の一括転送 (BEGIN_POSITION_TRANSFER など) は ManagedRenderTransfers が扱う。
Status RunLineRenderer(const RenderCall& call)
{
    // 対象に LineRendererComponent が付いていて削除予約中でないことと、selector の範囲を確かめる。
    LineRendererComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::LINE_RENDERER, row);
    if (entered != Status::OK) {
        return entered;
    }
    if (const auto status = AccessLineStyle(call, *row)) {
        return *status;
    }
    if (const auto status = AccessLineShape(call, *row)) {
        return *status;
    }
    return RunLineOperations(call, *row);
}

/// @brief SpriteRenderer の有効状態・色・大きさ・ピボット・描画方式・反転の読み書き。担当外の selector は nullopt。
std::optional<Status> AccessSpriteStyle(const RenderCall& call, SpriteRendererComponent& row)
{
    switch (static_cast<SpriteRendererSelector>(call.request.index)) {
    case SpriteRendererSelector::GET_ENABLED:
    case SpriteRendererSelector::SET_ENABLED:
        return Bool(row.enabled, call);
    case SpriteRendererSelector::GET_COLOR:
    case SpriteRendererSelector::SET_COLOR:
        return V4(row.color, call);
    case SpriteRendererSelector::GET_SIZE:
    case SpriteRendererSelector::SET_SIZE:
        return V2(row.size, call, 0);
    case SpriteRendererSelector::GET_PIVOT:
    case SpriteRendererSelector::SET_PIVOT:
        return V2(row.pivot, call);
    case SpriteRendererSelector::GET_DRAW_MODE:
    case SpriteRendererSelector::SET_DRAW_MODE:
        return Enum(row.drawMode, call, 0, 2);
    case SpriteRendererSelector::GET_FLIP_X:
    case SpriteRendererSelector::SET_FLIP_X:
        return Bool(row.flipX, call);
    case SpriteRendererSelector::GET_FLIP_Y:
    case SpriteRendererSelector::SET_FLIP_Y:
        return Bool(row.flipY, call);
    default:
        return std::nullopt;
    }
}

/// @brief SpriteRenderer のサービス。
Status RunSpriteRenderer(const RenderCall& call)
{
    SpriteRendererComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::SPRITE_RENDERER, row);
    if (entered != Status::OK) {
        return entered;
    }
    if (const auto status = AccessSpriteStyle(call, *row)) {
        return *status;
    }
    switch (static_cast<SpriteRendererSelector>(call.request.index)) {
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
    SortingGroupComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::SORTING_GROUP, row);
    if (entered != Status::OK) {
        return entered;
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

/// @brief TrailRenderer と MeshTrail に共通する selector (有効状態・持続時間・サンプリング・色・クリア・マテリアル) を処理する。
/// @tparam Selector 呼び出し元の selector 列挙 (同名の GET_ENABLED などを持つこと)。
/// @param[in] call 呼び出しの入力。
/// @param[in,out] row 対象の Trail 系 Component。
/// @param[in] proxy 対象に束縛済みの Script proxy。
/// @param[out] status 処理した場合の結果。
/// @return 共通の selector として処理したら true。false なら呼び出し元が続きを処理する。
template<class Selector, class Row, class Proxy>
bool RunTrailCommon(const RenderCall& call, Row& row, Proxy& proxy, Status& status)
{
    switch (static_cast<Selector>(call.request.index)) {
    case Selector::GET_ENABLED:
        status = ReadInteger(call, proxy.IsEnabled());
        return true;
    case Selector::SET_ENABLED:
        if (!HasPacket(call, 1, 0, true) || (call.integer != 0 && call.integer != 1)
            || (call.values[0] != 0 && call.values[0] != 1)) {
            status = Status::INVALID_ARGUMENT;
        } else {
            proxy.SetEnabled(call.integer != 0, call.values[0] != 0);
            status = Status::OK;
        }
        return true;
    case Selector::GET_DURATION:
        status = ReadValues(call, {row.duration});
        return true;
    case Selector::SET_DURATION:
        status = WriteNonNegative(call, 1, [&] { proxy.SetDuration(call.values[0]); });
        return true;
    case Selector::CLEAR:
        status = Command(call, [&] { proxy.Clear(); });
        return true;
    case Selector::GET_SAMPLING:
        status = ReadValues(call, {row.sampleInterval, row.minVertexDist});
        return true;
    case Selector::SET_SAMPLING:
        status = WriteNonNegative(call, 2, [&] { proxy.SetSampling(call.values[0], call.values[1]); });
        return true;
    case Selector::GET_COLORS:
        status = ReadValues(call, {row.colorStart.x, row.colorStart.y, row.colorStart.z, row.colorStart.w,
            row.colorEnd.x, row.colorEnd.y, row.colorEnd.z, row.colorEnd.w});
        return true;
    case Selector::SET_COLORS:
        if (!HasPacket(call, 8, 0)) {
            status = Status::INVALID_ARGUMENT;
        } else {
            proxy.SetColor(V4At(call, 0), V4At(call, 4));
            status = Status::OK;
        }
        return true;
    case Selector::GET_SHARED_MATERIAL:
    case Selector::TRY_SET_SHARED_MATERIAL:
        status = Material(row.materialPath, call);
        return true;
    default:
        return false;
    }
}

/// @brief TrailRenderer の幅の補間・整列・UV・分割数・途切れ距離の読み書き。担当外の selector は nullopt。
std::optional<Status> AccessTrailStyle(const RenderCall& call, TrailComponent& row)
{
    switch (static_cast<TrailRendererSelector>(call.request.index)) {
    case TrailRendererSelector::GET_WIDTH_EASING:
    case TrailRendererSelector::SET_WIDTH_EASING:
        return Enum(row.widthEasing, call, 0, 3);
    case TrailRendererSelector::GET_ALIGNMENT:
    case TrailRendererSelector::SET_ALIGNMENT:
        return Enum(row.alignment, call, 0, 1);
    case TrailRendererSelector::GET_UV_MODE:
    case TrailRendererSelector::SET_UV_MODE:
        return Enum(row.uvMode, call, 0, 1);
    case TrailRendererSelector::GET_SMOOTH_SUBDIVISIONS:
    case TrailRendererSelector::SET_SMOOTH_SUBDIVISIONS:
        return Int(row.smoothSubdivisions, call, 0, 8);
    case TrailRendererSelector::GET_BREAK_DISTANCE:
    case TrailRendererSelector::SET_BREAK_DISTANCE:
        return Float(row.breakDistance, call, 0);
    default:
        return std::nullopt;
    }
}

/// @brief TrailRenderer のサービス。書き込みは契約の表の実行条件により Play 中だけ。
Status RunTrailRenderer(const RenderCall& call)
{
    // 対象に TrailComponent が付いていて削除予約中でないことと、selector の範囲を確かめる。
    TrailComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::TRAIL, row);
    if (entered != Status::OK) {
        return entered;
    }
    auto proxy = ScriptProxyFor<ScriptTrailProxy>(call.view);
    Status common = Status::OK;
    if (RunTrailCommon<TrailRendererSelector>(call, *row, proxy, common)) {
        return common;
    }
    if (const auto status = AccessTrailStyle(call, *row)) {
        return *status;
    }
    switch (static_cast<TrailRendererSelector>(call.request.index)) {
    case TrailRendererSelector::GET_POINT_COUNT:
        return ReadInteger(call, proxy.GetPointCount());
    case TrailRendererSelector::CLEAR_ATTACH_BONE:
        return Command(call, [&] { proxy.ClearAttachBone(); });
    // 最大点数・幅。
    case TrailRendererSelector::GET_MAX_POINTS:
        return ReadInteger(call, row->maxPoints);
    case TrailRendererSelector::SET_MAX_POINTS:
        if (!HasPacket(call, 0, 0, true) || call.integer < 2 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetMaxPoints(static_cast<int>(call.integer));
        return Status::OK;
    case TrailRendererSelector::GET_WIDTHS:
        return ReadValues(call, {row->widthStart, row->widthEnd});
    case TrailRendererSelector::SET_WIDTHS:
        return WriteNonNegative(call, 2, [&] { proxy.SetWidth(call.values[0], call.values[1]); });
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
        proxy.SetAttachBone(call.text[0], V3At(call, 0));
        return Status::OK;
    // UV のスクロール速度とタイリング。
    case TrailRendererSelector::GET_UV:
        return ReadValues(call, {row->uvScrollSpeed, row->uvTiling});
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
    MeshTrailComponent* row = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::MESH_TRAIL, row);
    if (entered != Status::OK) {
        return entered;
    }
    auto proxy = ScriptProxyFor<ScriptMeshTrailProxy>(call.view);
    Status common = Status::OK;
    if (RunTrailCommon<MeshTrailSelector>(call, *row, proxy, common)) {
        return common;
    }
    switch (static_cast<MeshTrailSelector>(call.request.index)) {
    case MeshTrailSelector::GET_SAMPLE_COUNT:
        return ReadInteger(call, proxy.GetSampleCount());
    case MeshTrailSelector::CLEAR_EXCLUDED_MESH_INDICES:
        return Command(call, [&] { proxy.ClearExcludedMeshIndices(); });
    // 最大サンプル数。
    case MeshTrailSelector::GET_MAX_SAMPLES:
        return ReadInteger(call, row->maxSamples);
    case MeshTrailSelector::SET_MAX_SAMPLES:
        if (!HasPacket(call, 0, 0, true) || call.integer < 1 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.SetMaxSamples(static_cast<int>(call.integer));
        return Status::OK;
    // 両面描画・除外メッシュ。
    case MeshTrailSelector::GET_DOUBLE_SIDED:
    case MeshTrailSelector::SET_DOUBLE_SIDED:
        return Bool(row->doubleSided, call);
    case MeshTrailSelector::ADD_EXCLUDED_MESH_INDEX:
        if (!HasPacket(call, 0, 0, true) || call.integer < 0 || call.integer > (std::numeric_limits<int>::max)()) {
            return Status::INVALID_ARGUMENT;
        }
        proxy.AddExcludedMeshIndex(static_cast<int>(call.integer));
        return Status::OK;
    default:
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief SkinnedMeshRenderer のサービス。
Status RunSkinnedMeshRenderer(const RenderCall& call)
{
    SkinnedMeshRenderer* skin = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::SKINNED_MESH_RENDERER, skin);
    if (entered != Status::OK) {
        return entered;
    }
    switch (static_cast<SkinnedMeshRendererSelector>(call.request.index)) {
    case SkinnedMeshRendererSelector::GET_ENABLED:
    case SkinnedMeshRendererSelector::SET_ENABLED:
        return EnabledOf(*skin, call);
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

/// @note C# の MeshVertex (float 15 個) を写すだけで受け渡すので、大きさと並びをここで固定する。
static_assert(std::is_trivially_copyable_v<MeshVertex> && sizeof(MeshVertex) == 15 * sizeof(float));
static_assert(offsetof(MeshVertex, normal) == 12 && offsetof(MeshVertex, tangent) == 24 && offsetof(MeshVertex, uv) == 36 && offsetof(MeshVertex, color) == 44);

/// @brief 値の並びを、応答へ写し終えるまで借りるバイト列として返す。
template<class T> std::string_view BytesOf(std::span<const T> values)
{
    return {static_cast<const char*>(static_cast<const void*>(values.data())), values.size_bytes()};
}

/// @brief 届いたバイト列を、値の並びへ写す。
/// @pre bytes の長さは T の大きさの整数倍。
template<class T> std::vector<T> CopyAs(std::string_view bytes)
{
    std::vector<T> values(bytes.size() / sizeof(T));
    if (!values.empty()) {
        std::memcpy(values.data(), bytes.data(), bytes.size());
    }
    return values;
}

/// @brief バイト列に並ぶ float が、全て有限かを返す。
/// @note 無限大と非数は指数部が全て 1 なので、指数部に 1 を足した桁上がりが最上位ビットに出る。途中で抜けずに集めると、4 個ずつまとめて計算される。
bool AllFinite(std::string_view bytes)
{
    constexpr uint32_t EXPONENT_MASK = 0x7F800000U;
    constexpr uint32_t EXPONENT_ONE = 0x00800000U;
    std::array<uint32_t, 256> block{};
    uint32_t carried = 0;
    for (size_t offset = 0; offset < bytes.size(); offset += sizeof(block)) {
        const size_t size = (std::min)(sizeof(block), bytes.size() - offset);
        std::memcpy(block.data(), bytes.data() + offset, size);
        for (size_t index = 0; index < size / sizeof(uint32_t); ++index) {
            carried |= (block[index] & EXPONENT_MASK) + EXPONENT_ONE;
        }
    }
    return (carried >> 31) == 0;
}

/// @brief 添字が 3 つずつの組で、全て頂点の範囲に入っているかを返す。
bool IsTriangleList(std::span<const uint32_t> indices, size_t vertexCount)
{
    return indices.size() % 3 == 0
        && std::none_of(indices.begin(), indices.end(), [vertexCount](uint32_t index) { return index >= vertexCount; });
}

/// @brief MeshRenderer の頂点・添字の件数と中身を読み出す。
/// @param[in] call 呼び出しの入力。selector は GET_VERTEX_COUNT / GET_INDEX_COUNT / GET_VERTICES / GET_INDICES のどれか。
/// @param[in] mesh 対象の MeshRenderer。
/// @return 引数が不正なら INVALID_ARGUMENT、成功なら OK。
Status ReadMeshGeometry(const RenderCall& call, const MeshRenderer& mesh)
{
    if (!HasPacket(call, 0, 0)) {
        return Status::INVALID_ARGUMENT;
    }
    std::span<const MeshVertex> vertices;
    std::span<const uint32_t> indices;
    if (const auto* procedural = call.target.GetComponent<ProceduralMeshComponent>()) {
        vertices = procedural->builder.Vertices();
        indices = procedural->builder.Indices();
    } else if (mesh.mesh) {
        vertices = mesh.mesh->cpuVertices;
        indices = mesh.mesh->cpuIndices;
    }
    switch (static_cast<MeshRendererSelector>(call.request.index)) {
    case MeshRendererSelector::GET_VERTEX_COUNT:
        call.out.integer = static_cast<int64_t>(vertices.size());
        return Status::OK;
    case MeshRendererSelector::GET_INDEX_COUNT:
        call.out.integer = static_cast<int64_t>(indices.size());
        return Status::OK;
    case MeshRendererSelector::GET_VERTICES:
        call.out.borrowedText = BytesOf(vertices);
        break;
    default:
        call.out.borrowedText = BytesOf(indices);
        break;
    }
    call.out.hasBorrowedText = true;
    return Status::OK;
}

/// @brief 届いた頂点と添字で、手続き Mesh の形状を丸ごと差し替える。
/// @param[in] call 呼び出しの入力。バイト列は、頂点数 (uint32)、添字数 (uint32)、頂点の並び、添字の並び。
/// @return 長さが件数と合わない、非有限の値がある、添字が不正なら INVALID_ARGUMENT で、何も変えない。
Status ReplaceMeshGeometry(const RenderCall& call)
{
    const std::string_view bytes(call.request.input, call.request.inputBytes);
    size_t offset = 0;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    if (!ReadManagedValue(bytes, offset, vertexCount) || !ReadManagedValue(bytes, offset, indexCount)) {
        return Status::INVALID_ARGUMENT;
    }
    const uint64_t vertexBytes = static_cast<uint64_t>(vertexCount) * sizeof(MeshVertex);
    if (bytes.size() - offset != vertexBytes + static_cast<uint64_t>(indexCount) * sizeof(uint32_t)) {
        return Status::INVALID_ARGUMENT;
    }
    const std::string_view vertices = bytes.substr(offset, vertexBytes);
    auto indices = CopyAs<uint32_t>(bytes.substr(offset + vertexBytes));
    if (!AllFinite(vertices) || !IsTriangleList(indices, vertexCount)) {
        return Status::INVALID_ARGUMENT;
    }

    // 全て確かめてから形状を差し替え、モデルの割り当てを外して描画を有効にする。
    auto* procedural = call.target.GetComponent<ProceduralMeshComponent>();
    if (!procedural) {
        procedural = &call.target.AddComponent<ProceduralMeshComponent>();
    }
    procedural->builder.Vertices() = CopyAs<MeshVertex>(vertices);
    procedural->builder.Indices() = std::move(indices);
    procedural->dirty = MeshDirty::All;
    procedural->enabled = true;
    auto* renderer = call.target.GetComponent<MeshRenderer>();
    renderer->meshPath.clear();
    renderer->meshPathDirty = false;
    renderer->enabled = true;
    return Status::OK;
}

/// @brief 添字を変えずに、手続き Mesh の頂点だけを差し替える。
/// @param[in] call 呼び出しの入力。バイト列は頂点の並びだけ。
/// @return 手続き Mesh が無い、頂点数が今と違う、非有限の値があるなら INVALID_ARGUMENT で、何も変えない。
Status UpdateMeshVertices(const RenderCall& call)
{
    const std::string_view bytes(call.request.input, call.request.inputBytes);
    auto* procedural = call.target.GetComponent<ProceduralMeshComponent>();
    if (bytes.empty() || !procedural || bytes.size() != procedural->builder.Vertices().size() * sizeof(MeshVertex) || !AllFinite(bytes)) {
        return Status::INVALID_ARGUMENT;
    }
    // 今の添字も全て調べ、ほかから書き換えられた不正な添字を GPU へ渡さない。
    if (!IsTriangleList(procedural->builder.Indices(), procedural->builder.Vertices().size())) {
        return Status::INVALID_ARGUMENT;
    }
    std::memcpy(procedural->builder.Vertices().data(), bytes.data(), bytes.size());
    if (procedural->dirty != MeshDirty::All) {
        procedural->dirty = MeshDirty::Vertices;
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
    case MeshRendererSelector::SET_ENABLED:
        return EnabledOf(mesh, call);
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
    case MeshRendererSelector::GET_VERTICES:
    case MeshRendererSelector::GET_INDICES:
        return ReadMeshGeometry(call, mesh);
    case MeshRendererSelector::REPLACE_GEOMETRY:
        return ReplaceMeshGeometry(call);
    case MeshRendererSelector::UPDATE_VERTICES:
        return UpdateMeshVertices(call);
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
        return Status::INVALID_ARGUMENT;
    }
}

/// @brief MeshRenderer のサービス。変更に成功したら描画入力のキャッシュを無効にする。
Status RunMeshRenderer(const RenderCall& call)
{
    auto* const ownerScene = call.target.GetScene();
    const auto ownerId = call.target.GetID();
    MeshRenderer* mesh = nullptr;
    const Status entered = Enter(call, ManagedNativeComponentKind::MESH_RENDERER, mesh);
    if (entered != Status::OK) {
        return entered;
    }
    const Status status = RunMeshSelector(call, *mesh);
    if (status == Status::OK && !call.read) {
        InvalidateCachedMeshInputs(*ownerScene, ownerId);
    }
    return status;
}

/// op から、その op の描画 Component サービスを実行する関数への表。
using RenderHandler = Status (*)(const RenderCall&);
struct RenderRoute {
    ManagedBridgeOp op;      ///< 要求の op。
    RenderHandler handler;   ///< Component を引いてから selector ごとの処理を行う関数。
};
constexpr RenderRoute RENDER_ROUTES[] = {
    {ManagedBridgeOp::SERVICE_INSTANCES, &RunInstancedMesh},
    {ManagedBridgeOp::SERVICE_LINE, &RunLineRenderer},
    {ManagedBridgeOp::SERVICE_SPRITE, &RunSpriteRenderer},
    {ManagedBridgeOp::SERVICE_SORTING_GROUP, &RunSortingGroup},
    {ManagedBridgeOp::SERVICE_TRAIL, &RunTrailRenderer},
    {ManagedBridgeOp::SERVICE_MESH_TRAIL, &RunMeshTrail},
    {ManagedBridgeOp::SERVICE_MESH, &RunMeshRenderer},
    {ManagedBridgeOp::SERVICE_SKINNED_MESH, &RunSkinnedMeshRenderer},
};

} // namespace

ManagedBridgeStatus RunRenderComponentServices(const ManagedServiceCall& serviceCall, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = serviceCall.request;
    if (!serviceCall.target.IsValid() || serviceCall.target.GetScene() != &serviceCall.scene) {
        return Status::NOT_FOUND;
    }
    const auto hasNul = [](const auto& value) { return value.find('\0') != std::string::npos; };
    if (serviceCall.related || request.flags > 1
        || !std::all_of(serviceCall.values.begin(), serviceCall.values.end(), [](float value) { return std::isfinite(value); })
        || std::any_of(serviceCall.text.begin(), serviceCall.text.end(), hasNul)) {
        return Status::INVALID_ARGUMENT;
    }
    ManagedServiceResult out;
    const RenderCall call{serviceCall.view, serviceCall.target, request, request.flags == 1, serviceCall.integer,
        serviceCall.values, serviceCall.text, out};
    const auto route = std::find_if(std::begin(RENDER_ROUTES), std::end(RENDER_ROUTES),
        [&](const RenderRoute& entry) { return entry.op == request.op; });
    if (route == std::end(RENDER_ROUTES)) {
        return Status::UNSUPPORTED;
    }
    const Status status = route->handler(call);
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
