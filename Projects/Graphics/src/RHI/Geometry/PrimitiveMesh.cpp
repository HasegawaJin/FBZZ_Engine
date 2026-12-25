/// @file    PrimitiveMesh.cpp
/// @brief   手続き生成メッシュの実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Cube / Sphere / Plane / Quad を CPU 側で生成し、ResourceManager で GPU バッファ化する。
/// @note アセット読み込みなしでデバッグ・既定形状を使えるようにする。
#include "Graphics/RHI/Geometry/PrimitiveMesh.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include <Core/Memory/Allocators/MakeUnique.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <cmath>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace {
/// @brief CPU 側の形状から、この管理者で使う GPU バッファを作る。
/// @param[in] resources バッファを登録する管理者。
/// @param[in,out] mesh CPU 頂点と添字を保持し、作成結果のハンドルを受け取るメッシュ。
// CPU 側の頂点とインデックスを、GPU のバッファーとして作って、メッシュにハンドルを持たせる。
void UploadPrimitiveMesh(ResourceManager& resources, Mesh& mesh)
{
    mesh.vertexBuffer = resources.Buffers().CreateVertex(
        mesh.cpuVertices.data(), mesh.cpuVertices.size() * sizeof(Vertex), sizeof(Vertex));
    mesh.indexBuffer = resources.Buffers().CreateIndex(
        mesh.cpuIndices.data(), static_cast<uint32_t>(mesh.cpuIndices.size()));
}

/// @brief キャッシュする形状の種類。Sphere 以降は分割数ごとに別のメッシュを持つ。
// (種類を数値にして、分割数と合わせてキャッシュのキーにする。)
enum class PrimitiveKind : uint32_t {
    CUBE,
    SPHERE,
    PLANE,
    QUAD,
    CYLINDER,
    CONE,
    TORUS,
    CAPSULE,
};

/// @brief 手続き生成メッシュを ResourceManager ごとに持つ持ち主。
/// @note CPU 側の形状と Mesh のアドレスは Reset をまたいで保つ。GPU バッファの寿命は IGpuResourceOwner のフックが持つ。
/// @note Reset では ReleaseResources でバッファを返し、CreateResources で同じ Mesh へ作り直す。
class PrimitiveMeshes final : public IGpuResourceOwner {
public:
    /// @brief 形状と分割数に対応するキャッシュの格納先を返す。無ければ空の格納先を作る。
    /// @param[in] kind 形状の種類。
    /// @param[in] segments 分割数。分割数を持たない形状は 0。
    /// @return 生成済みなら Mesh を持つ格納先。未生成なら空。
    // キーは「種類を上位 32 ビット、分割数を下位 32 ビット」に詰めた数。同じ形・同じ分割数なら同じメッシュを使い回す。
    std::unique_ptr<Mesh>& Slot(PrimitiveKind kind, int segments)
    {
        const uint64_t key = (static_cast<uint64_t>(kind) << 32) | static_cast<uint32_t>(segments);
        return m_meshes[key];
    }

    // GPU バッファーを作り直す。リセット後、すでに生成済みの CPU 形状を、新しいデバイスのバッファーとして再作成する。
    void CreateResources(ResourceManager& resources) override
    {
        for (auto& [key, mesh] : m_meshes) {
            static_cast<void>(key);
            if (mesh) {
                UploadPrimitiveMesh(resources, *mesh);
            }
        }
    }

    // GPU バッファーを返す。CPU の形状とメッシュのアドレスは残し、あとで同じメッシュへ作り直せるようにする。
    void ReleaseResources(ResourceManager& resources) override
    {
        for (auto& [key, mesh] : m_meshes) {
            static_cast<void>(key);
            if (mesh) {
                resources.Buffers().ReleaseMeshBuffers(*mesh);
            }
        }
    }

private:
    std::unordered_map<uint64_t, std::unique_ptr<Mesh>> m_meshes; ///< 形状と分割数で引くメッシュの単独所有。
};

