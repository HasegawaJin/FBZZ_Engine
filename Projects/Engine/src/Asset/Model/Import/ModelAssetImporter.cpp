/// @file    ModelAssetImporter.cpp
/// @brief   .fzasset と未ベイクのモデル原本から ModelAsset を読み込む。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Asset/Model/Format/FzModelFormat.hpp>
#include <Engine/Asset/Model/Format/FzVertexCompat.hpp>
#include <Engine/Asset/Model/Import/ModelAssetImporter.hpp>
#include <Engine/Asset/Model/Import/ModelImporter.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cstring>
#include <vector>
#include <utility>

namespace fbzz::asset {

namespace {

math::Matrix4 FromFloatArray(const float src[16])
{
    math::Matrix4 m;
    std::memcpy(&m.m[0][0], src, 16 * sizeof(float));
    return m;
}

bool ReadSkeleton(BinaryReader& r, ModelAsset& out, const std::string& path)
{
    FzSkelHeader hdr{};
    if (!r.Read(hdr) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'S' || hdr.magic[3] != 'K') {
        FBZZ_LOG_ERROR("ModelAssetImporter: bad skeleton magic [%s]", path.c_str());
        return false;
    }

    out.skeleton = std::make_unique<Skeleton>();
    Skeleton& skel = *out.skeleton;
    skel.rootNodeIndex        = hdr.rootNodeIndex;
    skel.rootInverseTransform = FromFloatArray(hdr.rootInverse);
    skel.nodes.resize(hdr.nodeCount);

    for (uint32_t ni = 0; ni < hdr.nodeCount; ++ni) {
        FzSkeletonNodeData nd{};
        if (!r.Read(nd)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated skeleton node %u [%s]", ni, path.c_str());
            return false;
        }

        SkeletonNode& node   = skel.nodes[ni];
        node.name            = nd.name;
        node.parentIndex     = nd.parentIndex;
        node.boneIndex       = nd.boneIndex;
        node.bindTranslation = { nd.bindTranslation[0], nd.bindTranslation[1], nd.bindTranslation[2] };
        node.bindRotation    = { nd.bindRotation[0], nd.bindRotation[1], nd.bindRotation[2], nd.bindRotation[3] };
        node.bindScale       = { nd.bindScale[0], nd.bindScale[1], nd.bindScale[2] };
        node.localBindTransform = FromFloatArray(nd.localBindTransform);
        skel.nodeMap[node.name] = static_cast<int>(ni);

        node.children.resize(nd.childCount);
        if (!r.ReadBytes(node.children.data(), nd.childCount * sizeof(int32_t))) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated skeleton children %u [%s]", ni, path.c_str());
            return false;
        }
    }

    skel.bones.resize(hdr.boneCount);
    for (uint32_t bi = 0; bi < hdr.boneCount; ++bi) {
        FzBoneData bd{};
        if (!r.Read(bd)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated bone %u [%s]", bi, path.c_str());
            return false;
        }

        Bone& bone       = skel.bones[bi];
        bone.name        = bd.name;
        bone.nodeIndex   = bd.nodeIndex;
        bone.offsetMatrix = FromFloatArray(bd.offsetMatrix);
        skel.boneMap[bone.name] = static_cast<int>(bi);
    }
    // 無アニメ時の既定パレット。単位行列を使わないための前提データ。
    BuildReferencePose(skel);
    return true;
}

/// @note v4 のノード階層チャンクを読む。ファイル末尾に置かれている。
bool ReadNodes(BinaryReader& r, ModelAsset& out, const std::string& path)
{
    FzModelNodeChunkHeader hdr{};
    if (!r.Read(hdr) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'N' || hdr.magic[3] != 'D') {
        FBZZ_LOG_ERROR("ModelAssetImporter: bad node chunk magic [%s]", path.c_str());
        return false;
    }

    out.rootNodeIndex = hdr.rootNodeIndex;
    out.nodes.resize(hdr.nodeCount);

    for (uint32_t ni = 0; ni < hdr.nodeCount; ++ni) {
        FzModelNodeData nd{};
        if (!r.Read(nd)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated node %u [%s]", ni, path.c_str());
            return false;
        }

        ModelNode& node       = out.nodes[ni];
        node.name             = nd.name;
        node.parentIndex      = nd.parentIndex;
        node.localTranslation = { nd.localTranslation[0], nd.localTranslation[1],
                                  nd.localTranslation[2] };
        node.localRotation    = { nd.localRotation[0], nd.localRotation[1],
                                  nd.localRotation[2], nd.localRotation[3] };
        node.localScale       = { nd.localScale[0], nd.localScale[1], nd.localScale[2] };

        node.meshIndices.resize(nd.meshCount);
        if (nd.meshCount > 0 &&
            !r.ReadBytes(node.meshIndices.data(), nd.meshCount * sizeof(uint32_t))) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated node meshes %u [%s]", ni, path.c_str());
            return false;
        }

        node.children.resize(nd.childCount);
        if (nd.childCount > 0 &&
            !r.ReadBytes(node.children.data(), nd.childCount * sizeof(int32_t))) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated node children %u [%s]", ni, path.c_str());
            return false;
        }
    }
    return true;
}

