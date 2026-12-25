/// @file    ClothAsset.cpp
/// @brief   布アセットの検証、メッシュ変換と TOML 入出力。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Engine/Asset/Physics/ClothAsset.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Format/ClothFormat.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Physics/Cloth/ClothSolver.hpp>
#include <toml++/toml.hpp>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

namespace fbzz::asset {
namespace {
bool Affine(const math::Matrix4& matrix)
{
    for (const auto& row : matrix.m) for (float value : row) if (!std::isfinite(value)) return false;
    return std::abs(matrix.m[3][0]) < 1.0e-6f && std::abs(matrix.m[3][1]) < 1.0e-6f
        && std::abs(matrix.m[3][2]) < 1.0e-6f && std::abs(matrix.m[3][3] - 1.0f) < 1.0e-6f;
}
math::Vector3 Point(const math::Matrix4& matrix, const math::Vector3& position)
{
    const auto p = matrix * math::Vector4{position.x, position.y, position.z, 1.0f};
    return {p.x, p.y, p.z};
}
bool ValidSkin(const ClothAsset& asset)
{
    if (asset.skinBones.empty()) {
        return asset.skinWeights.empty();
    }
    if (asset.skinBones.size() > CLOTH_MAX_BONES || asset.skinWeights.size() != asset.particles.size()) {
        return false;
    }
    std::set<std::string> names;
    for (const auto& bone : asset.skinBones)
        if (bone.name.empty() || !names.insert(bone.name).second || !Affine(bone.inverseBind)) {
            return false;
        }
    for (const auto& skin : asset.skinWeights) {
        if (!math::IsFinite(skin.position)) {
            return false;
        }
        float sum = 0.0f;
        for (size_t i = 0; i < 4; ++i) {
            if (!std::isfinite(skin.weights[i]) || skin.weights[i] < 0.0f
                || skin.boneIndices[i] >= asset.skinBones.size()) {
                return false;
            }
            for (size_t j = 0; j < i; ++j)
                if (skin.weights[i] > 0.0f && skin.weights[j] > 0.0f && skin.boneIndices[i] == skin.boneIndices[j]) {
                    return false;
                }
            sum += skin.weights[i];
        }
        if (std::abs(sum - 1.0f) > 1.0e-5f) {
            return false;
        }
    }
    return true;
}
bool ReadFloats(const toml::node& node, std::span<float> values)
{
    const auto* array = node.as_array();
    if (!array || array->size() != values.size()) {
        return false;
    }
    for (size_t i = 0; i < values.size(); ++i) {
        const auto value = (*array)[i].value<double>();
        if (!value || !std::isfinite(*value)) {
            return false;
        }
        values[i] = static_cast<float>(*value);
        if (!std::isfinite(values[i])) {
            return false;
        }
    }
    return true;
}
bool ReadIndices(const toml::node* node, size_t limit, std::vector<uint32_t>& out)
{
    const auto* array = node ? node->as_array() : nullptr;
    if (!array || array->size() > limit) {
        return false;
    }
    for (const auto& entry : *array) {
        const auto value = entry.value<int64_t>();
        if (!value || *value < 0 || *value >= static_cast<int64_t>(CLOTH_MAX_VERTICES)) {
            return false;
        }
        out.push_back(static_cast<uint32_t>(*value));
    }
    return true;
}
toml::array IndexArray(const std::vector<uint32_t>& values)
{
    toml::array result;
    for (uint32_t value : values) {
        result.push_back(static_cast<int64_t>(value));
    }
    return result;
}
bool Frame(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c,
           math::Vector3& u, math::Vector3& v, math::Vector3& n)
{
    u = b - a;
    n = math::Vector3::Cross(u, c - a);
    if (!math::IsFinite(u) || !math::IsFinite(n) || u.LengthSq() < 1.0e-16f || n.LengthSq() < 1.0e-16f) {
        return false;
    }
    u = u.Normalized();
    n = n.Normalized();
    v = math::Vector3::Cross(n, u);
    return true;
}
/// @see https://realtimecollisiondetection.net/ Real-Time Collision Detection 5.1.5 三角形の Voronoi 領域による最近点。
math::Vector3 ClosestWeights(const math::Vector3& p, const math::Vector3& a,
                            const math::Vector3& b, const math::Vector3& c)
{
    using math::Vector3;
    const auto ab = b-a, ac = c-a, ap = p-a;
    const float d1 = Vector3::Dot(ab, ap), d2 = Vector3::Dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) {
        return {1,0,0};
    }
    const auto bp = p-b;
    const float d3 = Vector3::Dot(ab, bp), d4 = Vector3::Dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) {
        return {0,1,0};
    }
    const float vc = d1*d4-d3*d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        const float t = d1 / (d1 - d3);
        return {1 - t, t, 0};
    }
    const auto cp = p-c;
    const float d5 = Vector3::Dot(ab, cp), d6 = Vector3::Dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) {
        return {0,0,1};
    }
    const float vb = d5*d2-d1*d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        const float t = d2 / (d2 - d6);
        return {1 - t, 0, t};
    }
    const float va = d3*d6-d5*d4;
    if (va <= 0 && d4-d3 >= 0 && d5-d6 >= 0) {
        const float t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - t, t};
    }
    const float sum = va+vb+vc;
    return {va/sum,vb/sum,vc/sum};
}
}