/// @brief 直径 1 の円盤を、y = -0.5 の下向きの面 (法線 (0,-1,0)) として頂点列の末尾へ足す。円柱と円錐の底面で共通。
/// @param[in,out] verts 頂点を足す先。円盤の中心 1 つと、円周 segments 個を追加する。
/// @param[in,out] idx 添字を足す先。中心と円周の隣り合う 2 点で三角形を作る。
/// @param[in] segments 円周の分割数。
/// @note 底面の円盤を作る。中心の頂点を先に置き、円周の頂点を一周ぶん並べて、中心から扇形に三角形をつなぐ。
void AppendBottomCap(std::vector<Vertex>& verts, std::vector<uint32_t>& idx, int segments)
{
    constexpr float r = 0.5f;
    uint32_t botCenter = (uint32_t)verts.size();
    verts.push_back({ .position={ 0.0f, -0.5f, 0.0f }, .normal={ 0,-1,0 }, .uv={ 0.5f, 0.5f }});
    uint32_t botRing = (uint32_t)verts.size();
    for (int s = 0; s < segments; ++s) {
        float t = math::TWO_PI * s / segments;
        float c = std::cos(t), si = std::sin(t);
        verts.push_back({ .position={ c*r, -0.5f, si*r }, .normal={ 0,-1,0 }, .uv={ c*0.5f+0.5f, -si*0.5f+0.5f }});
    }
    for (int s = 0; s < segments; ++s) {
        idx.insert(idx.end(), {botCenter, botRing + s, botRing + (s + 1) % segments});
    }
}

/// @brief 初回の GPU 転送と境界計算を行ってキャッシュに格納する。
/// @param[in,out] cachedMesh 生成結果を所有するキャッシュの格納先。CPU メッシュを確保できない場合は未変更。
/// @param[in] resources GPU バッファを登録する管理者。
/// @param[in] vertices ローカル座標の頂点列。
/// @param[in] indices 頂点列に対する三角形の添字列。
/// @return キャッシュ所有のメッシュを指す借用ポインター。CPU メッシュを確保できなければ null。
// 頂点とインデックスをメッシュにまとめ、GPU へ送って、境界 (外接球など) を計算し、キャッシュへ入れる。
Mesh* StorePrimitiveMesh(std::unique_ptr<Mesh>& cachedMesh, ResourceManager& resources,
                         std::span<const Vertex> vertices, std::span<const uint32_t> indices)
{
    auto mesh = core::MakeUnique<Mesh>();
    if (!mesh) {
        return nullptr;
    }

    mesh->vertexCount = static_cast<uint32_t>(vertices.size());
    mesh->indexCount = static_cast<uint32_t>(indices.size());
    mesh->cpuVertices = std::vector<Vertex>(vertices.begin(), vertices.end());
    mesh->cpuIndices = std::vector<uint32_t>(indices.begin(), indices.end());
    UploadPrimitiveMesh(resources, *mesh);
    mesh->ComputeBounds();

    cachedMesh = std::move(mesh);
    return cachedMesh.get();
}
// 人間大 (全高 2m = 半球 0.5 + 円柱 1.0 + 半球 0.5)。半球と円柱の半径 [m]。
constexpr float CAPSULE_RADIUS = 0.5f;
// 円柱の長さの半分 [m]。
constexpr float CAPSULE_HALF_CYLINDER = 0.5f;

/// @brief カプセルの頂点列で、各区間の先頭の頂点番号と分割数。
struct CapsuleLayout {
    uint32_t topHemisphereStart = 0u; ///< 上の半球の先頭の頂点番号。
    uint32_t cylinderTopStart = 0u; ///< 円柱の上の輪の先頭の頂点番号。
    uint32_t cylinderBottomStart = 0u; ///< 円柱の下の輪の先頭の頂点番号。
    uint32_t bottomHemisphereStart = 0u; ///< 下の半球の先頭の頂点番号。
    int ringCount = 1; ///< 半球の輪の数 (M)。
    int segmentCount = 1; ///< 周方向の分割数 (N)。
};