/// @brief submesh の本体 (頂点・インデックス・モーフ) を読まずに飛ばす。大きさはヘッダーから決まる。
bool SkipSubmeshPayload(BinaryReader& r, const FzSubmeshHeader& header,
                        const FzSubmeshExtensionV3& extension, bool hasVertexColor)
{
    const std::size_t vertexStride = header.vertexFormat == 1
        ? sizeof(renderer::SkinnedVertex)
        : (hasVertexColor ? sizeof(renderer::Vertex) : sizeof(FzVertexV1));
    const std::size_t uv2Stride = header.vertexFormat == FZMESH_VERTEX_STATIC_UV2 ? sizeof(math::Vector2) : 0;
    if (!r.Skip(static_cast<std::size_t>(header.vertexCount) * (vertexStride + uv2Stride)
                + static_cast<std::size_t>(header.indexCount) * sizeof(uint32_t))) {
        return false;
    }
    for (uint32_t mi = 0; mi < extension.morphTargetCount; ++mi) {
        FzMorphTargetHeader morphHeader{};
        if (!r.Read(morphHeader) || morphHeader.vertexCount != header.vertexCount) {
            return false;
        }
        if (!r.Skip(static_cast<std::size_t>(morphHeader.vertexCount) * sizeof(FzMorphDelta))) {
            return false;
        }
    }
    return true;
}

} // namespace

std::unique_ptr<ModelAsset> ModelAssetImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* resources)
{
    FBZZ_LOG_INFO("ModelAssetImporter: importing [%s]", absPath.c_str());
    // SDK の読み取り専用原本には project のベイクが無い場合があるため、既存の原本 importer を共有する。
    if (IsModelSourcePath(absPath)) {
        if (!resources) {
            return nullptr;
        }
        auto source = ModelImporter::Import(absPath, *resources);
        if (!source || source->meshes.empty()) {
            return nullptr;
        }
        auto model = std::make_unique<ModelAsset>();
        model->skeleton = std::move(source->skeleton);
        model->nodes = std::move(source->nodes);
        model->rootNodeIndex = source->rootNodeIndex;
        model->nodeTransformsBaked = source->nodeTransformsBaked;
        auto& lod = model->lods.emplace_back();
        lod.submeshes.reserve(source->meshes.size());
        model->materialSlotNames.reserve(source->meshes.size());
        for (size_t index = 0; index < source->meshes.size(); ++index) {
            SubmeshEntry entry;
            entry.materialSlotIndex = static_cast<uint32_t>(index);
            entry.mesh = std::move(source->meshes[index]);
            lod.submeshes.push_back(std::move(entry));
            model->materialSlotNames.push_back("Material" + std::to_string(index));
        }
        return model;
    }
    BinaryReader r;
    if (!r.Open(absPath)) {
        FBZZ_LOG_ERROR("ModelAssetImporter: cannot open [%s]", absPath.c_str());
        return nullptr;
    }
    return ImportFromReader(r, absPath, resources, 0);
}

std::unique_ptr<ModelAsset> ModelAssetImporter::ImportPartial(
    const std::string&         absPath,
    renderer::ResourceManager* resources,
    uint32_t                   firstResidentLod,
    uint64_t*                  outBytesRead)
{
    BinaryReader r;
    if (!r.OpenStreaming(absPath)) {
        FBZZ_LOG_ERROR("ModelAssetImporter: cannot open [%s]", absPath.c_str());
        return nullptr;
    }
    auto model = ImportFromReader(r, absPath, resources, firstResidentLod);
    if (outBytesRead) {
        *outBytesRead = r.bytesRead;
    }
    return model;
}

