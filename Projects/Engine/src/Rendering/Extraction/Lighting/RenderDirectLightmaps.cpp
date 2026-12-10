/// @file    RenderDirectLightmaps.cpp
/// @brief   直接照度アセットの有効性を確認し Deferred 描画に束縛する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#include "RenderDirectLightmaps.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Rendering/Extraction/Lighting/SceneLightmapInputs.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <optional>
#include <unordered_set>

namespace fbzz::scene {
namespace {

constexpr uint32_t MAX_TILE_COUNT = 64;
constexpr uint32_t MAX_EXACT_FLOAT_ID = (1u << 24) - 1u;

struct LightmapTile {
    std::string node; ///< 保存された光源ノードの UUID。
    int64_t signature = 0; ///< 光源のワールド姿勢と照度設定のハッシュ。
    uint32_t tile = 0; ///< 対応する DDS アトラス内の行優先タイル番号。
    math::Vector3 position; ///< ベイク時に保存した光源のワールド位置 [m]。
    math::Vector3 direction; ///< ベイク時に保存したスポットのワールド照射方向。
};

std::optional<math::Vector3> ReadVector(const toml::node_view<const toml::node>& input)
{
    const auto* values = input.as_array();
    if (!values || values->size() != 3) {
        return std::nullopt;
    }
    const auto x = (*values)[0].value<float>();
    const auto y = (*values)[1].value<float>();
    const auto z = (*values)[2].value<float>();
    if (!x || !y || !z) {
        return std::nullopt;
    }
    return math::Vector3{*x, *y, *z};
}

struct LightmapManifest {
    std::string receiver; ///< 対応する受光ノードの UUID。
    std::string atlas; ///< 線形 DDS のアセット参照。
    int64_t receiverSignature = 0; ///< 受光面のワールド形状・法線・UV2 のハッシュ。
    int64_t occluderSignature = 0; ///< 静的遮蔽物のワールド三角形のハッシュ。
    uint32_t resolution = 0; ///< 1 タイルの一辺 [texel]。
    uint32_t columns = 0; ///< DDS の横方向のタイル数。
    uint32_t rows = 0; ///< DDS の縦方向のタイル数。
    std::vector<LightmapTile> lights; ///< 受光面に対して照度を焼いた光源とタイル。
    std::vector<std::string> occluders; ///< 再照合する静的遮蔽物の UUID。ベイクと同順。
};

/// @brief 対応表の受光ノード・アトラス・解像度・タイル数が使える範囲か。
bool HasValidManifestLayout(const LightmapManifest& manifest)
{
    return !manifest.receiver.empty() && !manifest.atlas.empty()
        && std::has_single_bit(manifest.resolution) && manifest.resolution >= 16 && manifest.resolution <= 2048
        && manifest.columns != 0 && manifest.columns <= MAX_TILE_COUNT
        && manifest.rows != 0 && manifest.rows <= MAX_TILE_COUNT;
}

/// @brief [[lights]] を読み、ID とタイル番号の重複・範囲外を弾く。
bool ReadManifestLights(const toml::array& lights, LightmapManifest& manifest)
{
    std::unordered_set<std::string> lightIds;
    std::unordered_set<uint32_t> tileIndices;
    for (const auto& light : lights) {
        const auto* table = light.as_table();
        if (!table) {
            return false;
        }
        const auto id = (*table)["node"].value_or(std::string{});
        const auto signature = (*table)["signature"].value<int64_t>();
        const auto tile = (*table)["tile"].value<uint32_t>();
        const auto position = ReadVector((*table)["position"]);
        const auto direction = ReadVector((*table)["direction"]);
        if (id.empty() || !signature || !tile || !position || !direction || *tile >= manifest.columns * manifest.rows
            || !lightIds.insert(id).second || !tileIndices.insert(*tile).second) {
            return false;
        }
        manifest.lights.push_back({id, *signature, *tile, *position, *direction});
    }
    return true;
}

/// @brief 静的遮蔽物の UUID 一覧を読む。空の ID は不正。
bool ReadManifestOccluders(const toml::array& occluders, LightmapManifest& manifest)
{
    for (const auto& entry : occluders) {
        const auto id = entry.value_or(std::string{});
        if (id.empty()) {
            return false;
        }
        manifest.occluders.push_back(id);
    }
    return true;
}

std::optional<LightmapManifest> ReadManifest(const std::string& path)
{
    std::string text;
    if (!util::file_io::ReadText(path, text) || text.size() > 1024 * 1024) {
        return std::nullopt;
    }
    const auto document = toml::parse(text, path);
    if (!document || document["version"].value<int64_t>() != 1) {
        return std::nullopt;
    }
    const auto receiverSignature = document["receiverSignature"].value<int64_t>();
    const auto occluderSignature = document["occluderSignature"].value<int64_t>();
    const auto* lights = document["lights"].as_array();
    const auto* occluders = document["occluders"].as_array();
    LightmapManifest manifest;
    manifest.receiver = document["receiver"].value_or(std::string{});
    manifest.atlas = document["atlas"].value_or(std::string{});
    manifest.resolution = document["resolution"].value_or(0u);
    manifest.columns = document["columns"].value_or(0u);
    manifest.rows = document["rows"].value_or(0u);
    if (!HasValidManifestLayout(manifest) || !receiverSignature || !occluderSignature
        || !lights || lights->empty() || lights->size() > MAX_TILE_COUNT || !occluders) {
        return std::nullopt;
    }
    manifest.receiverSignature = *receiverSignature;
    manifest.occluderSignature = *occluderSignature;
    if (!ReadManifestLights(*lights, manifest) || !ReadManifestOccluders(*occluders, manifest)) {
        return std::nullopt;
    }
    return manifest;
}

} // namespace

struct DirectLightmapRuntime {
    std::string m_path; ///< このキャッシュを生成した対応表の絶対パス。
    std::filesystem::file_time_type m_writeTime; ///< 対応表の再読み込みを判断する最終更新日時。
    std::optional<LightmapManifest> m_manifest; ///< 解析・検証した照度アセットの定義。
    uint64_t m_meshRevision = 0; ///< 受光面の入力を照合したときの CPU メッシュ版。
    std::array<float, 16> m_world{}; ///< 最後に UV2 と一緒に照合したワールド行列。
    bool m_receiverValid = false; ///< 受光メッシュと UV2 がアセットに一致した場合に true。
    renderer::OwnedResource<renderer::StructuredBufferTag> m_uv2; ///< 頂点順の UV2 データを保持する SRV。
    std::string_view m_status; ///< 前回報告した照合結果。状態が変わったときにだけ通知する。
};

namespace {

std::shared_ptr<DirectLightmapRuntime> GetRuntime(MeshRenderer& component)
{
    const auto path = asset::AssetManager::ResolveAssetPath(component.directLightmap);
    std::error_code error;
    const auto writeTime = std::filesystem::last_write_time(util::path_util::FromUtf8(path), error);
    if (error) {
        component.lightmapRuntime.reset();
        return {};
    }
    auto& runtime = component.lightmapRuntime;
    if (!runtime || runtime->m_path != path || runtime->m_writeTime != writeTime) {
        runtime = std::make_shared<DirectLightmapRuntime>();
        runtime->m_path = path;
        runtime->m_writeTime = writeTime;
        runtime->m_manifest = ReadManifest(path);
    }
    return runtime;
}

void ReportBinding(DirectLightmapRuntime& runtime, const GameObject& owner, std::string_view status)
{
    if (status != runtime.m_status) {
        runtime.m_status = status;
        FBZZ_LOG_INFO("DirectLightmap [%s]: %.*s", owner.name.c_str(),
            static_cast<int>(status.size()), status.data());
    }
}

bool BindReceiver(renderer::ResourceManager& resources, GameObject& owner,
    MeshRenderer& component, DirectLightmapRuntime& runtime)
{
    const auto world = owner.transform.GetWorldMatrix();
    std::array<float, 16> elements{};
    for (size_t row = 0; row < 4; ++row) {
        std::copy_n(world.m[row], 4, elements.begin() + row * 4);
    }
    const auto meshRevision = component.mesh->CpuGeometryRevision();
    if (meshRevision != runtime.m_meshRevision || elements != runtime.m_world) {
        // 受光形状または姿勢が変わったフレームでだけ、UV2 の照合と GPU バッファの再作成を行う。
        runtime.m_meshRevision = meshRevision;
        runtime.m_world = elements;
        std::vector<asset::LightmapVertex> vertices;
        std::vector<uint32_t> indices;
        runtime.m_receiverValid = CaptureLightmapReceiver(owner, vertices, indices)
            && LightmapReceiverSignature(vertices, indices) == runtime.m_manifest->receiverSignature;
        runtime.m_uv2.Reset();
    }
    if (!runtime.m_receiverValid) {
        return false;
    }
    if (!resources.Get(runtime.m_uv2.Get())) {
        const auto& uvs = component.mesh->cpuLightmapUvs;
        runtime.m_uv2.Reset(resources.Buffers().CreateGpuLocalStructured(
            uvs.data(), static_cast<uint32_t>(uvs.size()), sizeof(uvs.front())));
    }
    return runtime.m_uv2.IsValid();
}

std::vector<math::Vector4> ResolveTiles(const RenderViewInputs& context, const LightmapManifest& manifest)
{
    // 影の入力が古くなれば静的照度を戻し、ライトの変更はそのタイルだけを無効にする。
    std::vector<asset::LightmapTriangle> blockers;
    for (const auto& id : manifest.occluders) {
        auto* occluder = context.scene.FindByGuid(id);
        if (!occluder || !AppendLightmapOccluder(*occluder, blockers)) {
            return {};
        }
    }
    if (LightmapOccluderSignature(blockers) != manifest.occluderSignature) {
        return {};
    }
    std::vector<math::Vector4> tiles;
    for (const auto& tile : manifest.lights) {
        auto* owner = context.scene.FindByGuid(tile.node);
        asset::LightmapLight light{};
        if (!owner || owner->GetID().index >= MAX_EXACT_FLOAT_ID || !CaptureLightmapLight(*owner, light)
            || light.intensity <= 0.0f
            || !MatchesLightmapLightSource(light, tile.position, tile.direction, tile.signature)) {
            continue;
        }
        tiles.push_back({static_cast<float>(owner->GetID().index + 1u),
            static_cast<float>(tile.tile % manifest.columns), static_cast<float>(tile.tile / manifest.columns), light.intensity});
    }
    return tiles;
}

} // namespace

void CollectDirectLightmapInputs(const RenderViewInputs& context, const renderer::MeshRenderInputs& meshes,
    renderer::LightingRenderInputs& lighting)
{
    lighting.directLightmaps.clear();
    if (!context.settings.UsesGBuffer()) {
        return;
    }
    const auto objects = meshes.Objects();
    for (uint32_t index = 0; index < objects.size(); ++index) {
        const auto& object = objects[index];
        if (object.skinned || object.itemCount != 1 || object.leafWindBoundsPadding != 0.0f || object.lodDither != 0.0f) {
            continue;
        }
        auto* owner = context.scene.GetGameObject({object.sourceIndex, object.sourceGeneration});
        auto* mesh = owner ? owner->GetComponent<MeshRenderer>() : nullptr;
        if (!mesh || !mesh->mesh || mesh->directLightmap.empty()) {
            continue;
        }
        auto runtime = GetRuntime(*mesh);
        if (!runtime) {
            continue;
        }
        if (!runtime->m_manifest || runtime->m_manifest->receiver != owner->instanceId) {
            ReportBinding(*runtime, *owner, "manifest or receiver identity invalid");
            continue;
        }
        if (!BindReceiver(context.resources, *owner, *mesh, *runtime)) {
            ReportBinding(*runtime, *owner, "receiver geometry or UV2 changed");
            continue;
        }
        const auto& manifest = *runtime->m_manifest;
        auto tiles = ResolveTiles(context, manifest);
        if (tiles.empty()) {
            ReportBinding(*runtime, *owner, "light or static occluder inputs changed");
            continue;
        }
        const auto atlasPath = asset::AssetManager::ResolveAssetPath(manifest.atlas);
        if (!util::file_io::Exists(atlasPath)) {
            ReportBinding(*runtime, *owner, "atlas missing");
            continue;
        }
        const auto atlas = context.resources.Textures().Load(atlasPath);
        const auto* texture = context.resources.Get(atlas);
        if (!texture || texture->GetWidth() != manifest.resolution * manifest.columns
            || texture->GetHeight() != manifest.resolution * manifest.rows) {
            ReportBinding(*runtime, *owner, "atlas unavailable or layout differs");
            continue;
        }
        ReportBinding(*runtime, *owner, "ready");
        lighting.directLightmaps.push_back({index, manifest.resolution, manifest.columns, manifest.rows,
            runtime->m_uv2.Get(), std::move(tiles), atlas, runtime});
    }
}

} // namespace fbzz::scene