// カプセルの半球の頂点を足す。top が true なら上の半球 (極から赤道へ)、false なら下の半球 (赤道から極へ向かう並びの、下向きの法線)。
void AppendCapsuleHemisphere(std::vector<Vertex>& verts, int N, int M, bool top)
{
    for (int r = 0; r <= M; ++r) {
        // 0 -> pi/2
        float phi = (math::PI * 0.5f) * r / M;
        float sinPhi = std::sin(phi);
        float cosPhi = std::cos(phi);
        for (int s = 0; s <= N; ++s) {
            float theta = math::TWO_PI * s / N;
            float cosT = std::cos(theta), sinT = std::sin(theta);
            // 下の半球は、法線の Y が下向きになり、円柱の下端 (-h) から先へ伸びる。
            const float normalY = top ? cosPhi : -cosPhi;
            const float centerY = top ? CAPSULE_HALF_CYLINDER : -CAPSULE_HALF_CYLINDER;
            math::Vector3 n = { sinPhi * cosT, normalY, sinPhi * sinT };
            verts.push_back({
                .position = { n.x * CAPSULE_RADIUS, n.y * CAPSULE_RADIUS + centerY, n.z * CAPSULE_RADIUS },
                .normal   = n,
                .tangent  = { -sinT, 0.0f, cosT },
                .uv       = { (float)s / N, top ? 1.0f - (float)r / M * 0.5f : 1.0f }
            });
        }
    }
}

// カプセルの円柱の輪 (高さ y、UV の縦 v) の頂点を、周方向 N 分割で足す。
void AppendCapsuleCylinderRing(std::vector<Vertex>& verts, int N, float y, float v)
{
    for (int s = 0; s <= N; ++s) {
        float t = math::TWO_PI * s / N;
        float c = std::cos(t), si = std::sin(t);
        verts.push_back({ .position={ c*CAPSULE_RADIUS, y, si*CAPSULE_RADIUS }, .normal={ c,0,si },
                          .tangent={ -si, 0, c }, .uv={ (float)s / N, v } });
    }
}