namespace {

/// @brief モデル本体の読み取りで共有する入力 (リーダー・パス・リソース・版・LOD 設定)。
struct ModelReadContext {
    BinaryReader& r; ///< 読み取り元。
    const std::string& absPath; ///< ログに出すファイルパス。
    renderer::ResourceManager* resources = nullptr; ///< バッファを作るリソース管理。null なら GPU バッファは作らない。
    uint32_t version = 0; ///< ヘッダーの版。
    uint32_t firstResident = 0; ///< 本体を読む最初の LOD。これより高品質な LOD は本体を飛ばす。
    bool hasVertexColor = false; ///< 静的頂点が色を持つ版か。
};

/// @brief LOD とサブメッシュの添字 (ログと読み取りの位置の特定に使う)。
struct SubmeshId {
    uint32_t lod = 0; ///< LOD の添字。
    uint32_t submesh = 0; ///< LOD 内のサブメッシュの添字。
};

/// @brief モデルのヘッダーを読み、マジックと版を検証する。
/// @param[in,out] r 先頭から読むリーダー。
/// @param[in] absPath ログに出すファイルパス。
/// @param[out] hdr 読んだヘッダー。
/// @return 有効なら true。
bool ReadModelHeader(BinaryReader& r, const std::string& absPath, FzModelHeader& hdr)
{
    if (!r.Read(hdr) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'M' || hdr.magic[3] != 'D') {
        FBZZ_LOG_ERROR("ModelAssetImporter: bad magic [%s] (%02X %02X %02X %02X)",
                       absPath.c_str(),
                       static_cast<unsigned char>(hdr.magic[0]),
                       static_cast<unsigned char>(hdr.magic[1]),
                       static_cast<unsigned char>(hdr.magic[2]),
                       static_cast<unsigned char>(hdr.magic[3]));
        return false;
    }

    // v4 以前は静的頂点に色が無いだけで、他のチャンクは同一レイアウト。
    if (hdr.version < FZMODEL_VERSION_PRE_VERTEX_COLOR || hdr.version > FZMODEL_VERSION
        || hdr.lodCount == 0) {
        FBZZ_LOG_ERROR("ModelAssetImporter: unsupported header version=%u lodCount=%u [%s]",
                       hdr.version, hdr.lodCount, absPath.c_str());
        return false;
    }
    return true;
}

/// @brief マテリアルスロット名を読む。
/// @param[in,out] r 読み取り元。
/// @param[in] hdr モデルのヘッダー。
/// @param[in] absPath ログに出すファイルパス。
/// @param[in,out] model スロット名の書き込み先。
/// @return 読めたら true。
bool ReadMaterialSlotNames(BinaryReader& r, const FzModelHeader& hdr, const std::string& absPath, ModelAsset& model)
{
    model.materialSlotNames.resize(hdr.materialSlotCount);
    for (uint32_t i = 0; i < hdr.materialSlotCount; ++i) {
        char nameBuf[FZMODEL_SLOT_NAME_LEN]{};
        if (!r.ReadBytes(nameBuf, FZMODEL_SLOT_NAME_LEN)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated material slot %u [%s]", i, absPath.c_str());
            return false;
        }
        model.materialSlotNames[i] = nameBuf;
    }
    return true;
}

/// @brief サブメッシュの頂点を読み、頂点バッファを作る (スキン付きか静的かで読み方が違う)。
/// @param[in] ctx 読み取りの共有入力。
/// @param[in] smHdr サブメッシュのヘッダー。
/// @param[in] id LOD とサブメッシュの添字。
/// @param[in,out] mesh 頂点の書き込み先。
/// @return 読めたら true。
bool ReadSubmeshVertices(const ModelReadContext& ctx, const FzSubmeshHeader& smHdr, SubmeshId id,
                         renderer::Mesh& mesh)
{
    if (!mesh.isSkinned) {
        if (!ReadStaticVertices(ctx.r, smHdr.vertexCount, ctx.hasVertexColor, mesh.cpuVertices.Edit())) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated static vertices lod=%u submesh=%u count=%u [%s]",
                           id.lod, id.submesh, smHdr.vertexCount, ctx.absPath.c_str());
            return false;
        }
        if (ctx.resources) {
            mesh.vertexBuffer = ctx.resources->Buffers().CreateVertex(
                mesh.cpuVertices.data(),
                smHdr.vertexCount * sizeof(renderer::Vertex),
                sizeof(renderer::Vertex));
        }
        return true;
    }
    auto& vertices = mesh.cpuSkinnedVertices.Edit();
    vertices.resize(smHdr.vertexCount);
    if (!ctx.r.ReadBytes(vertices.data(), smHdr.vertexCount * sizeof(renderer::SkinnedVertex))) {
        FBZZ_LOG_ERROR("ModelAssetImporter: truncated skinned vertices lod=%u submesh=%u count=%u [%s]",
                       id.lod, id.submesh, smHdr.vertexCount, ctx.absPath.c_str());
        return false;
    }
    if (ctx.resources) {
        mesh.vertexBuffer = ctx.resources->Buffers().CreateVertex(
            mesh.cpuSkinnedVertices.data(),
            smHdr.vertexCount * sizeof(renderer::SkinnedVertex),
            sizeof(renderer::SkinnedVertex));
    }
    return true;
}