bool EvaluateClothRenderBindings(std::span<const ClothRenderBinding> bindings,
    std::span<const math::Vector3> rest, std::span<const math::Vector3> positions, std::vector<math::Vector3>& out)
{
    if (rest.size() != positions.size()) {
        return false;
    }
    std::vector<math::Vector3> result;
    result.reserve(bindings.size());
    for (const auto& binding : bindings) {
        // 現在位置と静止位置で同じ三角形を参照するため、添字を両方の参照に先立って検証する。
        const auto& particleIndices = binding.particles;
        if (particleIndices[0] >= positions.size() || particleIndices[1] >= positions.size()
            || particleIndices[2] >= positions.size()) {
            return false;
        }
        const auto& barycentric = binding.barycentric;
        if (!math::IsFinite(barycentric) || !math::IsFinite(binding.offset)) {
            return false;
        }
        if (barycentric.x < 0.0f || barycentric.y < 0.0f || barycentric.z < 0.0f) {
            return false;
        }
        if (std::abs(barycentric.x + barycentric.y + barycentric.z - 1.0f) > 1.0e-5f) {
            return false;
        }

        // 現在の三角形から基底を作れない場合は、同じ面の静止時の基底でオフセットを適用する。
        const auto& a = positions[particleIndices[0]];
        const auto& b = positions[particleIndices[1]];
        const auto& c = positions[particleIndices[2]];
        if (!math::IsFinite(a) || !math::IsFinite(b) || !math::IsFinite(c)) {
            return false;
        }
        math::Vector3 u, v, n;
        if (!Frame(a, b, c, u, v, n)
            && !Frame(rest[particleIndices[0]], rest[particleIndices[1]], rest[particleIndices[2]], u, v, n)) {
            return false;
        }
        const auto position = a * barycentric.x + b * barycentric.y + c * barycentric.z
            + u * binding.offset.x + v * binding.offset.y + n * binding.offset.z;
        if (!math::IsFinite(position)) {
            return false;
        }
        result.push_back(position);
    }

    out = std::move(result);
    return true;
}

