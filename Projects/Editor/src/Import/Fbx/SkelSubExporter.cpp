/// @file    SkelSubExporter.cpp
/// @brief   FBX シーンノード階層を [baseName].skel バイナリに書き出す。
/// @author  Hasegawa Jin
/// @date    2026-06-19
///
/// スキンあり FBX: ノード階層 + メッシュボーンのオフセット行列を含む。
/// スキンなし FBX: ノード階層のみ (boneCount=0) を出力する。
/// → Mixamo アニメーション専用 FBX はメッシュボーンを持たないため、
/// アニメーショントラック名と骨ノード名を対応付けるだけの骨階層を提供する。
#include <Editor/Import/Fbx/SkelSubExporter.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include "SkeletonExport.hpp"
#include <assimp/scene.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace fbxexport {
namespace {
struct SkeletonNode {
    std::string name; ///< ボーン名との照合に使う FBX ノード名。
    int parentIndex = -1; ///< 親ノードの添字。ルートでは -1。
    int boneIndex = -1; ///< 対応するボーンの添字。ボーン以外のノードでは -1。
    float bindT[3]{}; ///< 親ノード基準のバインド平行移動。
    float bindR[4]{}; ///< 親ノード基準のバインド回転 (XYZW)。
    float bindS[3]{1.0f, 1.0f, 1.0f}; ///< 親ノード基準のバインドスケール。
    float localTransform[16]{}; ///< FBX ノードのローカルバインド変換。
    std::vector<int> children; ///< 先行順で出力するノード配列内の子の添字。
};

struct SkeletonBone {
    std::string name; ///< メッシュのスキンウェイトとノード階層を結ぶボーン名。
    int nodeIndex = -1; ///< ノード配列内の対応する添字。対応がなければ -1。
    float offsetMatrix[16]{}; ///< バインド回転を補正した逆バインド行列。
};

/// @note 平行移動だけをunitScale倍し、FZND/FZSKが共有する行順の16要素へ保存する。
void CopyMatrix(const aiMatrix4x4& source, float destination[16], float unitScale = 1.0f)
{
    destination[0] = source.a1;
    destination[1] = source.a2;
    destination[2] = source.a3;
    destination[3] = source.a4 * unitScale;
    destination[4] = source.b1;
    destination[5] = source.b2;
    destination[6] = source.b3;
    destination[7] = source.b4 * unitScale;
    destination[8] = source.c1;
    destination[9] = source.c2;
    destination[10] = source.c3;
    destination[11] = source.c4 * unitScale;
    destination[12] = source.d1;
    destination[13] = source.d2;
    destination[14] = source.d3;
    destination[15] = source.d4;
}

void TraverseNodes(const aiNode* node, int parentIndex, float unitScale,
                   std::unordered_map<std::string, int>& indexMap,
                   std::vector<SkeletonNode>& nodes)
{
    const int currentIndex = static_cast<int>(nodes.size());
    nodes.emplace_back();
    auto& entry = nodes.back();
    entry.name = node->mName.C_Str();
    entry.parentIndex = parentIndex;
    aiVector3D position, scale;
    aiQuaternion rotation;
    node->mTransformation.Decompose(scale, rotation, position);
    entry.bindT[0] = position.x * unitScale;
    entry.bindT[1] = position.y * unitScale;
    entry.bindT[2] = position.z * unitScale;
    entry.bindR[0] = rotation.x;
    entry.bindR[1] = rotation.y;
    entry.bindR[2] = rotation.z;
    entry.bindR[3] = rotation.w;
    entry.bindS[0] = scale.x;
    entry.bindS[1] = scale.y;
    entry.bindS[2] = scale.z;
    CopyMatrix(node->mTransformation, entry.localTransform, unitScale);
    indexMap[entry.name] = currentIndex;
    if (parentIndex >= 0) {
        nodes[static_cast<size_t>(parentIndex)].children.push_back(currentIndex);
    }
    for (uint32_t index = 0; index < node->mNumChildren; ++index) {
        TraverseNodes(node->mChildren[index], currentIndex, unitScale, indexMap, nodes);
    }
}

} // namespace