/// @brief サブメッシュのインデックスと任意の UV2 を読み、境界とインデックスバッファを仕上げる。
/// @param[in] ctx 読み取りの共有入力。
/// @param[in] smHdr サブメッシュのヘッダー。
/// @param[in] id LOD とサブメッシュの添字。
/// @param[in,out] mesh インデックスなどの書き込み先。
/// @return 読めたら true。
bool ReadSubmeshIndices(const ModelReadContext& ctx, const FzSubmeshHeader& smHdr, SubmeshId id,
                        renderer::Mesh& mesh)
{
    auto& indices = mesh.cpuIndices.Edit();
    indices.resize(smHdr.indexCount);
    if (!ctx.r.ReadBytes(indices.data(), smHdr.indexCount * sizeof(uint32_t))) {
        FBZZ_LOG_ERROR("ModelAssetImporter: truncated indices lod=%u submesh=%u count=%u [%s]",
                       id.lod, id.submesh, smHdr.indexCount, ctx.absPath.c_str());
        return false;
    }
    if (smHdr.vertexFormat == FZMESH_VERTEX_STATIC_UV2) {
        mesh.cpuLightmapUvs.resize(smHdr.vertexCount);
        if (!ctx.r.ReadBytes(mesh.cpuLightmapUvs.data(), mesh.cpuLightmapUvs.size() * sizeof(math::Vector2))) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated UV2 lod=%u submesh=%u [%s]",
                           id.lod, id.submesh, ctx.absPath.c_str());
            return false;
        }
    }
    // ヘッダーは球しか持たないので AABB だけ頂点から補う (遮蔽者に使えるかの判定材料)。
    mesh.ComputeBoundsExtents();
    if (ctx.resources) {
        mesh.indexBuffer = ctx.resources->Buffers().CreateIndex(
            mesh.cpuIndices.data(), smHdr.indexCount);
        ctx.resources->Buffers().ShareMeshContent(mesh);
    }
    return true;
}

/// @brief サブメッシュのモーフターゲット (頂点ごとの位置・法線・接線の差分) を読む。
/// @param[in] ctx 読み取りの共有入力。
/// @param[in] smHdr サブメッシュのヘッダー。
/// @param[in] morphTargetCount モーフターゲットの数。
/// @param[in] id LOD とサブメッシュの添字。
/// @param[in,out] mesh モーフターゲットの書き込み先。
/// @return 読めたら true。
bool ReadSubmeshMorphTargets(const ModelReadContext& ctx, const FzSubmeshHeader& smHdr, uint32_t morphTargetCount,
                             SubmeshId id, renderer::Mesh& mesh)
{
    mesh.morphTargets.resize(morphTargetCount);
    for (uint32_t mi = 0; mi < morphTargetCount; ++mi) {
        FzMorphTargetHeader morphHeader{};
        if (!ctx.r.Read(morphHeader) || morphHeader.vertexCount != smHdr.vertexCount) {
            FBZZ_LOG_ERROR("ModelAssetImporter: invalid morph header lod=%u submesh=%u morph=%u [%s]",
                           id.lod, id.submesh, mi, ctx.absPath.c_str());
            return false;
        }
        auto& morph = mesh.morphTargets[mi];
        morph.name = morphHeader.name;
        morph.positionDeltas.resize(morphHeader.vertexCount);
        morph.normalDeltas.resize(morphHeader.vertexCount);
        morph.tangentDeltas.resize(morphHeader.vertexCount);
        for (uint32_t vi = 0; vi < morphHeader.vertexCount; ++vi) {
            FzMorphDelta delta{};
            if (!ctx.r.Read(delta)) {
                return false;
            }
            morph.positionDeltas[vi] = {
                delta.position[0], delta.position[1], delta.position[2]
            };
            morph.normalDeltas[vi] = {
                delta.normal[0], delta.normal[1], delta.normal[2]
            };
            morph.tangentDeltas[vi] = {
                delta.tangent[0], delta.tangent[1], delta.tangent[2]
            };
        }
    }
    return true;
}