bool BindClothRenderMesh(const ClothAsset& simulation, const renderer::Mesh& renderMesh, float maxDistance, ClothAsset& out)
{
    if (!ValidateClothAsset(simulation) || renderMesh.isSkinned || renderMesh.cpuVertices.empty()
        || !std::isfinite(maxDistance) || maxDistance < 0 || maxDistance > 100.0f) {
        return false;
    }
    ClothAsset result = simulation;
    if (result.renderBindings.empty()) {
        result.simulationIndices.clear();
        for (uint32_t index : result.indices) {
            result.simulationIndices.push_back(result.renderToParticle[index]);
        }
    }
    // オフライン結合の総当たり上限。失敗しても元アセットや out を変更しない。
    if (renderMesh.cpuVertices.size() > CLOTH_MAX_VERTICES
        || renderMesh.cpuIndices.size() > CLOTH_MAX_INDICES
        || renderMesh.cpuVertices.size() * (result.simulationIndices.size()/3) > 20000000u) {
        return false;
    }
    result.vertices = renderMesh.cpuVertices.Values();
    result.indices = renderMesh.cpuIndices.Values();
    result.renderToParticle.clear();
    result.renderBindings.clear();
    for (const auto& vertex : result.vertices) {
        if (!math::IsFinite(vertex.position)) {
            return false;
        }
        ClothRenderBinding best;
        float bestDistance = maxDistance*maxDistance;
        bool found = false;
        for (size_t i = 0; i < result.simulationIndices.size(); i += 3) {
            const uint32_t ia = result.simulationIndices[i], ib = result.simulationIndices[i+1], ic = result.simulationIndices[i+2];
            const auto& a = result.particles[ia];
            const auto& b = result.particles[ib];
            const auto& c = result.particles[ic];
            const auto w = ClosestWeights(vertex.position,a,b,c);
            const auto delta = vertex.position-(a*w.x+b*w.y+c*w.z);
            const float distance = delta.LengthSq();
            if (!std::isfinite(distance) || distance > bestDistance || (found && distance == bestDistance)) {
                continue;
            }
            math::Vector3 u,v,n;
            if (!Frame(a,b,c,u,v,n)) {
                return false;
            }
            best = {{ia,ib,ic},w,{math::Vector3::Dot(delta,u),math::Vector3::Dot(delta,v),math::Vector3::Dot(delta,n)}};
            bestDistance = distance;
            found = true;
        }
        if (!found) {
            return false;
        }
        result.renderBindings.push_back(best);
    }
    result.revision = 0;
    if (!ValidateClothAsset(result)) {
        return false;
    }
    out = std::move(result);
    return true;
}

namespace {

/// @brief 描画メッシュと物理質点の個数、対応形式 (質点への対応か面への束縛か) が矛盾しないか調べる。
/// @param[in] asset 調べるアセット。
/// @param[in] bound 面への束縛 (renderBindings) 形式か。
/// @return 矛盾が無ければ true。
bool ValidateClothShape(const ClothAsset& asset, bool bound)
{
    // 描画メッシュと物理質点の範囲を確定してから、どちらの対応形式を使うかを検証する。
    if (asset.vertices.empty() || asset.vertices.size() > CLOTH_MAX_VERTICES) {
        return false;
    }
    if (asset.particles.empty() || asset.particles.size() > CLOTH_MAX_VERTICES) {
        return false;
    }
    if (asset.indices.empty() || asset.indices.size() > CLOTH_MAX_INDICES || asset.indices.size() % 3 != 0) {
        return false;
    }

    if (bound) {
        if (!asset.renderToParticle.empty() || asset.renderBindings.size() != asset.vertices.size()) {
            return false;
        }
        if (asset.simulationIndices.empty() || asset.simulationIndices.size() > CLOTH_MAX_INDICES
            || asset.simulationIndices.size() % 3 != 0) {
            return false;
        }
    } else if (asset.renderToParticle.size() != asset.vertices.size() || !asset.simulationIndices.empty()) {
        return false;
    }
    return asset.pins.size() <= asset.particles.size() && ValidSkin(asset);
}

/// @brief 物理へ渡す位置と GPU へ渡す頂点属性が有限で、質点への対応と一致するか調べる。
/// @param[in] asset 調べるアセット。
/// @param[in] bound 面への束縛形式か。
/// @return すべて有効なら true。
bool ValidateClothVertices(const ClothAsset& asset, bool bound)
{
    for (const auto& position : asset.particles) {
        if (!math::IsFinite(position)) {
            return false;
        }
    }
    for (size_t vertexIndex = 0; vertexIndex < asset.vertices.size(); ++vertexIndex) {
        const auto& vertex = asset.vertices[vertexIndex];
        const uint32_t particleIndex = bound ? 0 : asset.renderToParticle[vertexIndex];
        if (particleIndex >= asset.particles.size()) {
            return false;
        }
        if (!math::IsFinite(vertex.position) || !math::IsFinite(vertex.normal) || !math::IsFinite(vertex.tangent)) {
            return false;
        }
        if (!std::isfinite(vertex.uv.x) || !std::isfinite(vertex.uv.y)) {
            return false;
        }
        const auto& color = vertex.color;
        if (!std::isfinite(color.x) || !std::isfinite(color.y) || !std::isfinite(color.z) || !std::isfinite(color.w)) {
            return false;
        }
        if (!bound && (vertex.position - asset.particles[particleIndex]).LengthSq() > 1.0e-12f) {
            return false;
        }
    }
    return true;
}

/// @brief 面への束縛形式の整合 (束縛先の面が存在し、再構成した位置が頂点位置と一致するか) を調べる。
/// @param[in] asset 調べるアセット。
/// @return 整合していれば true。
bool ValidateClothBindings(const ClothAsset& asset)
{
    const auto& triangles = asset.simulationIndices;
    std::set<std::array<uint32_t,3>> faces;
    for (size_t i = 0; i < triangles.size(); i += 3) {
        faces.insert({triangles[i],triangles[i+1],triangles[i+2]});
    }
    for (const auto& binding : asset.renderBindings) if (!faces.contains(binding.particles)) return false;
    std::vector<math::Vector3> reconstructed;
    if (!EvaluateClothRenderBindings(asset.renderBindings, asset.particles, asset.particles, reconstructed)) {
        return false;
    }
    for (size_t i = 0; i < reconstructed.size(); ++i)
        if ((reconstructed[i]-asset.vertices[i].position).LengthSq() > 1.0e-8f) {
            return false;
        }
    return true;
}

/// @brief 物理側の三角形 (質点の添字の列) を集める。描画側のインデックスの範囲も確かめる。
/// @param[in] asset 調べるアセット。
/// @param[in] bound 面への束縛形式か。
/// @param[out] triangles 質点の添字の列。
/// @return 有効なら true。
bool CollectClothTriangles(const ClothAsset& asset, bool bound, std::vector<uint32_t>& triangles)
{
    for (uint32_t index : asset.indices) {
        if (index >= asset.vertices.size()) {
            return false;
        }
        if (!bound) {
            triangles.push_back(asset.renderToParticle[index]);
        }
    }
    if (bound) {
        triangles = asset.simulationIndices;
        return ValidateClothBindings(asset);
    }
    return true;
}

/// @brief 全質点が三角形に使われ、描画三角形が退化せず、固定質点が重複しないか調べる。
/// @param[in] asset 調べるアセット。
/// @param[in] triangles 物理側の三角形 (質点の添字の列)。
/// @return 有効なら true。
bool ValidateClothCoverage(const ClothAsset& asset, const std::vector<uint32_t>& triangles)
{
    std::vector<bool> used(asset.particles.size(), false), pinned(asset.particles.size(), false);
    for (uint32_t particle : triangles) {
        if (particle >= used.size()) {
            return false;
        }
        used[particle] = true;
    }
    for (size_t i = 0; i < asset.indices.size(); i += 3) {
        const auto a = asset.indices[i], b = asset.indices[i+1], c = asset.indices[i+2];
        if (a == b || b == c || c == a || math::Vector3::Cross(asset.vertices[b].position-asset.vertices[a].position,
            asset.vertices[c].position-asset.vertices[a].position).LengthSq() < 1.0e-16f) {
            return false;
        }
    }
    for (bool value : used) if (!value) return false;
    for (uint32_t pin : asset.pins) {
        if (pin >= pinned.size() || pinned[pin]) {
            return false;
        }
        pinned[pin] = true;
    }
    return true;
}

} // namespace

