/// @file    AssetManager.cpp
/// @brief   アセットロード・キャッシュ管理。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @brief Load<T>() はヘッダーでインライン化し、ここでは型ごとの特殊化と Init を実装する。
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/PlayAssetLoadScope.hpp>
#include <Engine/Asset/Streaming/CellAssetStreaming.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/ExternalCallbackBoundary.hpp>
#include "Model/BundledModel.hpp"
#include "Streaming/ModelStreamChannel.hpp"
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Animation/Clips/AnimationImporter.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include "AssetManagerState.hpp"
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerImporter.hpp>
#include <Engine/Asset/Animation/Sequences/SequenceAsset.hpp>
#include <Engine/Asset/Animation/Sequences/SequenceImporter.hpp>
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Asset/Model/Format/FzVertexCompat.hpp>
#include <Engine/Asset/Lighting/IblAsset.hpp>
#include <Engine/Asset/Lighting/IblImporter.hpp>
#include <Engine/Asset/Texture/ImageImporter.hpp>
#include <Engine/Asset/Material/MatAssetImporter.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Model/Import/ModelAssetImporter.hpp>
#include <Engine/Asset/Model/Import/ModelImporter.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialImporter.hpp>
#include <Engine/Asset/Physics/ClothImporter.hpp>
#include <Engine/Asset/Material/FiberPaintAsset.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveImporter.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldImporter.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/Animation/Rig/SkeletonImporter.hpp>
#include <Engine/Asset/Terrain/TerrainAsset.hpp>
#include <Engine/Asset/Terrain/TerrainImporter.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Streaming/TextureStreamChannel.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Engine/Asset/Material/ShaderCapabilities.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Util/Files/EngineAssetPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/PackageUserData.hpp>
#include <Core/Logger/Logger.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::asset {