/// @brief サブメッシュ 1 つ (ヘッダー・頂点・インデックス・モーフ) を読んで entry へ書く。常駐しない LOD は本体を飛ばす。
/// @param[in] ctx 読み取りの共有入力。
/// @param[in] id LOD とサブメッシュの添字。
/// @param[in,out] entry 書き込み先。
/// @return 読めたら true。
bool ReadSubmesh(const ModelReadContext& ctx, SubmeshId id, SubmeshEntry& entry)
{
    BinaryReader& r = ctx.r;
    FzSubmeshHeader smHdr{};
    if (!r.Read(smHdr)) {
        FBZZ_LOG_ERROR("ModelAssetImporter: truncated submesh header lod=%u submesh=%u [%s]",
                       id.lod, id.submesh, ctx.absPath.c_str());
        return false;
    }
    FzSubmeshExtensionV3 smExtV3{};
    if (!r.Read(smExtV3)) {
        FBZZ_LOG_ERROR("ModelAssetImporter: truncated submesh v3 extension lod=%u submesh=%u [%s]",
                       id.lod, id.submesh, ctx.absPath.c_str());
        return false;
    }

    entry.materialSlotIndex = smHdr.materialSlotIndex;
    entry.name = smExtV3.name;

    const bool hasLightmapUvs = smHdr.vertexFormat == FZMESH_VERTEX_STATIC_UV2;
    if (smHdr.vertexFormat > FZMESH_VERTEX_STATIC_UV2 || (hasLightmapUvs && ctx.version < FZMODEL_VERSION)) {
        FBZZ_LOG_ERROR("ModelAssetImporter: unknown vertex format %u lod=%u submesh=%u [%s]",
                       smHdr.vertexFormat, id.lod, id.submesh, ctx.absPath.c_str());
        return false;
    }

    if (id.lod < ctx.firstResident) {
        if (!SkipSubmeshPayload(r, smHdr, smExtV3, ctx.hasVertexColor)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated submesh payload lod=%u submesh=%u [%s]",
                           id.lod, id.submesh, ctx.absPath.c_str());
            return false;
        }
        return true;
    }

    auto mesh = std::make_unique<renderer::Mesh>();
    mesh->vertexCount  = smHdr.vertexCount;
    mesh->indexCount   = smHdr.indexCount;
    mesh->boundsCenter = { smHdr.boundsCenter[0], smHdr.boundsCenter[1], smHdr.boundsCenter[2] };
    mesh->boundsRadius = smHdr.boundsRadius;
    mesh->isSkinned    = (smHdr.vertexFormat == 1);
    if (!ReadSubmeshVertices(ctx, smHdr, id, *mesh) || !ReadSubmeshIndices(ctx, smHdr, id, *mesh)
        || !ReadSubmeshMorphTargets(ctx, smHdr, smExtV3.morphTargetCount, id, *mesh)) {
        return false;
    }

    mesh->PublishCpuGeometry();
    entry.mesh = std::move(mesh);
    return true;
}