bool ValidateClothAsset(const ClothAsset& asset)
{
    const bool bound = !asset.renderBindings.empty();
    if (!ValidateClothShape(asset, bound)) {
        return false;
    }
    // 物理へ渡す位置と GPU へ渡す頂点属性を検証する。
    if (!ValidateClothVertices(asset, bound)) {
        return false;
    }
    std::vector<uint32_t> triangles;
    if (!CollectClothTriangles(asset, bound, triangles) || !ValidateClothCoverage(asset, triangles)) {
        return false;
    }
    // 物理側の面積・共有辺検証を再利用し、インポートと実行で受理する形状を揃える。
    /// @see https://matthias-research.github.io/pages/publications/XPBD.pdf XPBD の三角形メッシュ拘束。
    physics::ClothSolver validator;
    return validator.Initialize(asset.particles, triangles, std::vector<float>(asset.particles.size(), 1.0f));
}

bool CreateClothAsset(const renderer::Mesh& mesh, std::span<const uint32_t> mapping, ClothAsset& out)
{
    if (mesh.isSkinned || mesh.cpuVertices.empty() || mesh.cpuVertices.size() > CLOTH_MAX_VERTICES
        || mesh.cpuIndices.size() > CLOTH_MAX_INDICES
        || (!mapping.empty() && mapping.size() != mesh.cpuVertices.size())) {
        return false;
    }
    ClothAsset result;
    result.vertices = mesh.cpuVertices.Values();
    result.indices = mesh.cpuIndices.Values();
    for (size_t i = 0; i < result.vertices.size(); ++i) {
        const uint32_t id = mapping.empty() ? static_cast<uint32_t>(i) : mapping[i];
        if (id >= result.vertices.size()) {
            return false;
        }
        result.renderToParticle.push_back(id);
        if (result.particles.size() <= id) {
            result.particles.resize(static_cast<size_t>(id) + 1);
        }
    }
    std::vector<bool> assigned(result.particles.size(), false);
    for (size_t i = 0; i < result.vertices.size(); ++i) {
        const uint32_t id = result.renderToParticle[i];
        if (!assigned[id]) {
            result.particles[id] = result.vertices[i].position;
        }
        assigned[id] = true;
    }
    if (!ValidateClothAsset(result)) {
        return false;
    }
    out = std::move(result);
    return true;
}