namespace {

/// @brief SDKのEngine assetsはプロジェクト外に一つだけ保持する。探索そのものは
/// @brief util::EngineAssetRoot が持ち、シェーダーのパス解決と同じ結果を共有する。
std::string DiscoverEngineAssetRoot()
{
    return util::path_util::ToUtf8(util::EngineAssetRoot());
}

/// @brief 壊れた guid 参照は解決のたびに (= 毎フレーム) 通るため、同じ参照は 1 度だけ報告する。
/// @note Console のリングバッファは 512 件しかなく、1 件が毎フレーム流れると他のログを
/// @note 押し出して「エラーが出ている」こと自体が見えなくなる。
std::unordered_set<std::string>& BrokenRefReports()
{
    return detail::GetAssetManagerState().brokenRefReports;
}

bool ShouldReportBrokenRef(const std::string& ref)
{
    return BrokenRefReports().insert(ref).second;
}

std::unique_ptr<Model> BuildBundledModelImpl(std::unique_ptr<ModelAsset> asset)
{
    if (!asset || asset->lods.empty()) {
        return nullptr;
    }

    auto model = std::make_unique<Model>();
    LodLevel& lod0 = asset->lods[0];
    model->meshes.reserve(lod0.submeshes.size());
    model->materials.reserve(lod0.submeshes.size());

    // submesh の添字 → model->meshes の添字。下のループは mesh を持たない submesh を
    // 飛ばすため、ModelNode::meshIndices (submesh 基準) をそのまま使うと 1 個ずれた
    // メッシュを指す (ノードが別の部位を描く、という静かな壊れ方になる)。
    constexpr uint32_t kDropped = UINT32_MAX;
    std::vector<uint32_t> submeshToMesh(lod0.submeshes.size(), kDropped);

    for (size_t si = 0; si < lod0.submeshes.size(); ++si) {
        SubmeshEntry& submesh = lod0.submeshes[si];
        if (!submesh.mesh) {
            continue;
        }

        // Model は所有するメッシュ列を返す表現なので、.fzasset の LOD0 だけを移譲し、
        // マテリアルは別アセット束縛までの既定値で埋める。
        submeshToMesh[si] = static_cast<uint32_t>(model->meshes.size());
        model->meshes.push_back(std::move(submesh.mesh));
        model->materials.push_back(std::make_unique<renderer::Material>());
    }

    model->skeleton = std::move(asset->skeleton);

    // ノード階層を meshes の添字系へ張り替えて引き継ぐ。
    model->nodes.reserve(asset->nodes.size());
    for (const ModelNode& source : asset->nodes) {
        ModelNode node = source;
        node.meshIndices.clear();
        for (const uint32_t submeshIndex : source.meshIndices) {
            if (submeshIndex >= submeshToMesh.size()) {
                continue;
            }
            const uint32_t meshIndex = submeshToMesh[submeshIndex];
            if (meshIndex != kDropped) {
                node.meshIndices.push_back(meshIndex);
            }
        }
        model->nodes.push_back(std::move(node));
    }
    model->rootNodeIndex       = asset->nodes.empty() ? -1 : asset->rootNodeIndex;
    model->nodeTransformsBaked = asset->nodeTransformsBaked;

    // ベイクが v3 以前でノード情報が無い場合は、全メッシュを担当する
    // ルート 1 個として表現する。配置側にノード有無の分岐を書かせない。
    if (model->nodes.empty() && !model->meshes.empty()) {
        ModelNode root;
        root.name = "Mesh";
        root.meshIndices.reserve(model->meshes.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(model->meshes.size()); ++i) {
            root.meshIndices.push_back(i);
        }
        model->nodes.push_back(std::move(root));
        model->rootNodeIndex       = 0;
        model->nodeTransformsBaked = true;
    }

    return model;
}

/// @brief .mesh のヘッダーを読み、マジック・版・UV2 の組み合わせを検証する。
/// @param[in,out] reader 先頭から読むリーダー。
/// @param[in] absPath ログに出すファイルパス。
/// @param[out] hdr 読んだヘッダー。
/// @return 有効なら true。
bool ReadFzMeshHeader(BinaryReader& reader, const std::string& absPath, FzMeshHeader& hdr)
{
    if (!reader.Read(hdr) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'M' || hdr.magic[3] != 'H') {
        FBZZ_LOG_ERROR("AssetManager: bad .mesh magic [%s]", absPath.c_str());
        return false;
    }
    if (hdr.version == 0 || hdr.version > FZMESH_VERSION
        || hdr.vertexCount == 0 || hdr.indexCount == 0) {
        FBZZ_LOG_ERROR("AssetManager: unsupported .mesh header version=%u vertices=%u indices=%u [%s]",
                       hdr.version, hdr.vertexCount, hdr.indexCount, absPath.c_str());
        return false;
    }
    const bool hasLightmapUvs = (hdr.flags & FZMESH_FLAG_UV2) != 0u;
    const bool skinned = (hdr.flags & FZMESH_FLAG_SKINNED) != 0u;
    if (hasLightmapUvs && (skinned || hdr.version != FZMESH_VERSION)) {
        FBZZ_LOG_ERROR("AssetManager: invalid .mesh UV2 header [%s]", absPath.c_str());
        return false;
    }
    return true;
}

/// @brief .mesh の頂点を読み、スキン付きか静的かに合わせて頂点バッファを作る。
/// @param[in,out] reader ヘッダーの直後まで読んだリーダー。
/// @param[in] hdr ヘッダー。
/// @param[in] absPath ログに出すファイルパス。
/// @param[in,out] resources バッファを作るリソース管理。
/// @param[in,out] mesh 頂点と頂点バッファの書き込み先。
/// @return 読めたら true。
bool ReadFzMeshVertices(BinaryReader& reader, const FzMeshHeader& hdr, const std::string& absPath,
                        renderer::ResourceManager& resources, renderer::Mesh& mesh)
{
    const bool hasVertexColor = hdr.version >= FZMESH_VERSION_VERTEX_COLOR;
    if (mesh.isSkinned) {
        mesh.cpuSkinnedVertices.resize(hdr.vertexCount);
        if (!reader.ReadBytes(mesh.cpuSkinnedVertices.data(),
                              hdr.vertexCount * sizeof(renderer::SkinnedVertex))) {
            FBZZ_LOG_ERROR("AssetManager: truncated .mesh skinned vertices [%s]", absPath.c_str());
            return false;
        }
        mesh.vertexBuffer = resources.Buffers().CreateVertex(
            mesh.cpuSkinnedVertices.data(),
            mesh.cpuSkinnedVertices.size() * sizeof(renderer::SkinnedVertex),
            sizeof(renderer::SkinnedVertex));
        return true;
    }
    if (!ReadStaticVertices(reader, hdr.vertexCount, hasVertexColor, mesh.cpuVertices)) {
        FBZZ_LOG_ERROR("AssetManager: truncated .mesh vertices [%s]", absPath.c_str());
        return false;
    }
    mesh.vertexBuffer = resources.Buffers().CreateVertex(
        mesh.cpuVertices.data(),
        mesh.cpuVertices.size() * sizeof(renderer::Vertex),
        sizeof(renderer::Vertex));
    return true;
}

/// @brief .mesh のインデックスと任意の UV2 を読み、インデックスバッファと境界を仕上げる。
/// @param[in,out] reader 頂点の直後まで読んだリーダー。
/// @param[in] hdr ヘッダー。
/// @param[in] absPath ログに出すファイルパス。
/// @param[in,out] resources バッファを作るリソース管理。
/// @param[in,out] mesh インデックスなどの書き込み先。
/// @return 読めたら true。
bool ReadFzMeshIndices(BinaryReader& reader, const FzMeshHeader& hdr, const std::string& absPath,
                       renderer::ResourceManager& resources, renderer::Mesh& mesh)
{
    mesh.cpuIndices.resize(hdr.indexCount);
    if (!reader.ReadBytes(mesh.cpuIndices.data(), hdr.indexCount * sizeof(uint32_t))) {
        FBZZ_LOG_ERROR("AssetManager: truncated .mesh indices [%s]", absPath.c_str());
        return false;
    }
    // UV2 は別配列で保持し、既存の頂点ストライドと通常の材質 UV を保つ。
    if ((hdr.flags & FZMESH_FLAG_UV2) != 0u) {
        mesh.cpuLightmapUvs.resize(hdr.vertexCount);
        if (!reader.ReadBytes(mesh.cpuLightmapUvs.data(), mesh.cpuLightmapUvs.size() * sizeof(math::Vector2))) {
            FBZZ_LOG_WARN("AssetManager: truncated .mesh UV2, using the original material UV [%s]", absPath.c_str());
            mesh.cpuLightmapUvs.clear();
        }
    }
    mesh.indexBuffer = resources.Buffers().CreateIndex(mesh.cpuIndices.data(), hdr.indexCount);
    // ヘッダーは球しか持たないので AABB だけ頂点から補う (遮蔽者に使えるかの判定材料)。
    mesh.ComputeBoundsExtents();
    mesh.PublishCpuGeometry();
    return true;
}

std::unique_ptr<Model> LoadFzMeshModel(
    const std::string& absPath,
    renderer::ResourceManager& resources)
{
    BinaryReader reader;
    if (!reader.Open(absPath)) {
        FBZZ_LOG_ERROR("AssetManager: cannot open .mesh [%s]", absPath.c_str());
        return nullptr;
    }

    FzMeshHeader hdr{};
    if (!ReadFzMeshHeader(reader, absPath, hdr)) {
        return nullptr;
    }

    auto mesh = std::make_unique<renderer::Mesh>();
    mesh->vertexCount = hdr.vertexCount;
    mesh->indexCount = hdr.indexCount;
    mesh->boundsCenter = { hdr.boundsCenter[0], hdr.boundsCenter[1], hdr.boundsCenter[2] };
    mesh->boundsRadius = hdr.boundsRadius;
    mesh->isSkinned = (hdr.flags & FZMESH_FLAG_SKINNED) != 0u;
    if (!ReadFzMeshVertices(reader, hdr, absPath, resources, *mesh)
        || !ReadFzMeshIndices(reader, hdr, absPath, resources, *mesh)) {
        return nullptr;
    }

    auto model = std::make_unique<Model>();
    model->meshes.push_back(std::move(mesh));
    model->materials.push_back(std::make_unique<renderer::Material>());

    // .mesh は単一メッシュを結合済みで持つ形式なので、階層は常にルート 1 個。
    // 配置側にノード有無の分岐を持たせないため、その 1 個を明示的に作る。
    ModelNode root;
    root.name = util::path_util::ToUtf8(
        util::path_util::FromUtf8(absPath).stem());
    if (root.name.empty()) {
        root.name = "Mesh";
    }
    root.meshIndices.push_back(0u);
    model->nodes.push_back(std::move(root));
    model->rootNodeIndex = 0;
    return model;
}

/// @brief TextureStore::Load は AssetManager::Init より前にも呼ばれうるため、
/// @brief Init ではなく DLL ロード時に差し込む。Init に置くとその間だけ解決規則が変わる。
[[maybe_unused]] const bool g_assetPathServiceInstalled = [] {
    renderer::AssetPathService service{};
    service.resolveShaderCapabilities = ResolveShaderCapabilities;
    service.resolveAssetPath = [](const std::string& path) {
        return AssetManager::ResolveAssetPath(path);
    };
    service.resolveTextureSource = [](std::string_view texturePath, std::string& outSourcePath) {
        return TexDescSerializer::ResolveSourcePath(texturePath, outSourcePath);
    };
    service.normalizeTextureKey = [](std::string_view reference, std::string& outTexturePath) {
        std::string spriteName;
        (void)ParseSpriteReference(reference, outTexturePath, spriteName);
    };
    service.resolveTextureMipSettings = [](std::string_view sourcePath) {
        TextureImportSettings settings = DefaultSettingsForType(GuessTextureType(sourcePath));
        (void)GetCachedTextureImportSettings(sourcePath, settings);
        return renderer::TextureMipSettings{settings.mipmaps, settings.srgb};
    };
    renderer::SetAssetPathService(service);
    return true;
}();

} // namespace