/// @brief 全 LOD のヘッダーとサブメッシュを読む。
/// @param[in] ctx 読み取りの共有入力。
/// @param[in] lodCount LOD の数。
/// @param[in,out] model LOD の書き込み先。
/// @return 読めたら true。
bool ReadLods(const ModelReadContext& ctx, uint32_t lodCount, ModelAsset& model)
{
    model.lods.resize(lodCount);
    for (uint32_t li = 0; li < lodCount; ++li) {
        FzLodHeader lodHdr{};
        if (!ctx.r.Read(lodHdr)) {
            FBZZ_LOG_ERROR("ModelAssetImporter: truncated LOD header %u [%s]", li, ctx.absPath.c_str());
            return false;
        }

        LodLevel& lod = model.lods[li];
        lod.screenSizeThreshold = lodHdr.screenSizeThreshold;
        lod.submeshes.resize(lodHdr.submeshCount);
        for (uint32_t si = 0; si < lodHdr.submeshCount; ++si) {
            if (!ReadSubmesh(ctx, { li, si }, lod.submeshes[si])) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

std::unique_ptr<ModelAsset> ModelAssetImporter::ImportFromReader(
    BinaryReader&              r,
    const std::string&         absPath,
    renderer::ResourceManager* resources,
    uint32_t                   firstResidentLod)
{
    FzModelHeader hdr{};
    if (!ReadModelHeader(r, absPath, hdr)) {
        return nullptr;
    }
    const bool hasVertexColor = hdr.version > FZMODEL_VERSION_PRE_VERTEX_COLOR;

    auto model = std::make_unique<ModelAsset>();
    const bool skinned = (hdr.flags & FZMODEL_FLAG_SKINNED) != 0;

    // マテリアルスロット名
    if (!ReadMaterialSlotNames(r, hdr, absPath, *model)) {
        return nullptr;
    }

    // 最低品質の LOD は必ず読む。これより高品質な LOD は本体をシークで飛ばす。
    const uint32_t firstResident = (std::min)(firstResidentLod, hdr.lodCount - 1u);

    // LOD ループ
    const ModelReadContext context{ r, absPath, resources, hdr.version, firstResident, hasVertexColor };
    if (!ReadLods(context, hdr.lodCount, *model)) {
        return nullptr;
    }

    // スケルトン
    if (skinned) {
        if (!ReadSkeleton(r, *model, absPath)) {
            FBZZ_LOG_WARN("ModelAssetImporter: skeleton read failed [%s]", absPath.c_str());
        }
    }

    // ノード階層 (v4)。読めなくても配置側が「全 submesh を 1 GameObject」へ
    // フォールバックできるため、失敗は警告に留めてモデル自体は返す。
    if ((hdr.flags & FZMODEL_FLAG_NODES) != 0u) {
        model->nodeTransformsBaked =
            (hdr.flags & FZMODEL_FLAG_NODE_TRANSFORMS_BAKED) != 0u;
        if (!ReadNodes(r, *model, absPath)) {
            FBZZ_LOG_WARN("ModelAssetImporter: node hierarchy read failed [%s]", absPath.c_str());
            model->nodes.clear();
            model->rootNodeIndex = -1;
        }
    }

    return model;
}

bool ModelAssetImporter::ReadTriangleCounts(
    const std::string&              absPath,
    std::vector<ModelLodTriangles>& outLods)
{
    outLods.clear();
    BinaryReader r;
    FzModelHeader hdr{};
    if (!r.OpenStreaming(absPath) || !ReadModelHeader(r, absPath, hdr)
        || !r.Skip(static_cast<std::size_t>(hdr.materialSlotCount) * FZMODEL_SLOT_NAME_LEN)) {
        return false;
    }

    // 三角形数はサブメッシュのヘッダーにあるので、頂点とインデックスはシークで飛ばす。
    const bool hasVertexColor = hdr.version > FZMODEL_VERSION_PRE_VERTEX_COLOR;
    std::vector<ModelLodTriangles> lods;
    for (uint32_t li = 0; li < hdr.lodCount; ++li) {
        FzLodHeader lodHdr{};
        if (!r.Read(lodHdr)) {
            return false;
        }
        ModelLodTriangles& triangles = lods.emplace_back();
        for (uint32_t si = 0; si < lodHdr.submeshCount; ++si) {
            FzSubmeshHeader smHdr{};
            FzSubmeshExtensionV3 smExtV3{};
            if (!r.Read(smHdr) || !r.Read(smExtV3) || !SkipSubmeshPayload(r, smHdr, smExtV3, hasVertexColor)) {
                return false;
            }
            triangles.submeshes.push_back(smHdr.indexCount / 3u);
        }
    }
    outLods = std::move(lods);
    return true;
}

} // namespace fbzz::asset