namespace {

/// @brief スキンメッシュと骨格が、布アセットへ変換できる規模と基準姿勢を持つか調べる。
/// @param[in] mesh スキンメッシュ。
/// @param[in] skeleton 骨格。
/// @return 有効なら true。
bool SkinnedClothInputValid(const renderer::Mesh& mesh, const Skeleton& skeleton)
{
    // スキン頂点と三角形の範囲を検証してから、対応する基準姿勢を確認する。
    if (!mesh.isSkinned || mesh.cpuSkinnedVertices.empty()) {
        return false;
    }
    if (mesh.cpuSkinnedVertices.size() > CLOTH_MAX_VERTICES || mesh.cpuIndices.size() > CLOTH_MAX_INDICES) {
        return false;
    }
    if (skeleton.bones.empty() || skeleton.bones.size() > CLOTH_MAX_BONES) {
        return false;
    }
    if (skeleton.referencePose.size() != skeleton.bones.size()) {
        return false;
    }
    for (const auto& matrix : skeleton.referencePose) if (!Affine(matrix)) return false;
    return true;
}

/// @brief スキン頂点 1 つの重みを正規化し、基準姿勢へ変形した位置を求める。
/// @param[in] vertex スキン頂点。
/// @param[in] skeleton 骨格。
/// @param[out] skin 正規化した骨の添字と重み。
/// @param[out] position 基準姿勢へ変形した位置。
/// @return 有効なら true。
bool BakeSkinnedVertex(const renderer::SkinnedVertex& vertex, const Skeleton& skeleton, ClothSkinWeight& skin,
                       math::Vector3& position)
{
    if (!math::IsFinite(vertex.position)) {
        return false;
    }
    std::map<uint32_t, double> weights;
    double sum = 0.0;
    for (size_t i = 0; i < 4; ++i) {
        const float weight = vertex.boneWeights[i];
        if (!std::isfinite(weight) || weight < 0.0f) {
            return false;
        }
        if (weight == 0.0f) {
            continue;
        }
        if (vertex.boneIndices[i] >= skeleton.bones.size()) {
            return false;
        }
        weights[vertex.boneIndices[i]] += weight;
        sum += weight;
    }
    if (sum <= 0.0) {
        return false;
    }
    skin.position = vertex.position;
    position = math::Vector3{};
    size_t slot = 0;
    for (const auto& [bone, weight] : weights) {
        skin.boneIndices[slot] = bone;
        skin.weights[slot] = static_cast<float>(weight / sum);
        position += Point(skeleton.referencePose[bone], vertex.position) * skin.weights[slot];
        ++slot;
    }
    return true;
}

/// @brief 頂点ごとのスキン重みを質点ごとへ写す。同じ質点へ対応する頂点は同じ重みでなければならない。
/// @param[in] skins 頂点ごとのスキン重み。
/// @param[in,out] result 布アセット (renderToParticle と particles を設定済み)。
/// @return 矛盾が無ければ true。
bool AssignParticleSkinWeights(const std::vector<ClothSkinWeight>& skins, ClothAsset& result)
{
    result.skinWeights.resize(result.particles.size());
    std::vector<bool> assigned(result.particles.size(), false);
    for (size_t i = 0; i < skins.size(); ++i) {
        const uint32_t id = result.renderToParticle[i];
        if (assigned[id]) {
            const auto& previous = result.skinWeights[id];
            if ((previous.position - skins[i].position).LengthSq() > 1.0e-12f
                || previous.boneIndices != skins[i].boneIndices) {
                return false;
            }
            for (size_t slot = 0; slot < 4; ++slot)
                if (std::abs(previous.weights[slot] - skins[i].weights[slot]) > 1.0e-6f) {
                    return false;
                }
        } else {
            result.skinWeights[id] = skins[i];
        }
        assigned[id] = true;
    }
    return true;
}

} // namespace