/// @name 状態の入口

namespace detail {

AssetManagerState& GetAssetManagerState() noexcept
{
    static AssetManagerState state;
    return state;
}

} // namespace detail

namespace {
/// @brief 全状態への短縮入口。状態の実体と各フィールドの意味は AssetManagerState.hpp にある。
inline detail::AssetManagerState& Mgr() noexcept
{
    return detail::GetAssetManagerState();
}
} // namespace

/// @name 速度場アセットの寿命通知

void AssetManager::SetVectorFieldObserver(const VectorFieldObserver& observer)
{
    Mgr().vectorFieldObserver = observer;
}

/// @name DLL 境界ヘルパー

bool AssetManager::S_init() noexcept
{
    return Mgr().initialized;
}
const std::string& AssetManager::S_base() noexcept
{
    return Mgr().basePath;
}
renderer::ResourceManager* AssetManager::S_res() noexcept
{
    return Mgr().resources;
}

/// @name パスユーティリティ

std::string AssetManager::Normalize(const std::string& path)
{
    std::string r = path;
    std::replace(r.begin(), r.end(), '\\', '/');
    return r;
}

static bool StartsWithCI(const std::string& s, const char* prefix)
{
    for (size_t i = 0; prefix[i]; ++i) {
        if (i >= s.size()) {
            return false;
        }
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

static bool IsAbsPath(const std::string& p)
{
    if (p.empty()) {
        return false;
    }
    if (p[0] == '/') {
        return true;
    }
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) &&
           p[1] == ':' && p[2] == '/';
}

std::string AssetManager::CacheKey(const std::string& path)
{
    const std::string key = Normalize(path);
    if (key.empty()) {
        return key;
    }
    const std::string logical = AssetDatabase::IsGuidRef(key)
        ? AssetDatabase::PathFromGuid(AssetDatabase::GuidFromRef(key)) : key;
    if (logical.empty()) {
        return key;
    }
    // GUID の論理パスも同じ解決経路へ通し、Library の派生物と Engine assets の fallback を共有する。
    const std::string resolved = ResolvePath(Normalize(logical), S_base());
    if (resolved.empty()) {
        return key;
    }
    std::error_code error;
    const auto absolute = std::filesystem::absolute(util::path_util::FromUtf8(resolved), error);
    if (error) {
        return key;
    }
    const auto fold = [](std::string value) {
        for (char& character : value) {
            if (character == '\\') {
                character = '/';
            }
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }
        return value;
    };
    const std::string canonical = fold(util::path_util::ToUtf8(absolute.lexically_normal()));
    const auto rootPath = std::filesystem::absolute(util::path_util::FromUtf8(S_base()), error);
    if (error) {
        return canonical;
    }
    std::string root = fold(util::path_util::ToUtf8(rootPath.lexically_normal()));
    if (!root.empty() && root.back() != '/') {
        root += '/';
    }
    return canonical.starts_with(root) ? "Assets/" + canonical.substr(root.size()) : canonical;
}

static bool EndsWithCI(const std::string& s, const char* suffix)
{
    const size_t n = std::strlen(suffix);
    if (s.size() < n) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

/// @brief import 生成物 (baked) の拡張子か。これらは Assets ではなく Library/Baked に置かれる。
/// @note .anim を含めるのは、クリップが FBX から毎回焼き直される派生物で、編集対象の設定
/// @note (Loop Time 等) が原本の .fbx.meta 側にあるため。Assets に置くと 1 モデルにつき
/// @note 数十ファイルがブラウザーを埋める (取り出したい場合は Extract で複製、新 GUID が
/// @note 振られる)。.mat を含めても手作りマテリアルは壊れない。LibraryBakedPath は
/// @note 「パッケージ規約 (Foo/ の隣に原本 Foo.fbx)」が成立しない限り空を返すため、
/// @note Assets/Materials/*.mat のような手作りはここで必ず外れ、上の "Assets 優先" 分岐でも守られる。
static bool IsBakedModelExt(const std::string& key)
{
    switch (ClassifyAssetPath(key)) {
    case AssetKind::BakedModel:
    case AssetKind::Mesh:
    case AssetKind::Skeleton:
    case AssetKind::Animation:
    case AssetKind::Material:
        return true;
    default:
        return false;
    }
}

/// @brief Extract で Assets 側へ取り出せる生成物か。取り出した実体があればそちらを優先する。
/// @brief 画像は "textures/" 配下に居るときだけ生成物なので、拡張子だけでは判定しない
/// @brief (手持ちのテクスチャまで Library を探しに行かせない)。
static bool IsExtractableBaked(const std::string& key)
{
    const AssetKind kind = ClassifyAssetPath(key);
    return kind == AssetKind::Animation || kind == AssetKind::Material || IsImageSourceKind(kind);
}

/// @brief 論理パス → 物理パス `<projectRoot>/Library/Baked/<fbx-guid>/[anims/]<file>`。
/// @note 扱う 2 形: `<dir>/Foo/Foo.fzasset` → `Library/Baked/<guid>/Foo.fzasset`、
/// @note `<dir>/Foo/anims/Idle.anim` → `Library/Baked/<guid>/anims/Idle.anim`。パッケージ規約
/// @note (Foo/ の隣に原本 Foo.fbx) から fbx を特定し、その guid でキャッシュを引く。fbx が
/// @note 存在しない / basePath が `Assets/` で終わらない場合は空を返す (呼び出し側がフォールバック)。
static std::string LibraryBakedPath(const std::string& absPath, const std::string& basePath)
{
    namespace fs = std::filesystem;
    if (!EndsWithCI(basePath, "assets/")) {
        return {};
    }

    const fs::path p = util::path_util::FromUtf8(absPath);
    fs::path pkgDir  = p.parent_path();

    // anims/ と materials/ は 1 階層深い。Library 側でも同じサブディレクトリを維持することで、
    // 同名クリップ・同名マテリアルを持つ別モデルどうしがぶつからない。
    std::string subDir;
    {
        std::string leaf = util::path_util::ToUtf8(pkgDir.filename());
        std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (leaf == "anims" || leaf == "materials" || leaf == "textures") {
            subDir = leaf + "/";
            pkgDir = pkgDir.parent_path();
        }
    }

    const std::string pkg  = util::path_util::ToUtf8(pkgDir.filename());
    std::string guid;
    for (const auto extension : asset::MODEL_SOURCE_EXTENSIONS) {
        const fs::path source = pkgDir.parent_path() / (pkg + std::string(extension));
        guid = AssetDatabase::TryGetGuidFromPath(util::path_util::ToUtf8(source));
        if (!guid.empty()) {
            break;
        }
    }
    if (guid.empty()) {
        return {};
    }

    // "assets/" を除去
    const std::string projectRoot = basePath.substr(0, basePath.size() - 7);
    return projectRoot + "Library/Baked/" + guid + "/" + subDir +
           util::path_util::ToUtf8(p.filename());
}

/// @brief モデル原本 の恒久 GUID から Library/Baked 内のモデルコンテナを引く。
/// @note Scene / Component には原本 .fbx を保存し、再生成可能な .fzasset は
/// @note AssetBrowser や Inspector に露出しない内部キャッシュとして扱う。
static std::string LibraryBakedModelPathFromFbx(const std::string& fbxAbsPath, const std::string& basePath)
{
    namespace fs = std::filesystem;
    if (!EndsWithCI(basePath, "assets/")) {
        return {};
    }

    const std::string guid = AssetDatabase::TryGetGuidFromPath(fbxAbsPath);
    if (guid.empty()) {
        return {};
    }

    const fs::path fbxPath = util::path_util::FromUtf8(fbxAbsPath);
    // "assets/" を除去
    const std::string projectRoot = basePath.substr(0, basePath.size() - 7);
    return projectRoot + "Library/Baked/" + guid + "/" +
           util::path_util::ToUtf8(fbxPath.stem()) + FZASSET_EXTENSION;
}

static std::string ResolveModelAssetPath(const std::string& key, const std::string& basePath)
{
    namespace fs = std::filesystem;
    if (!asset::IsModelSourcePath(key)) {
        return AssetManager::ResolveAssetPath(key);
    }

    std::string fbxFull;
    if (IsAbsPath(key)) {
        fbxFull = key;
    } else {
        std::string k = key;
        if (StartsWithCI(k, "Assets/")) {
            k = k.substr(7);
        }
        fbxFull = basePath;
        if (!fbxFull.empty() && fbxFull.back() != '/') {
            fbxFull.push_back('/');
        }
        fbxFull += k;
    }

    const std::string lib = LibraryBakedModelPathFromFbx(fbxFull, basePath);
    if (!lib.empty() && util::file_io::Exists(lib)) {
        return lib;
    }

    return fbxFull;
}

namespace {

/// @brief `guid:<32hex>` 参照を AssetDatabase で実パスへ解決する。切れていれば一度だけ報告する。
/// @param[in] key `guid:` 参照。
/// @return 解決した実パス。見つからなければ空。
std::string ResolveGuidReferencePath(const std::string& key)
{
    // GuidFromRef が併記されたパスヒントとサブアセット接尾辞を落とす。
    std::string p = AssetDatabase::PathFromGuid(AssetDatabase::GuidFromRef(key));
    // 索引を引けても実体が消えていれば参照は切れている。どちらも同じ「パス切れ」として報告する。
    if ((p.empty() || !util::file_io::Exists(p)) && ShouldReportBrokenRef(key)) {
        const std::string hint = AssetDatabase::HintFromRef(key);
        FBZZ_LOG_ERROR("AssetManager: broken guid reference [%s]%s%s",
                       key.c_str(),
                       hint.empty() ? "" : "\n  last known path: ",
                       hint.c_str());
    }
    return p;
}

/// @brief 論理パスを絶対パスにする。絶対パスはそのまま、相対パスは basePath の下へ置く。
/// @param[in] key 論理パスまたは絶対パス。
/// @param[in] basePath 相対パスの基準。
/// @return 絶対化したパス。
std::string MakeLogicalFullPath(const std::string& key, const std::string& basePath)
{
    if (IsAbsPath(key)) {
        return key;
    }
    std::string k = key;
    if (StartsWithCI(k, "Assets/")) {
        k = k.substr(7);
    }
    std::string full = basePath;
    if (!full.empty() && full.back() != '/') {
        full.push_back('/');
    }
    full += k;
    return full;
}

/// @brief 開いたシーンがリネーム前の論理パスを保持していても、AssetDatabase の移動 alias から現在の実体を探す。
/// @param[in] full 絶対化した論理パス。
/// @return 移動後の実パス。追従できなければ空。
std::string FindMovedAssetPath(const std::string& full)
{
    // 開いた Scene / Prefab がリネーム前の論理パスを一時的に保持していても、
    // AssetDatabase の移動 alias から現在の実体へ追従させる。保存時だけ GUID 化
    // できても、リネーム直後のプレビューや Inspector の実体ロードが旧パスのままだと
    // 「参照が切れた」と見えて編集を続けられない。
    if (const std::string movedGuid = AssetDatabase::TryGetGuidFromPath(full);
        !movedGuid.empty()) {
        const std::string movedPath = AssetDatabase::PathFromGuid(movedGuid);
        if (!movedPath.empty() && movedPath != full
            && util::file_io::Exists(movedPath)) {
            return movedPath;
        }
    }
    return {};
}

/// @brief エンジン同梱アセットのフォルダーから key を探す。
/// @param[in] key 論理パス。
/// @return 見つかった実パス。無ければ空。
std::string FindEngineAssetPath(const std::string& key)
{
    if (Mgr().engineBasePath.empty()) {
        return {};
    }
    std::string enginePath = Mgr().engineBasePath;
    if (enginePath.back() != '/') {
        enginePath.push_back('/');
    }
    std::string relative = key;
    if (StartsWithCI(relative, "Assets/")) {
        relative = relative.substr(7);
    }
    enginePath += relative;
    if (util::file_io::Exists(enginePath)) {
        return enginePath;
    }
    return {};
}

} // namespace

std::string AssetManager::ResolvePath(const std::string& key, const std::string& basePath)
{
    // `guid:<32hex>` 参照は AssetDatabase で実パスへ解決する。全ロードがこの一点を
    // 通るため、ここに分岐を置くだけで .mat / .scene / コンポーネントの GUID 参照が
    // エンジン全体で有効になる。
    if (AssetDatabase::IsGuidRef(key)) {
        return ResolveGuidReferencePath(key);
    }

    // まず論理パスを絶対化する (従来と同じ規則)。
    const std::string full = MakeLogicalFullPath(key, basePath);

    // baked 生成物は `Library/Baked/<fbx-guid>/` から解決する。.anim / .mat だけ Assets を
    // 先に見るのは Extract の仕組みのため: これらは AssetBrowser の "Extract to Assets"
    // で Assets 側へ取り出せ、取り出した実体があればそちらが人の編集を受けた正であり
    // Library の再生成物より優先する。取り出していなければ Assets 側が存在しないので
    // そのまま Library へ落ちる。.fzasset / .mesh / .skel は取り出しの対象外なので常に
    // Library が先。
    if (IsBakedModelExt(key) || IsExtractableBaked(key)) {
        if (IsExtractableBaked(key) && util::file_io::Exists(full)) {
            return full;
        }

        const std::string lib = LibraryBakedPath(full, basePath);
        if (!lib.empty() && util::file_io::Exists(lib)) {
            return lib;
        }
    }

    if (const std::string moved = FindMovedAssetPath(full); !moved.empty()) {
        return moved;
    }

    if (IsAbsPath(key)) {
        return key;
    }
    if (util::file_io::Exists(full)) {
        return full;
    }
    if (const std::string enginePath = FindEngineAssetPath(key); !enginePath.empty()) {
        return enginePath;
    }
    if (util::file_io::Exists(key)) {
        return key;
    }
    return full;
}

std::string AssetManager::ResolveAssetPath(const std::string& path)
{
    return ResolvePath(Normalize(path), Mgr().basePath);
}

std::string AssetManager::BakedDirForSource(const std::string& sourceAbsPath)
{
    if (!EndsWithCI(Mgr().basePath, "assets/")) {
        return {};
    }

    const std::string guid = AssetDatabase::TryGetGuidFromPath(Normalize(sourceAbsPath));
    if (guid.empty()) {
        return {};
    }

    const std::string projectRoot = Mgr().basePath.substr(0, Mgr().basePath.size() - 7);
    return projectRoot + "Library/Baked/" + guid;
}

namespace {

/// @brief .mesh / .fzasset / DCC 形式を、メッシュ・マテリアル・クリップを一括保持する
/// @note Model へ組み立てる。
/// @note Model は以前 AssetManager が持つ専用キャッシュから配られていた。ストアと二重に
/// @note キャッシュが並ぶと、ホットリロードと UnloadAll の掃除口が経路ごとに分かれ、片方
/// @note だけ生き残った実体が «直したのに反映されない» を生む。IAssetImporter に寄せることで
/// @note Load<T> / ReloadPath / FlushFailed が 1 本で済む。absPath は LoadFromStore が
/// @note ResolveModelAssetPath を通した後の実パスで、.fbx はここへ来る時点で Library/Baked の
/// @note .fzasset へ寄っている。
class BundledModelImporter final : public IAssetImporter<Model> {
public:
    [[nodiscard]] std::unique_ptr<Model> Import(
        const std::string&         absPath,
        renderer::ResourceManager* resources) override
    {
        if (!resources) {
            return nullptr;
        }

        if (EndsWithCI(absPath, ".mesh")) {
            return LoadFzMeshModel(absPath, *resources);
        }

        if (EndsWithCI(absPath, FZASSET_EXTENSION) || asset::IsModelSourcePath(absPath)) {
            ModelAssetImporter importer;
            return BuildBundledModelImpl(importer.Import(absPath, resources));
        }
        return ModelImporter::Import(absPath, *resources);
    }
};

} // namespace

std::unique_ptr<Model> detail::BuildBundledModel(std::unique_ptr<ModelAsset> asset)
{
    return BuildBundledModelImpl(std::move(asset));
}

namespace {

/// @note 同期ストアと同じメインスレッドで管理する。Play の最中もスコープ外の Editor 操作には固定を残す。
thread_local bool s_playLoads = false;
thread_local bool s_hasPlayPins = false;

template<typename T>
constexpr bool PLAY_DRAW_ASSET = std::is_same_v<T, Model> || std::is_same_v<T, ModelAsset>
    || std::is_same_v<T, MaterialAsset> || std::is_same_v<T, TextureAsset>;

struct PlayPin {
    std::string key; ///< ストアとストリーミングの双方で照合する正規化済みのパス。
    uint32_t generation = 0; ///< 同じスロットを別のアセットが使い直していないか判定する世代。
    bool created = false; ///< Play の同期ロードが新しく作ったスロットか。
    bool createdTexture = false; ///< 画像キャッシュにも無かったテクスチャか。
};

template<typename T>
auto& PlayPins()
{
    static thread_local std::unordered_map<uint32_t, PlayPin> pins;
    return pins;
}

template<typename T>
void KeepEditorAsset(AssetHandle<T> handle)
{
    if constexpr (PLAY_DRAW_ASSET<T>) {
        if (!s_hasPlayPins || s_playLoads || !handle.IsValid()) {
            return;
        }
        // MeshResolver はキャッシュ命中時に Load を通さず、Get から直接 Mesh* を渡す。
        auto& pins = PlayPins<T>();
        const auto pin = pins.find(handle.id);
        if (pin != pins.end() && pin->second.generation == handle.gen) {
            pins.erase(pin);
        }
    }
}

template<typename T>
void PinSynchronous(AssetStore<T>& store, const std::string& key, AssetHandle<T> handle,
                    bool created, bool createdTexture = false)
{
    if constexpr (PLAY_DRAW_ASSET<T>) {
        if (s_playLoads && store.IsLive(handle) && !store.IsPinned(handle)) {
            PlayPins<T>().insert_or_assign(handle.id, PlayPin{key, handle.gen, created, createdTexture});
            s_hasPlayPins = true;
        } else {
            KeepEditorAsset(handle);
        }
    }
    store.Pin(handle);
}

struct PlayTexture {
    std::string source; ///< 画像の実パス。ストアのキーが .meta でも元画像で照合する。
    renderer::ResourceHandle<renderer::TextureTag> gpu; ///< 公開中の実体を世代込みで照合するハンドル。
    bool flipGreen = false; ///< 同じ画像の法線用と通常用を別々に管理する。
};

/// @brief 同じ GPU テクスチャを参照する別のスロットや直接の Load があるときは返さない。
void ReleasePlayTexture(const PlayTexture& texture)
{
    if (!Mgr().resources || !texture.gpu.IsValid()) {
        return;
    }
    auto& textures = Mgr().resources->Textures();
    if (textures.FindCached(texture.source, texture.flipGreen) != texture.gpu) {
        return;
    }
    for (const auto& slot : AssetStore<TextureAsset>::Get().slots) {
        if (slot.occupied && slot.asset && slot.asset->gpuHandle == texture.gpu) {
            return;
        }
    }
    (void)textures.EvictStreamed(texture.source, texture.flipGreen);
}

template<typename T>
void ReleasePlayPins(std::vector<PlayTexture>& textures)
{
    auto& store = AssetStore<T>::Get();
    auto& pins = PlayPins<T>();
    for (const auto& [id, pin] : pins) {
        const AssetHandle<T> handle{id, pin.generation};
        const auto cached = store.cache.find(pin.key);
        if (cached == store.cache.end() || cached->second != handle || !store.IsLive(handle)) {
            continue;
        }
        // 非同期要求に合流した場合は Play の固定だけを外す。解放の判断は利用権を数える側に任せる。
        store.slots[id - 1u].pinned = false;
        // 移動・別名の再解決を挟んでも、利用権が結び付いたスロットと世代を直接照合する。
        if (!pin.created || AssetStreamer::Engine().GetStatus(handle).state != AssetLoadState::None) {
            continue;
        }
        if constexpr (std::is_same_v<T, TextureAsset>) {
            const auto* image = store.GetPtr(handle);
            if (image && pin.createdTexture) {
                textures.push_back({image->sourcePath, image->gpuHandle, image->settings.flipGreen});
            }
        }
        // ストリーミングの台帳にない同期専用スロット。Model と ModelAsset は破棄時に頂点と索引を返す。
        store.cache.erase(cached);
        store.Free(handle);
    }
    pins.clear();
}

} // namespace

PlayAssetLoadScope::PlayAssetLoadScope(bool enabled) noexcept
    : m_previous(std::exchange(s_playLoads, enabled))
{
}

PlayAssetLoadScope::~PlayAssetLoadScope()
{
    s_playLoads = m_previous;
}

void PlayAssetLoadScope::ReleasePlayAssets()
{
    if (!s_hasPlayPins) {
        return;
    }
    std::vector<PlayTexture> textures;
    ReleasePlayPins<Model>(textures);
    ReleasePlayPins<ModelAsset>(textures);
    ReleasePlayPins<MaterialAsset>(textures);
    ReleasePlayPins<TextureAsset>(textures);
    s_hasPlayPins = false;
    // ストアの全候補を返した時点で、編集側に残った別名の参照だけを調べる。
    for (const auto& texture : textures) {
        ReleasePlayTexture(texture);
    }
}

/// @name アセット管理の初期化と一括解放

void AssetManager::Init(renderer::ResourceManager& resources, const std::string& basePath)
{
    assert(!Mgr().initialized && "AssetManager::Init() must be called once");
    Mgr().resources   = &resources;
    Mgr().basePath    = Normalize(basePath);
    if (!Mgr().basePath.empty() && Mgr().basePath.back() != '/') {
        Mgr().basePath.push_back('/');
    }
    Mgr().engineBasePath = Normalize(DiscoverEngineAssetRoot());
    Mgr().initialized = true;
    // プロジェクトを切り替えたら、前プロジェクトで報告済みの参照は関係なくなる。
    BrokenRefReports().clear();

    // GUID ⇄ パス索引を構築する (.meta の自己修復もここで走る)。
    // ResolvePath の "guid:" 分岐が使う前提なので、importer 登録より先に済ませる。
    AssetDatabase::Init(Mgr().basePath, Mgr().engineBasePath);

    // インポーター登録
#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable) RegisterImporter<Type>(std::make_unique<Importer>());
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE

    // 非同期経路の登録
    // チャンネルは DLL 内で作る。AssetStore<T> は DLL / EXE ごとに別実体なので、ここで作らないと
    // 同期 Load<T> と違うストアを埋めてしまう。
    AssetStreamer::Engine().RegisterChannel(CreateTextureStreamChannel(resources));
    AssetStreamer::Engine().RegisterChannel(CreateModelStreamChannel(resources));
    AssetStreamer::Engine().RegisterChannel(CreateModelAssetStreamChannel(resources));
    AssetStreamer::Engine().RegisterChannel(CreateMaterialStreamChannel());
    AssetStreamer::Engine().RegisterChannel(CreateMeshInstancesStreamChannel());
}

void AssetManager::UnloadAll()
{
    if (s_hasPlayPins) {
        PlayPins<Model>().clear();
        PlayPins<ModelAsset>().clear();
        PlayPins<MaterialAsset>().clear();
        PlayPins<TextureAsset>().clear();
        s_hasPlayPins = false;
    }
    // ストアを畳む前に非同期要求を捨てる。転送中の GPU 候補は ResourceManager が生きているうちに返し、
    // 実行中ジョブの結果は epoch の不一致で棄却させる。
    AssetStreamer::Engine().ResetForProjectSwitch();
    StreamedTextureResolver::Engine().Reset();

    // 全型を漏れなく並べる。消し忘れた型はプロジェクトを切り替えても前のプロジェクトの
    // アセットが cache に残り続け、パスが同名なら別プロジェクトの中身が黙って引き
    // 当たるという、最も気付きにくい壊れ方をする。
#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable) AssetStore<Type>::Get().Clear();
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE
    if (Mgr().vectorFieldObserver.onUnloadAll != nullptr) {
        Mgr().vectorFieldObserver.onUnloadAll();
    }

    Mgr().resources   = nullptr;
    Mgr().engineBasePath.clear();
    Mgr().initialized = false;
    BrokenRefReports().clear();

    // GUID 索引もアセットと同じライフサイクルで破棄する (再 Init で再構築)。
    AssetDatabase::Shutdown();
}

/// @name 読み込み失敗の記録を消去

/// @brief ストアの null ハンドルエントリを削除してインポート再試行を可能にする
template<typename T>
static void FlushStore() {
    auto& store = AssetStore<T>::Get();
    for (auto it = store.cache.begin(); it != store.cache.end(); ) {
        if (!it->second.IsValid()) {
            it = store.cache.erase(it);
        }
        else {
            ++it;
        }
    }
}

template<typename T>
AssetHandle<T> AssetManager::LoadFromStore(const std::string& relativePath)
{
    assert(S_init() && "AssetManager::Init() must be called first");
    const std::string key = CacheKey(relativePath);
    AssetStore<T>& store = AssetStore<T>::Get();

    const auto importPathOf = [&] { return ResolveImportPath(key, IsModelContainer<T>()); };

    const auto it = store.cache.find(key);
    if (it != store.cache.end()) {
        // 非同期ロードが予約中のスロット。同期 API の契約 (戻った時点で読めている) を守るため、
        // ここで読んで埋め、実行中の非同期結果は棄却させる。計測と警告は AssetStreamer 側。
        if (store.IsPending(it->second) && store.importer) {
            (void)core::NotifyBeforeExternalCallback();
            if (std::unique_ptr<T> filled = store.importer->Import(importPathOf(), S_res())) {
                store.Replace(it->second, std::move(filled));
                NotifyStreamerSyncFilled(AssetStreamTypeName<T>(), key);
            }
        }
        // 同期 API で配ったものは明示的な Unload まで固定する。非同期側の自動解放はこれを外さない。
        if (!store.IsPending(it->second)) {
            PinSynchronous(store, key, it->second, false);
        }
        return it->second;
    }

    std::unique_ptr<T> asset;
    bool createdTexture = false;
    if (store.importer) {
        (void)core::NotifyBeforeExternalCallback();
        const auto path = importPathOf();
        if constexpr (std::is_same_v<T, TextureAsset>) {
            // 元画像と緑反転版は別の GPU リソース。今回使った実体だけが既存かどうかを調べる。
            std::string source;
            if (s_playLoads && S_res() && TexDescSerializer::ResolveSourcePath(path, source)) {
                const auto& textures = S_res()->Textures();
                const auto original = textures.FindCached(source);
                const auto flipped = textures.FindCached(source, true);
                asset = store.importer->Import(path, S_res());
                createdTexture = asset && asset->gpuHandle.IsValid()
                    && asset->gpuHandle != original && asset->gpuHandle != flipped;
            } else {
                asset = store.importer->Import(path, S_res());
            }
        } else {
            asset = store.importer->Import(path, S_res());
        }
    } else {
        FBZZ_LOG_ERROR("AssetManager: importer is not registered [%s]", key.c_str());
    }

    if (!asset) {
        store.cache[key] = AssetHandle<T>::Null();
        return AssetHandle<T>::Null();
    }
    const AssetHandle<T> h = store.Alloc(std::move(asset));
    PinSynchronous(store, key, h, true, createdTexture);
    store.cache[key] = h;
    return h;
}

std::string AssetManager::StreamCacheDir()
{
    if (!EndsWithCI(Mgr().basePath, "assets/")) {
        return {};
    }
    // 同梱済みの .fztc は従来通り元画像の隣から読み、足りない分だけ個人領域へ生成する。
    const auto& profile = util::package_user_data::Root();
    if (!profile.empty()) {
        return util::path_util::ToUtf8(profile / L"Cache/StreamCache");
    }
    // "assets/" を除去
    return Mgr().basePath.substr(0, Mgr().basePath.size() - 7) + "Library/StreamCache";
}

std::string AssetManager::ResolveImportPath(const std::string& key, bool modelContainer)
{
    return modelContainer ? ResolveModelAssetPath(key, Mgr().basePath) : ResolvePath(key, Mgr().basePath);
}

template<typename T>
T* AssetManager::GetFromStore(AssetHandle<T> h)
{
    KeepEditorAsset(h);
    return AssetStore<T>::Get().GetPtr(h);
}

template<typename T>
void AssetManager::UnloadFromStore(const std::string& relativePath)
{
    const std::string key = CacheKey(relativePath);
    AssetStore<T>& store = AssetStore<T>::Get();
    const auto it = store.cache.find(key);
    if (it == store.cache.end()) {
        return;
    }
    store.Free(it->second);
    store.cache.erase(it);
    NotifyStreamerUnloaded(AssetStreamTypeName<T>(), key);
}

void AssetManager::NotifyStreamerSyncFilled(std::string_view typeName, const std::string& key)
{
    AssetStreamer::Engine().NotifySyncFilled(typeName, key);
}

void AssetManager::NotifyStreamerUnloaded(std::string_view typeName, const std::string& key)
{
    AssetStreamer::Engine().NotifyUnloaded(typeName, key);
}

#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable)                                           \
    template <>                                                                               \
    AssetStore<Type>& AssetStore<Type>::Get()                                                 \
    {                                                                                         \
        static AssetStore<Type> store;                                                        \
        return store;                                                                         \
    }                                                                                         \
    template <>                                                                               \
    void AssetManager::RegisterImporter<Type>(std::unique_ptr<IAssetImporter<Type>> importer) \
    {                                                                                         \
        AssetStore<Type>::Get().importer = std::move(importer);                               \
    }                                                                                         \
    template <>                                                                               \
    AssetHandle<Type> AssetManager::Load<Type>(const std::string& path)                       \
    {                                                                                         \
        return LoadFromStore<Type>(path);                                                     \
    }                                                                                         \
    template <>                                                                               \
    Type* AssetManager::Get<Type>(AssetHandle<Type> handle)                                   \
    {                                                                                         \
        return GetFromStore<Type>(handle);                                                    \
    }                                                                                         \
    template <>                                                                               \
    void AssetManager::Unload<Type>(const std::string& path)                                  \
    {                                                                                         \
        UnloadFromStore<Type>(path);                                                          \
    }
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE

void AssetManager::FlushFailed()
{
    // 失敗もキャッシュするため、Init と同じ型一覧から掃除口を作り、型の追加漏れによる永続失敗を防ぐ。
#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable) FlushStore<Type>();
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE

    ++Mgr().flushGeneration;
    ++Mgr().assetGeneration;
}

int AssetManager::GetFlushGeneration()
{
    return Mgr().flushGeneration;
}
int AssetManager::GetAssetGeneration()
{
    return Mgr().assetGeneration;
}
void AssetManager::BumpAssetGeneration()
{
    ++Mgr().assetGeneration;
}

/// @brief 監視イベントの絶対パスと、キャッシュキーを解決した実パスを同じ土俵で比べる。
/// @note キャッシュキーは `guid:...` / `Assets/...` / 絶対パスが混在し、解決結果も区切り
/// @note 文字と大小がまちまちになるため、素の == では同じファイルなのに再読込されない
/// @note 取りこぼしが経路ごとに出る。
static bool SameFilePathCI(const std::string& a, const std::string& b)
{
    return util::path_util::SamePathText(a, b, false);
}

template<typename T>
int AssetManager::ReloadFromStore(const std::string& absPath)
{
    AssetStore<T>& store = AssetStore<T>::Get();
    if (!store.importer) {
        return 0;
    }

    int reloaded = 0;
    for (auto it = store.cache.begin(); it != store.cache.end(); ) {
        // 失敗した guid 参照を先に外す。ResolvePath は解決できない guid に対して
        // エラーログを出すが、ここはファイルが変わるたびに全キャッシュを走査するので
        // 触ると 1 回の保存でログが件数分あふれる。参照が切れたままの項目の掃除は
        // FlushFailed の役目。
        if (!it->second.IsValid() && AssetDatabase::IsGuidRef(it->first)) {
            ++it;
            continue;
        }

        const std::string resolved = ResolvePath(it->first, Mgr().basePath);
        if (!SameFilePathCI(resolved, absPath)) {
            ++it;
            continue;
        }

        // 失敗として焼き付いている項目は、消しておけば次の Load が取り直す。
        if (!it->second.IsValid()) {
            it = store.cache.erase(it);
            ++reloaded;
            continue;
        }

        (void)core::NotifyBeforeExternalCallback();
        std::unique_ptr<T> fresh = store.importer->Import(resolved, Mgr().resources);
        if (!fresh) {
            // 書き込み途中のファイルを掴んだ可能性がある。動いている中身を捨てない。
            FBZZ_LOG_WARN("AssetManager: reload failed, keeping previous content [%s]",
                          it->first.c_str());
            ++it;
            continue;
        }
        bool unchanged = false;
        if constexpr (std::is_same_v<T, MeshInstancesAsset>) {
            if (const auto* current = store.GetPtr(it->second)) {
                unchanged = MeshInstancesAssetsEqual(*current, *fresh);
            }
        } else if constexpr (std::is_same_v<T, TerrainPaintAsset>) {
            if (const auto* current = store.GetPtr(it->second)) {
                unchanged = TerrainPaintAssetsEqual(*current, *fresh);
            }
        }
        // 自分の保存通知では同じ snapshot を保ち、履歴の競合判定を失効させない。
        if (unchanged || store.Replace(it->second, std::move(fresh))) {
            ++reloaded;
        }
        ++it;
    }
    return reloaded;
}

std::span<const std::string_view> AssetManager::HotReloadableExtensions()
{
    // ReloadPath がストアの中身を差し替える型の拡張子 + 直読みで差し替わる型。監視側
    // から見た «差し替えたら通知が要るか» は同じ問いなので直読みのものも載せる。
    // .mask / .fzdata / .synth はストアを通らないが、BumpAssetGeneration 経由で派生
    // キャッシュが作り直される。載せ忘れると «直したのに反映されない» になる。
    static constexpr std::string_view kExtensions[] = {
        ".mat", ".anim", ".animcontroller", ".mask", ".fzdata", ".physmat", ".ragdoll",
        ".cloth", ".fiberpaint", ".terrainpaint", ".meshinstances", ".synth", ".terrain", ".sequence", ".curve", ".gradient",
        // 速度場。GPU 常駐はアトラスが持つのでアセット自体は CPU データだけ。
        ".fga",
    };
    return kExtensions;
}

bool AssetManager::IsHotReloadableExtension(std::string_view extension)
{
    std::string lower(extension);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const std::string_view candidate : HotReloadableExtensions())
        if (lower == candidate) {
            return true;
        }
    return false;
}

int AssetManager::ReloadPath(const std::string& absPath)
{
    if (!Mgr().initialized || absPath.empty()) {
        return 0;
    }
    const std::string target = Normalize(absPath);

    // TextureAsset / IblAsset のような GPU 資源を持つ型はここに並べない。gpuHandle を
    // 素で持ちデストラクタで解放しないため、差し替えると前の版の GPU テクスチャが
    // 解放されないまま residual になる。画像・モデルは原本の自動再インポート経路が
    // 別にあるので、ここでは「編集されたら中身がそのまま変わる」型だけを扱う。
    int reloaded = 0;
    int fields = 0;
#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable) \
    if constexpr (Reloadable) { \
        const int count = ReloadFromStore<Type>(target); \
        reloaded += count; \
        if constexpr (std::is_same_v<Type, fluid::VectorFieldAsset>) fields += count; \
    }
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE
    if (fields > 0 && Mgr().resources != nullptr && Mgr().vectorFieldObserver.onReloaded != nullptr) {
        Mgr().vectorFieldObserver.onReloaded(*Mgr().resources);
    }

    if (reloaded > 0) {
        ++Mgr().assetGeneration;
        FBZZ_LOG_INFO("AssetManager: reloaded %d asset(s) from [%s]",
                      reloaded, target.c_str());
    }
    return reloaded;
}

} // namespace fbzz::asset
