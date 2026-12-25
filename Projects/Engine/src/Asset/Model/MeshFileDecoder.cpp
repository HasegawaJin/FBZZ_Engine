/// @file    MeshFileDecoder.cpp
/// @brief   .mesh を CPU だけで読む処理。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include "MeshFileDecoder.hpp"

#include <Engine/Asset/Model/Format/FzVertexCompat.hpp>
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Format/FzAssetFormat.hpp>

#include <cstdint>
#include <string_view>

namespace fbzz::asset::detail {
namespace {

/// @brief 読み込みの知らせを、ファイルのパスを添えて組み立てる。
std::string Describe(std::string_view problem, const std::string& absPath)
{
    std::string text = "AssetManager: ";
    text += problem;
    text += " [";
    text += absPath;
    text += ']';
    return text;
}

/// @brief ヘッダーのマジック・版・UV2 の組み合わせを確かめる。
/// @return 使えない理由。問題が無ければ空。
std::string FindHeaderProblem(const FzMeshHeader& header)
{
    if (header.magic[0] != 'F' || header.magic[1] != 'Z' || header.magic[2] != 'M' || header.magic[3] != 'H') {
        return "bad .mesh magic";
    }
    if (header.version == 0 || header.version > FZMESH_VERSION || header.vertexCount == 0 || header.indexCount == 0) {
        return "unsupported .mesh header version=" + std::to_string(header.version)
            + " vertices=" + std::to_string(header.vertexCount) + " indices=" + std::to_string(header.indexCount);
    }
    const bool hasLightmapUvs = (header.flags & FZMESH_FLAG_UV2) != 0u;
    const bool skinned = (header.flags & FZMESH_FLAG_SKINNED) != 0u;
    if (hasLightmapUvs && (skinned || header.version != FZMESH_VERSION)) {
        return "invalid .mesh UV2 header";
    }
    return {};
}

/// @brief 頂点を、スキン付きか静的かに合わせて読む。
/// @return 読めなかった理由。読めたら空。
std::string_view ReadVertices(BinaryReader& reader, const FzMeshHeader& header, renderer::Mesh& mesh)
{
    if (mesh.isSkinned) {
        auto& vertices = mesh.cpuSkinnedVertices.Edit();
        vertices.resize(header.vertexCount);
        const bool complete = reader.ReadBytes(vertices.data(), vertices.size() * sizeof(renderer::SkinnedVertex));
        return complete ? std::string_view{} : "truncated .mesh skinned vertices";
    }
    const bool hasVertexColor = header.version >= FZMESH_VERSION_VERTEX_COLOR;
    const bool complete = ReadStaticVertices(reader, header.vertexCount, hasVertexColor, mesh.cpuVertices.Edit());
    return complete ? std::string_view{} : "truncated .mesh vertices";
}

/// @brief 添字を読む。
/// @return 読めたら true。
bool ReadIndices(BinaryReader& reader, const FzMeshHeader& header, renderer::Mesh& mesh)
{
    auto& indices = mesh.cpuIndices.Edit();
    indices.resize(header.indexCount);
    return reader.ReadBytes(indices.data(), indices.size() * sizeof(uint32_t));
}

/// @brief ヘッダーが UV2 を持つと言うときだけ、添字の後ろから読む。
/// @return 読めた、または UV2 が無いなら true。読めなければ、UV2 を空に戻して false。
bool ReadLightmapUvs(BinaryReader& reader, const FzMeshHeader& header, renderer::Mesh& mesh)
{
    if ((header.flags & FZMESH_FLAG_UV2) == 0u) {
        return true;
    }
    // UV2 は別配列で保持し、既存の頂点ストライドと通常の材質 UV を保つ。
    mesh.cpuLightmapUvs.resize(header.vertexCount);
    if (reader.ReadBytes(mesh.cpuLightmapUvs.data(), mesh.cpuLightmapUvs.size() * sizeof(math::Vector2))) {
        return true;
    }
    mesh.cpuLightmapUvs.clear();
    return false;
}

} // namespace

DecodedMeshFile DecodeMeshFile(const std::string& absPath)
{
    DecodedMeshFile result;
    BinaryReader reader;
    if (!reader.Open(absPath)) {
        result.error = Describe("cannot open .mesh", absPath);
        return result;
    }
    FzMeshHeader header{};
    if (!reader.Read(header)) {
        result.error = Describe("bad .mesh magic", absPath);
        return result;
    }
    if (const std::string problem = FindHeaderProblem(header); !problem.empty()) {
        result.error = Describe(problem, absPath);
        return result;
    }

    auto mesh = std::make_unique<renderer::Mesh>();
    mesh->vertexCount = header.vertexCount;
    mesh->indexCount = header.indexCount;
    mesh->boundsCenter = { header.boundsCenter[0], header.boundsCenter[1], header.boundsCenter[2] };
    mesh->boundsRadius = header.boundsRadius;
    mesh->isSkinned = (header.flags & FZMESH_FLAG_SKINNED) != 0u;
    if (const std::string_view problem = ReadVertices(reader, header, *mesh); !problem.empty()) {
        result.error = Describe(problem, absPath);
        return result;
    }
    if (!ReadIndices(reader, header, *mesh)) {
        result.error = Describe("truncated .mesh indices", absPath);
        return result;
    }
    if (!ReadLightmapUvs(reader, header, *mesh)) {
        result.warning = Describe("truncated .mesh UV2, using the original material UV", absPath);
    }
    // ヘッダーは球しか持たないので AABB だけ頂点から補う (遮蔽者に使えるかの判定材料)。
    mesh->ComputeBoundsExtents();
    mesh->PublishCpuGeometry();
    result.mesh = std::move(mesh);
    return result;
}

} // namespace fbzz::asset::detail