/// @see https://github.khronos.org/glTF-Tutorials/gltfTutorial/gltfTutorial_020_Skins.html inverse bind × 元頂点を各 joint の空間へ移す。
bool CreateSkinnedClothAsset(const renderer::Mesh& mesh, const Skeleton& skeleton,
                            std::span<const uint32_t> mapping, ClothAsset& out)
{
    if (!SkinnedClothInputValid(mesh, skeleton)) {
        return false;
    }

    std::vector<renderer::Vertex> vertices;
    std::vector<ClothSkinWeight> skins;
    for (const auto& vertex : mesh.cpuSkinnedVertices) {
        ClothSkinWeight skin;
        math::Vector3 position{};
        if (!BakeSkinnedVertex(vertex, skeleton, skin, position)) {
            return false;
        }
        skins.push_back(skin);
        vertices.push_back({position, vertex.normal, vertex.tangent, vertex.uv});
    }
    renderer::Mesh baked;
    baked.cpuVertices = std::move(vertices);
    baked.cpuIndices = mesh.cpuIndices;
    ClothAsset result;
    if (!CreateClothAsset(baked, mapping, result)) {
        return false;
    }
    for (const auto& bone : skeleton.bones) {
        result.skinBones.push_back({bone.name, bone.offsetMatrix});
    }
    if (!AssignParticleSkinWeights(skins, result)) {
        return false;
    }
    if (!ValidateClothAsset(result)) {
        return false;
    }
    out = std::move(result);
    return true;
}

bool EvaluateClothSkinning(const ClothAsset& asset, std::span<const math::Matrix4> boneWorld,
                          std::vector<math::Vector3>& out)
{
    if (asset.skinBones.empty() || boneWorld.size() != asset.skinBones.size() || !ValidSkin(asset)) {
        return false;
    }
    std::vector<math::Matrix4> palette;
    for (size_t i = 0; i < boneWorld.size(); ++i) {
        if (!Affine(boneWorld[i])) {
            return false;
        }
        palette.push_back(boneWorld[i] * asset.skinBones[i].inverseBind);
    }
    std::vector<math::Vector3> positions;
    positions.reserve(asset.skinWeights.size());
    for (const auto& skin : asset.skinWeights) {
        math::Vector3 position{};
        for (size_t i = 0; i < 4; ++i)
            if (skin.weights[i] > 0.0f) {
                position += Point(palette[skin.boneIndices[i]], skin.position) * skin.weights[i];
            }
        if (!math::IsFinite(position)) {
            return false;
        }
        positions.push_back(position);
    }
    out = std::move(positions);
    return true;
}

namespace {

/// @brief 質点と描画頂点の配列を読む。
/// @param[in] table 解析済みの TOML。
/// @param[in,out] result 書き込み先の候補。
/// @return 読めたら true。
bool ReadClothGeometry(const toml::table& table, ClothAsset& result)
{
    const auto* particles = table["particles"].as_array();
    const auto* vertices = table["vertices"].as_array();
    if (!particles || !vertices) {
        return false;
    }
    if (particles->size() > CLOTH_MAX_VERTICES || vertices->size() > CLOTH_MAX_VERTICES) {
        return false;
    }
    for (const auto& node : *particles) {
        float v[3]{};
        if (!ReadFloats(node, v)) {
            return false;
        }
        result.particles.push_back({v[0], v[1], v[2]});
    }
    for (const auto& node : *vertices) {
        float v[15]{};
        if (!ReadFloats(node, v)) {
            return false;
        }
        result.vertices.push_back({{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]},
            {v[9], v[10]}, {v[11], v[12], v[13], v[14]}});
    }
    return true;
}