bool WriteSkeleton(std::ostream& output, const aiScene& scene, float unitScale, const float bakeRotation[4])
{
    using namespace asset;
    std::unordered_map<std::string,int> nodeIndexMap;
    std::vector<SkeletonNode> nodes;
    nodes.reserve(128);
    TraverseNodes(scene.mRootNode, -1, unitScale, nodeIndexMap, nodes);

    // ModelSubExporter がスキンメッシュ頂点へ焼き込んだバインド回転 R を
    // offsetMatrix 側で打ち消す (offset·R⁻¹)。両者は必ず同じ R を使うこと。
    const aiQuaternion bakeInvQ(bakeRotation[3], -bakeRotation[0],
                                -bakeRotation[1], -bakeRotation[2]);
    const aiMatrix4x4 bakeInv(bakeInvQ.GetMatrix());

    // ボーン収集 (全メッシュのボーン情報をマージ)
    // スキンなし FBX ではボーンがないため空になる。その場合でもノード階層は書き出す。
    std::vector<SkeletonBone> bones;
    std::unordered_set<std::string> seenBones;
    for (uint32_t mi = 0; mi < scene.mNumMeshes; ++mi) {
        const aiMesh* mesh = scene.mMeshes[mi];
        for (uint32_t bi = 0; bi < mesh->mNumBones; ++bi) {
            const aiBone* bone = mesh->mBones[bi];
            const std::string boneName = bone->mName.C_Str();
            if (!seenBones.insert(boneName).second) {
                continue;
            }

            SkeletonBone entry;
            entry.name = boneName;
            const auto node = nodeIndexMap.find(boneName);
            if (node != nodeIndexMap.end()) {
                entry.nodeIndex = node->second;
                nodes[static_cast<size_t>(entry.nodeIndex)].boneIndex = static_cast<int>(bones.size());
            }
            CopyMatrix(bone->mOffsetMatrix * bakeInv, entry.offsetMatrix, unitScale);
            bones.push_back(std::move(entry));
        }
    }

    // ルートノードインデックスと逆変換行列
    // ノードを先行順で辿るため、先頭がルートになる。
    constexpr int ROOT_NODE_INDEX = 0;

    aiMatrix4x4 rootInv = scene.mRootNode->mTransformation;
    rootInv.Inverse();
    float rootInvData[16];
    CopyMatrix(rootInv, rootInvData, 1.0f);

    FzSkelHeader skelHdr{};
    skelHdr.magic[0]='F';
    skelHdr.magic[1]='Z';
    skelHdr.magic[2]='S';
    skelHdr.magic[3]='K';
    skelHdr.version       = FZSKEL_VERSION;
    skelHdr.rootNodeIndex = ROOT_NODE_INDEX;
    skelHdr.nodeCount     = static_cast<uint32_t>(nodes.size());
    skelHdr.boneCount     = static_cast<uint32_t>(bones.size());
    std::memcpy(skelHdr.rootInverse, rootInvData, sizeof(rootInvData));
    output.write(reinterpret_cast<const char*>(&skelHdr), sizeof(skelHdr));

    for (const auto& n : nodes) {
        FzSkeletonNodeData nd{};
        const size_t nlen = std::min(n.name.size(), sizeof(nd.name)-1);
        std::memcpy(nd.name, n.name.data(), nlen);
        nd.parentIndex = n.parentIndex;
        nd.boneIndex   = n.boneIndex;
        std::memcpy(nd.bindTranslation,    n.bindT,         sizeof(nd.bindTranslation));
        std::memcpy(nd.bindRotation,       n.bindR,         sizeof(nd.bindRotation));
        std::memcpy(nd.bindScale,          n.bindS,         sizeof(nd.bindScale));
        std::memcpy(nd.localBindTransform, n.localTransform,sizeof(nd.localBindTransform));
        nd.childCount = static_cast<uint32_t>(n.children.size());
        output.write(reinterpret_cast<const char*>(&nd), sizeof(nd));
        output.write(reinterpret_cast<const char*>(n.children.data()),
                  static_cast<std::streamsize>(n.children.size() * sizeof(int32_t)));
    }

    for (const auto& b : bones) {
        FzBoneData bd{};
        const size_t blen = std::min(b.name.size(), sizeof(bd.name)-1);
        std::memcpy(bd.name, b.name.data(), blen);
        bd.nodeIndex = b.nodeIndex;
        std::memcpy(bd.offsetMatrix, b.offsetMatrix, sizeof(bd.offsetMatrix));
        output.write(reinterpret_cast<const char*>(&bd), sizeof(bd));
    }

    return output.good();
}

} // namespace fbxexport

bool SkelSubExporter::Export(FbxImportContext& ctx)
{
    const aiScene* scene = ctx.scene;
    // シーンなしは正常スキップ
    if (!scene || !scene->mRootNode) {
        return true;
    }

    const std::string outputPath = util::path_util::ToUtf8(
        util::path_util::FromUtf8(ctx.manifestDir) / (ctx.baseName + ".skel"));
    const std::string tempPath = outputPath + ".tmp";

    struct TempGuard {
        std::string path; ///< 一時ファイルのパス。
        bool committed = false; ///< 確定したか。false なら破棄時に削除する。
        /// @brief 確定していなければ一時ファイルを削除する。
        ~TempGuard() {
            if (!committed && !path.empty()) {
                util::dir_util::RemoveAll(util::path_util::FromUtf8(path));
            }
        }
    } guard{ tempPath };

    std::ofstream out(tempPath, std::ios::binary);
    if (!out || !fbxexport::WriteSkeleton(out, *scene, ctx.unitScale, ctx.bindBakeRotation)) {
        return false;
    }
    out.close();

    util::dir_util::RemoveAll(util::path_util::FromUtf8(outputPath));
    if (!util::file_io::Rename(util::path_util::FromUtf8(tempPath),
                                   util::path_util::FromUtf8(outputPath))) {
        util::dir_util::RemoveAll(util::path_util::FromUtf8(tempPath));
        return false;
    }
    guard.committed = true;
    return true;
}

} // namespace fbzz::editor