// カプセルの添字を足す。上の半球、下の半球 (巻き順を逆にして表向きを保つ)、円柱とのつなぎ目、円柱の側面の順。
void AppendCapsuleIndices(std::vector<uint32_t>& idx, const CapsuleLayout& layout)
{
    const int M = layout.ringCount;
    const int N = layout.segmentCount;
    // Indices: top hemisphere
    for (int r = 0; r < M; ++r) {
        for (int s = 0; s < N; ++s) {
            uint32_t a = layout.topHemisphereStart + r * (N + 1) + s;
            uint32_t b = layout.topHemisphereStart + (r + 1) * (N + 1) + s;
            idx.insert(idx.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    }

    // Indices: bottom hemisphere (pole -> equator)
    // For the bottom hemisphere the outward normal points downward, so we must
    // invert the winding compared to the top hemisphere to keep CW front faces.
    for (int r = 0; r < M; ++r) {
        for (int s = 0; s < N; ++s) {
            uint32_t a = layout.bottomHemisphereStart + r * (N + 1) + s;
            uint32_t b = layout.bottomHemisphereStart + (r + 1) * (N + 1) + s;
            // reversed order
            idx.insert(idx.end(), {b, a + 1, a, b + 1, a + 1, b});
        }
    }

    // connect top hemisphere equator to cylinder top
    uint32_t topEquator = layout.topHemisphereStart + M * (N + 1);
    for (int s = 0; s < N; ++s) {
        uint32_t a = topEquator + s;
        uint32_t b = layout.cylinderTopStart + s;
        idx.insert(idx.end(), {a, a + 1, b, b, a + 1, b + 1});
    }

    // cylinder sides
    for (int s = 0; s < N; ++s) {
        uint32_t T0 = layout.cylinderTopStart + s, T1 = layout.cylinderTopStart + s + 1;
        uint32_t B0 = layout.cylinderBottomStart + s, B1 = layout.cylinderBottomStart + s + 1;
        idx.insert(idx.end(), {T0, B1, B0, T0, T1, B1});
    }

    // connect cylinder bottom to bottom hemisphere equator
    uint32_t botEquator = layout.bottomHemisphereStart + M * (N + 1);
    for (int s = 0; s < N; ++s) {
        uint32_t a = layout.cylinderBottomStart + s;
        uint32_t b = botEquator + s;
        // match winding with bottom hemisphere (reverse)
        idx.insert(idx.end(), {b + 1, a + 1, a, b, b + 1, a});
    }
}

} // namespace


// 立方体 (一辺 1、中心が原点)。キャッシュにあればそれを返し、なければ作る。以下の形状も同じ。
Mesh* PrimitiveMesh::Cube(ResourceManager& resources)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::CUBE, 0);
    if (cachedMesh) {
        return cachedMesh.get();
    }
    // 6面 × 4頂点 = 24頂点。面ごとに法線が異なるため頂点共有なし
    // tangent は面の U 軸方向 (法線マップ対応。現在は旧シェーダーで未使用)
    const Vertex verts[] = {
        // +Y (top)  tangent = +X
        { .position={ -0.5f,  0.5f, -0.5f }, .normal={ 0, 1, 0 }, .tangent={ 1,0,0 }, .uv={ 0, 0 }},
        { .position={  0.5f,  0.5f, -0.5f }, .normal={ 0, 1, 0 }, .tangent={ 1,0,0 }, .uv={ 1, 0 }},
        { .position={  0.5f,  0.5f,  0.5f }, .normal={ 0, 1, 0 }, .tangent={ 1,0,0 }, .uv={ 1, 1 }},
        { .position={ -0.5f,  0.5f,  0.5f }, .normal={ 0, 1, 0 }, .tangent={ 1,0,0 }, .uv={ 0, 1 }},
        // -Y (bottom)  tangent = +X
        { .position={ -0.5f, -0.5f,  0.5f }, .normal={ 0,-1, 0 }, .tangent={ 1,0,0 }, .uv={ 0, 0 }},
        { .position={  0.5f, -0.5f,  0.5f }, .normal={ 0,-1, 0 }, .tangent={ 1,0,0 }, .uv={ 1, 0 }},
        { .position={  0.5f, -0.5f, -0.5f }, .normal={ 0,-1, 0 }, .tangent={ 1,0,0 }, .uv={ 1, 1 }},
        { .position={ -0.5f, -0.5f, -0.5f }, .normal={ 0,-1, 0 }, .tangent={ 1,0,0 }, .uv={ 0, 1 }},
        // +Z (front)  tangent = +X
        { .position={ -0.5f, -0.5f,  0.5f }, .normal={ 0, 0, 1 }, .tangent={ 1,0,0 }, .uv={ 0, 1 }},
        { .position={  0.5f, -0.5f,  0.5f }, .normal={ 0, 0, 1 }, .tangent={ 1,0,0 }, .uv={ 1, 1 }},
        { .position={  0.5f,  0.5f,  0.5f }, .normal={ 0, 0, 1 }, .tangent={ 1,0,0 }, .uv={ 1, 0 }},
        { .position={ -0.5f,  0.5f,  0.5f }, .normal={ 0, 0, 1 }, .tangent={ 1,0,0 }, .uv={ 0, 0 }},
        // -Z (back)  tangent = -X
        { .position={  0.5f, -0.5f, -0.5f }, .normal={ 0, 0,-1 }, .tangent={-1,0,0 }, .uv={ 0, 1 }},
        { .position={ -0.5f, -0.5f, -0.5f }, .normal={ 0, 0,-1 }, .tangent={-1,0,0 }, .uv={ 1, 1 }},
        { .position={ -0.5f,  0.5f, -0.5f }, .normal={ 0, 0,-1 }, .tangent={-1,0,0 }, .uv={ 1, 0 }},
        { .position={  0.5f,  0.5f, -0.5f }, .normal={ 0, 0,-1 }, .tangent={-1,0,0 }, .uv={ 0, 0 }},
        // +X (right)  tangent = -Z
        { .position={  0.5f, -0.5f,  0.5f }, .normal={ 1, 0, 0 }, .tangent={ 0,0,-1 }, .uv={ 0, 1 }},
        { .position={  0.5f, -0.5f, -0.5f }, .normal={ 1, 0, 0 }, .tangent={ 0,0,-1 }, .uv={ 1, 1 }},
        { .position={  0.5f,  0.5f, -0.5f }, .normal={ 1, 0, 0 }, .tangent={ 0,0,-1 }, .uv={ 1, 0 }},
        { .position={  0.5f,  0.5f,  0.5f }, .normal={ 1, 0, 0 }, .tangent={ 0,0,-1 }, .uv={ 0, 0 }},
        // -X (left)  tangent = +Z
        { .position={ -0.5f, -0.5f, -0.5f }, .normal={-1, 0, 0 }, .tangent={ 0,0, 1 }, .uv={ 0, 1 }},
        { .position={ -0.5f, -0.5f,  0.5f }, .normal={-1, 0, 0 }, .tangent={ 0,0, 1 }, .uv={ 1, 1 }},
        { .position={ -0.5f,  0.5f,  0.5f }, .normal={-1, 0, 0 }, .tangent={ 0,0, 1 }, .uv={ 1, 0 }},
        { .position={ -0.5f,  0.5f, -0.5f }, .normal={-1, 0, 0 }, .tangent={ 0,0, 1 }, .uv={ 0, 0 }},
    };

    // 面ごとに 2 三角形。DX12 の PSO は FrontCounterClockwise=FALSE なので、時計回りの三角形が表面になる。
    // +Y/-Y は RHR が逆になるため巻き順を反転する
    const uint32_t idx[] = {
         // +Y (RHR=(0,+1,0) ✓)
         0,  3,  2,   0,  2,  1,
         // -Y (RHR=(0,-1,0) ✓)
         4,  7,  6,   4,  6,  5,
         // +Z
         8,  9, 10,   8, 10, 11,
        // -Z
        12, 13, 14,  12, 14, 15,
        // +X
        16, 17, 18,  16, 18, 19,
        // -X
        20, 21, 22,  20, 22, 23,
    };

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// 球 (直径 1)。緯度方向 segments/2 段 x 経度方向 segments 分割の格子状に頂点を並べ、四角形ごとに三角形 2 枚でつなぐ。
Mesh* PrimitiveMesh::Sphere(ResourceManager& resources, int segments)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::SPHERE, segments);
    if (cachedMesh) {
        return cachedMesh.get();
    }

    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    // rings は緯度方向の分割数。r は北極 (0) から南極 (rings) への段で、角度 phi は 0〜π。
    int rings = segments / 2;

    for (int r = 0; r <= rings; ++r) {
        // 0 → π
        float phi    = math::PI * r / rings;
        float sinPhi = std::sin(phi);
        float cosPhi = std::cos(phi);

        for (int s = 0; s <= segments; ++s) {
            // 0 → 2π
            // UV seam は u=1 を残して角度だけ 0 に戻し、同じ境界位置を bit-exact に閉じる。
            float theta    = s == segments ? 0.0f : math::TWO_PI * s / segments;
            float sinTheta = std::sin(theta);
            float cosTheta = std::cos(theta);

            // sin(float PI) の非ゼロ値や signed zero で極の頂点を分離しない。
            math::Vector3 n = (r == 0 || r == rings) ? math::Vector3{0, r == 0 ? 1.0f : -1.0f, 0}
                : math::Vector3{sinPhi * cosTheta, cosPhi, sinPhi * sinTheta};
            // tangent = dPos/dTheta 方向 (正規化)
            math::Vector3 t = { -sinTheta, 0.0f, cosTheta };
            verts.push_back({
                .position = { n.x * 0.5f, n.y * 0.5f, n.z * 0.5f },
                .normal   = n,
                .tangent  = t,
                .uv       = { static_cast<float>(s) / segments, static_cast<float>(r) / rings }
            });
        }
    }

    // 隣り合う 2 段・2 列の 4 頂点から、三角形 2 枚を作る。
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            uint32_t a = r       * (segments + 1) + s;
            uint32_t b = (r + 1) * (segments + 1) + s;
            idx.insert(idx.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    }

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// 平面 (XZ 平面上の一辺 1 の正方形、上向き)。
Mesh* PrimitiveMesh::Plane(ResourceManager& resources)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::PLANE, 0);
    if (cachedMesh) {
        return cachedMesh.get();
    }

    const Vertex verts[] = {
        { .position={ -0.5f, 0.0f,  0.5f }, .normal={ 0,1,0 }, .tangent={ 1,0,0 }, .uv={ 0, 0 }},
        { .position={  0.5f, 0.0f,  0.5f }, .normal={ 0,1,0 }, .tangent={ 1,0,0 }, .uv={ 1, 0 }},
        { .position={  0.5f, 0.0f, -0.5f }, .normal={ 0,1,0 }, .tangent={ 1,0,0 }, .uv={ 1, 1 }},
        { .position={ -0.5f, 0.0f, -0.5f }, .normal={ 0,1,0 }, .tangent={ 1,0,0 }, .uv={ 0, 1 }},
    };
    const uint32_t idx[] = { 0, 1, 2,  0, 2, 3 };

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// クアッド (XY 平面上の一辺 1 の正方形、手前向き)。ビルボードや画面全体の描画などに使う。
Mesh* PrimitiveMesh::Quad(ResourceManager& resources)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::QUAD, 0);
    if (cachedMesh) {
        return cachedMesh.get();
    }

    const Vertex verts[] = {
        { .position={ -0.5f,  0.5f, 0.0f }, .normal={ 0,0,1 }, .tangent={ 1,0,0 }, .uv={ 0, 0 }},
        { .position={  0.5f,  0.5f, 0.0f }, .normal={ 0,0,1 }, .tangent={ 1,0,0 }, .uv={ 1, 0 }},
        { .position={  0.5f, -0.5f, 0.0f }, .normal={ 0,0,1 }, .tangent={ 1,0,0 }, .uv={ 1, 1 }},
        { .position={ -0.5f, -0.5f, 0.0f }, .normal={ 0,0,1 }, .tangent={ 1,0,0 }, .uv={ 0, 1 }},
    };
    const uint32_t idx[] = { 0, 1, 2,  0, 2, 3 };

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// 円柱 (高さ 1・直径 1)。上面・下面の円盤と、側面の 3 つの部分で作る。面ごとに法線が違うので、頂点は共有しない。
Mesh* PrimitiveMesh::Cylinder(ResourceManager& resources, int segments)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::CYLINDER, segments);
    if (cachedMesh) {
        return cachedMesh.get();
    }


    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    // 半径。直径 1 に合わせて 0.5。
    constexpr float r = 0.5f;

    // Top cap (normal (0,1,0))
    // winding: (center, ring[s+1], ring[s]) → cross = (0,+1,0) ✓
    uint32_t topCenter = (uint32_t)verts.size();
    verts.push_back({ .position={ 0.0f, 0.5f, 0.0f }, .normal={ 0,1,0 }, .uv={ 0.5f, 0.5f }});
    uint32_t topRing = (uint32_t)verts.size();
    for (int s = 0; s < segments; ++s) {
        float t = math::TWO_PI * s / segments;
        float c = std::cos(t), si = std::sin(t);
        verts.push_back({ .position={ c*r, 0.5f, si*r }, .normal={ 0,1,0 }, .uv={ c*0.5f+0.5f, si*0.5f+0.5f }});
    }
    for (int s = 0; s < segments; ++s) {
        idx.insert(idx.end(), {topCenter, topRing + (s + 1) % segments, topRing + s});
    }

    // Bottom cap (normal (0,-1,0))
    // winding: (center, ring[s], ring[s+1]) → cross = (0,-1,0) ✓
    AppendBottomCap(verts, idx, segments);

    // Side (outward normal (cos t, 0, sin t), tangent = theta direction)
    // winding: (T_s, B_{s+1}, B_s) and (T_s, T_{s+1}, B_{s+1}) → cross = outward ✓
    uint32_t sideTop = (uint32_t)verts.size();
    for (int s = 0; s <= segments; ++s) {
        float t = math::TWO_PI * s / segments;
        float c = std::cos(t), si = std::sin(t);
        verts.push_back({ .position={ c*r, 0.5f, si*r }, .normal={ c,0,si },
                          .tangent={ -si, 0, c }, .uv={ (float)s/segments, 0.0f }});
    }
    uint32_t sideBot = (uint32_t)verts.size();
    for (int s = 0; s <= segments; ++s) {
        float t = math::TWO_PI * s / segments;
        float c = std::cos(t), si = std::sin(t);
        verts.push_back({ .position={ c*r, -0.5f, si*r }, .normal={ c,0,si },
                          .tangent={ -si, 0, c }, .uv={ (float)s/segments, 1.0f }});
    }
    for (int s = 0; s < segments; ++s) {
        uint32_t T0 = sideTop + s, T1 = sideTop + s + 1;
        uint32_t B0 = sideBot + s, B1 = sideBot + s + 1;
        idx.insert(idx.end(), {T0, B1, B0, T0, T1, B1});
    }

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// 円錐 (高さ 1・底面の直径 1)。側面は segments 枚の三角形、底面は円盤で作る。
Mesh* PrimitiveMesh::Cone(ResourceManager& resources, int segments)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::CONE, segments);
    if (cachedMesh) {
        return cachedMesh.get();
    }


    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    constexpr float r = 0.5f;
    // Slope normal at angle t: normalize(cos(t)*h, r, sin(t)*h) with h=1.0
    // 斜面の法線の長さ |N| = sqrt(1 + r^2) = sqrt(1.25)
    // 1/sqrt(1.25)
    // 斜面の法線を正規化するための係数 (1 / 1.118...)。
    constexpr float invSlopeLen = 1.0f / 1.118033989f;

    // Side: per-segment triangle (apex, ring[s+1], ring[s])
    // winding: cross = outward ✓ (verified for θ_s=0, θ_{s+1}=π/2)
    for (int s = 0; s < segments; ++s) {
        float t0 = math::TWO_PI * s       / segments;
        float t1 = math::TWO_PI * (s + 1) / segments;
        float tm = (t0 + t1) * 0.5f;

        math::Vector3 apexN  = { std::cos(tm)*invSlopeLen, 0.5f*invSlopeLen, std::sin(tm)*invSlopeLen };
        math::Vector3 n0     = { std::cos(t0)*invSlopeLen, 0.5f*invSlopeLen, std::sin(t0)*invSlopeLen };
        math::Vector3 n1     = { std::cos(t1)*invSlopeLen, 0.5f*invSlopeLen, std::sin(t1)*invSlopeLen };

        uint32_t base = (uint32_t)verts.size();
        verts.push_back({ .position={ 0.0f,           0.5f,            0.0f           }, .normal=apexN,
                          .tangent={ -std::sin(tm), 0, std::cos(tm) }, .uv={ tm / math::TWO_PI, 0.0f }});
        verts.push_back({ .position={ std::cos(t0)*r, -0.5f, std::sin(t0)*r }, .normal=n0,
                          .tangent={ -std::sin(t0), 0, std::cos(t0) }, .uv={ t0 / math::TWO_PI, 1.0f }});
        verts.push_back({ .position={ std::cos(t1)*r, -0.5f, std::sin(t1)*r }, .normal=n1,
                          .tangent={ -std::sin(t1), 0, std::cos(t1) }, .uv={ t1 / math::TWO_PI, 1.0f }});

        idx.insert(idx.end(), {base, base + 2, base + 1});
    }

    // Bottom cap (normal (0,-1,0))
    AppendBottomCap(verts, idx, segments);

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// トーラス (ドーナツ形)。大きな円 (N 分割) の周りに、細い円 (M 分割) を並べる。
Mesh* PrimitiveMesh::Torus(ResourceManager& resources, int segments)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::TORUS, segments);
    if (cachedMesh) {
        return cachedMesh.get();
    }


    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    // major segments (around the big circle)
    int N = segments;
    // minor segments (around the tube)
    int M = segments / 2;
    // major radius
    constexpr float R = 0.35f;
    // tube radius  (R+r = 0.5 fits unit box)
    constexpr float r = 0.15f;

    for (int n = 0; n <= N; ++n) {
        float phi    = math::TWO_PI * n / N;
        float cosPhi = std::cos(phi), sinPhi = std::sin(phi);

        for (int m = 0; m <= M; ++m) {
            float theta    = math::TWO_PI * m / M;
            float cosTheta = std::cos(theta), sinTheta = std::sin(theta);

            // tangent along the phi (major) direction
            math::Vector3 t = { -sinPhi, 0.0f, cosPhi };
            verts.push_back({
                .position = { (R + r * cosTheta) * cosPhi,  r * sinTheta,  (R + r * cosTheta) * sinPhi },
                .normal   = { cosTheta * cosPhi,             sinTheta,       cosTheta * sinPhi },
                .tangent  = t,
                .uv       = { (float)n / N,  (float)m / M }
            });
        }
    }

    // winding: (a, a+1, b) and (b, a+1, b+1) → cross = outward ✓
    for (int n = 0; n < N; ++n) {
        for (int m = 0; m < M; ++m) {
            uint32_t a  =  n      * (M + 1) + m;
            uint32_t b  = (n + 1) * (M + 1) + m;
            idx.insert(idx.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    }

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

// カプセル (半球 + 円柱 + 半球)。分割数が少なすぎると丸く見えないので、最低 6 にそろえる。
Mesh* PrimitiveMesh::Capsule(ResourceManager& resources, int segments)
{
    auto& cachedMesh = resources.Lifetime().AcquireOwnedSystem<PrimitiveMeshes>().Slot(PrimitiveKind::CAPSULE, segments);
    if (cachedMesh) {
        return cachedMesh.get();
    }


    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    if (segments < 6) {
        segments = 6;
    }
    // around
    int N = segments;
    int rings = std::max(2, segments / 2);
    // hemisphere rings
    int M = std::max(1, rings / 2);

    // 頂点は、上の半球、円柱の上の輪、円柱の下の輪、下の半球の順に並べる。各区間の先頭の頂点番号を、添字の組み立てで使う。
    CapsuleLayout layout;
    layout.ringCount = M;
    layout.segmentCount = N;
    layout.topHemisphereStart = (uint32_t)verts.size();
    AppendCapsuleHemisphere(verts, N, M, true);
    layout.cylinderTopStart = (uint32_t)verts.size();
    AppendCapsuleCylinderRing(verts, N, CAPSULE_HALF_CYLINDER, 0.5f);
    layout.cylinderBottomStart = (uint32_t)verts.size();
    AppendCapsuleCylinderRing(verts, N, -CAPSULE_HALF_CYLINDER, 0.5f + 0.5f);
    layout.bottomHemisphereStart = (uint32_t)verts.size();
    AppendCapsuleHemisphere(verts, N, M, false);
    AppendCapsuleIndices(idx, layout);

    return StorePrimitiveMesh(cachedMesh, resources, verts, idx);
}

} // namespace fbzz::renderer