/// @brief スキンの骨 (名前と逆バインド行列) の配列を読む。
/// @param[in] bones skin_bones 配列。
/// @param[in,out] result 書き込み先の候補。
/// @return 読めたら true。
bool ReadClothSkinBones(const toml::array& bones, ClothAsset& result)
{
    for (const auto& node : bones) {
        const auto* record = node.as_table();
        if (!record) {
            return false;
        }
        const auto name = (*record)["name"].value<std::string>();
        const auto* matrix = record->get("inverse_bind");
        float values[16]{};
        if (!name || !matrix || !ReadFloats(*matrix, values)) {
            return false;
        }
        ClothSkinBone bone;
        bone.name = *name;
        for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) bone.inverseBind.m[row][col] = values[row * 4 + col];
        result.skinBones.push_back(std::move(bone));
    }
    return true;
}

/// @brief 質点ごとのスキン重み (位置・骨の添字・重み) の配列を読む。
/// @param[in] weights skin_weights 配列。
/// @param[in,out] result 書き込み先の候補。
/// @return 読めたら true。
bool ReadClothSkinWeights(const toml::array& weights, ClothAsset& result)
{
    for (const auto& node : weights) {
        const auto* record = node.as_table();
        if (!record) {
            return false;
        }
        ClothSkinWeight skin;
        float position[3]{};
        std::vector<uint32_t> indices;
        const auto* positionNode = record->get("position");
        const auto* weightNode = record->get("weights");
        if (!positionNode || !weightNode) {
            return false;
        }
        if (!ReadFloats(*positionNode, position) || !ReadFloats(*weightNode, skin.weights)) {
            return false;
        }
        if (!ReadIndices(record->get("bones"), skin.boneIndices.size(), indices)
            || indices.size() != skin.boneIndices.size()) {
            return false;
        }
        skin.position = {position[0], position[1], position[2]};
        std::copy(indices.begin(), indices.end(), skin.boneIndices.begin());
        result.skinWeights.push_back(skin);
    }
    return true;
}

/// @brief 版 2 以降のスキン情報 (骨と重み) を読む。
/// @param[in] table 解析済みの TOML。
/// @param[in,out] result 書き込み先の候補。
/// @return 読めたら true。
bool ReadClothSkin(const toml::table& table, ClothAsset& result)
{
    const auto* bones = table["skin_bones"].as_array();
    const auto* weights = table["skin_weights"].as_array();
    if (!bones || !weights || bones->size() > CLOTH_MAX_BONES || weights->size() > CLOTH_MAX_VERTICES) {
        return false;
    }
    return ReadClothSkinBones(*bones, result) && ReadClothSkinWeights(*weights, result);
}

/// @brief 版 3 以降の描画頂点の面への束縛 (面・重心座標・オフセット) とシミュレーション用インデックスを読む。
/// @param[in] table 解析済みの TOML。
/// @param[in,out] result 書き込み先の候補。
/// @return 読めたら true。
bool ReadClothRenderBindings(const toml::table& table, ClothAsset& result)
{
    const auto* bindings = table["render_bindings"].as_array();
    if (!bindings || bindings->size() > CLOTH_MAX_VERTICES) {
        return false;
    }
    if (!ReadIndices(table.get("simulation_indices"), CLOTH_MAX_INDICES, result.simulationIndices)) {
        return false;
    }
    for (const auto& node : *bindings) {
        const auto* record = node.as_table();
        if (!record) {
            return false;
        }
        std::vector<uint32_t> ids;
        float w[3]{}, offset[3]{};
        const auto* weights = record->get("barycentric");
        const auto* delta = record->get("offset");
        if (!ReadIndices(record->get("particles"), 3, ids) || ids.size() != 3) {
            return false;
        }
        if (!weights || !delta) {
            return false;
        }
        if (!ReadFloats(*weights, w) || !ReadFloats(*delta, offset)) {
            return false;
        }
        result.renderBindings.push_back({{ids[0],ids[1],ids[2]},{w[0],w[1],w[2]},{offset[0],offset[1],offset[2]}});
    }
    return true;
}

} // namespace

bool LoadClothAssetFromFile(std::string_view path, ClothAsset& out)
{
    const std::string filename(path);
    std::string text;
    if (!util::file_io::ReadText(filename, text)) {
        return false;
    }
    const auto parsed = toml::parse(text, filename);
    if (!parsed) {
        return false;
    }
    const auto& table = parsed.table();
    const auto version = table["version"].value<int64_t>();
    if (!version || *version < 1 || *version > CLOTH_FORMAT_VERSION) {
        return false;
    }

    // 失敗時に読み込み途中の配列を公開しないよう、候補へ各版のデータを組み立てる。
    ClothAsset result;
    if (!ReadClothGeometry(table, result)) {
        return false;
    }
    if (*version >= 2 && !ReadClothSkin(table, result)) {
        return false;
    }
    if (*version >= 3 && !ReadClothRenderBindings(table, result)) {
        return false;
    }
    // トポロジーの読み込みと検証の両方が成功した場合にだけ、新しいリビジョンを割り当てる。
    const bool readTopology = ReadIndices(table.get("indices"), CLOTH_MAX_INDICES, result.indices)
        && ReadIndices(table.get("render_to_particle"), CLOTH_MAX_VERTICES, result.renderToParticle)
        && ReadIndices(table.get("pins"), CLOTH_MAX_VERTICES, result.pins);
    if (!readTopology || !ValidateClothAsset(result)) {
        FBZZ_LOG_WARN("ClothAsset: invalid topology or mapping [%s]", filename.c_str());
        return false;
    }
    // 読み込みごとに増やすリビジョン番号。ホットリロード時にソルバーを再構築するかどうかを、番号の違いで判定するための値。複数スレッドが同時に読み込んでも重複しない番号が要る。
    // fetch_add は分割できない操作なので、同時に呼んでも別々の番号が返る。
    // 番号そのものだけが意味を持ち、他のデータの書き込みを先に見せる役目は無い (読み込んだ結果は out に入れて呼び出し側へ渡す) ので memory_order_relaxed で足りる。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    static std::atomic<uint64_t> nextRevision{1};
    result.revision = nextRevision.fetch_add(1, std::memory_order_relaxed);
    out = std::move(result);
    return true;
}

bool SaveClothAssetToFile(std::string_view path, const ClothAsset& asset)
{
    if (!ValidateClothAsset(asset)) {
        return false;
    }
    toml::table table;
    table.insert("version", CLOTH_FORMAT_VERSION);
    toml::array particles, vertices;
    for (const auto& p : asset.particles) {
        particles.push_back(toml::array{p.x, p.y, p.z});
    }
    for (const auto& v : asset.vertices) vertices.push_back(toml::array{
        v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z,
        v.tangent.x, v.tangent.y, v.tangent.z, v.uv.x, v.uv.y, v.color.x, v.color.y, v.color.z, v.color.w});
    table.insert("particles", std::move(particles));
    table.insert("vertices", std::move(vertices));
    table.insert("indices", IndexArray(asset.indices));
    table.insert("render_to_particle", IndexArray(asset.renderToParticle));
    table.insert("simulation_indices", IndexArray(asset.simulationIndices));
    toml::array bindings;
    for (const auto& binding : asset.renderBindings) {
        const auto& ids = binding.particles;
        const auto& w = binding.barycentric;
        const auto& d = binding.offset;
        bindings.push_back(toml::table{{"particles",toml::array{ids[0],ids[1],ids[2]}},
            {"barycentric",toml::array{w.x,w.y,w.z}}, {"offset",toml::array{d.x,d.y,d.z}}});
    }
    table.insert("render_bindings", std::move(bindings));
    table.insert("pins", IndexArray(asset.pins));
    toml::array bones, weights;
    for (const auto& bone : asset.skinBones) {
        toml::array matrix;
        for (const auto& row : bone.inverseBind.m) for (float value : row) matrix.push_back(value);
        bones.push_back(toml::table{{"name", bone.name}, {"inverse_bind", std::move(matrix)}});
    }
    for (const auto& skin : asset.skinWeights) {
        toml::array indices, values;
        for (uint32_t index : skin.boneIndices) {
            indices.push_back(static_cast<int64_t>(index));
        }
        for (float weight : skin.weights) {
            values.push_back(weight);
        }
        weights.push_back(toml::table{{"position", toml::array{skin.position.x, skin.position.y, skin.position.z}},
            {"bones", std::move(indices)}, {"weights", std::move(values)}});
    }
    table.insert("skin_bones", std::move(bones));
    table.insert("skin_weights", std::move(weights));
    std::ostringstream text;
    text << table;
    const std::string filename(path);
    return util::dir_util::EnsureParentDirectory(util::path_util::FromUtf8(filename))
        && util::file_io::WriteTextAtomic(filename, text.str());
}
}
