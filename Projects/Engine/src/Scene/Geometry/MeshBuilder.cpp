/// @file    MeshBuilder.cpp
/// @brief   MeshBuilder の形状生成と加工
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Geometry/MeshBuilder.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_map>

namespace fbzz::scene {

namespace {

constexpr float kPi    = 3.14159265358979323846f;
constexpr float kTwoPi = kPi * 2.0f;

/// 面の向きの規約 (この規約が全形状の頂点順序を決めている):
///   三角形 (a, b, c) が表を向くのは、法線 N が N = Cross(c - a, b - a) を満たすとき。
///   PrimitiveMesh::Quad が採っている «法線側から見て時計回りが表» と同じ意味。
///
/// 曲面 p(s, t) を格子で張るときは、外向き法線が N = Cross(∂p/∂s, ∂p/∂t) になるよう
/// パラメータの順番を選び、AddQuad(p(s0,t1), p(s1,t1), p(s1,t0), p(s0,t0)) で 1 マスを積む。
math::Vector3 FaceNormal(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c)
{
    return math::Vector3::Cross(c - a, b - a);
}

/// 軸から正規直交基底を作る。Cross(up, axis) == right が成り立つ並びにしてある
/// (外向き法線がこの関係に依存している)。
void AxisBasis(const math::Vector3& axis, math::Vector3& outAxis,
               math::Vector3& outRight, math::Vector3& outUp)
{
    outAxis = axis.NormalizedOr(math::Vector3::UP);
    const math::Vector3 reference =
        std::fabs(outAxis.y) > 0.99f ? math::Vector3::RIGHT : math::Vector3::UP;
    outRight = math::Vector3::Cross(reference, outAxis).NormalizedOr(math::Vector3::RIGHT);
    outUp    = math::Vector3::Cross(outAxis, outRight);
}

math::Vector3 TransformPoint(const math::Matrix4& matrix, const math::Vector3& point)
{
    return (matrix * math::Vector4(point, 1.0f)).XYZ();
}

math::Vector3 TransformDirection(const math::Matrix4& matrix, const math::Vector3& direction)
{
    return (matrix * math::Vector4(direction, 0.0f)).XYZ();
}

} // namespace

/// @name 状態

void MeshBuilder::Clear()
{
    m_vertices.clear();
    m_indices.clear();
}

void MeshBuilder::Reserve(std::size_t vertexCount, std::size_t indexCount)
{
    m_vertices.reserve(vertexCount);
    m_indices.reserve(indexCount);
}

/// @name 手組み

uint32_t MeshBuilder::Push(const math::Vector3& position, const math::Vector3& normal,
                           const math::Vector2& uv)
{
    const uint32_t index = static_cast<uint32_t>(m_vertices.size());
    m_vertices.push_back(MeshVertex{ position, normal, math::Vector3::RIGHT, uv, m_color });
    return index;
}

uint32_t MeshBuilder::AddVertex(const MeshVertex& vertex)
{
    const uint32_t index = static_cast<uint32_t>(m_vertices.size());
    m_vertices.push_back(vertex);
    return index;
}

uint32_t MeshBuilder::AddVertex(const math::Vector3& position, const math::Vector3& normal,
                                const math::Vector2& uv)
{
    return Push(position, normal, uv);
}

uint32_t MeshBuilder::AddVertex(const math::Vector3& position, const math::Vector3& normal,
                                const math::Vector2& uv, const math::Vector4& color)
{
    const uint32_t index = static_cast<uint32_t>(m_vertices.size());
    m_vertices.push_back(MeshVertex{ position, normal, math::Vector3::RIGHT, uv, color });
    return index;
}

void MeshBuilder::AddTriangle(uint32_t a, uint32_t b, uint32_t c)
{
    m_indices.push_back(a);
    m_indices.push_back(b);
    m_indices.push_back(c);
}

void MeshBuilder::AddQuad(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    AddTriangle(a, b, c);
    AddTriangle(a, c, d);
}

/// @name 形状

void MeshBuilder::AddQuad(const math::Vector3& center, const math::Vector3& right,
                          const math::Vector3& up)
{
    const math::Vector3 normal = math::Vector3::Cross(right, up).NormalizedOr(math::Vector3::FORWARD);
    const math::Vector3 tangent = right.NormalizedOr(math::Vector3::RIGHT);

    const uint32_t base = static_cast<uint32_t>(m_vertices.size());
    Push(center - right + up, normal, { 0.0f, 0.0f });
    Push(center + right + up, normal, { 1.0f, 0.0f });
    Push(center + right - up, normal, { 1.0f, 1.0f });
    Push(center - right - up, normal, { 0.0f, 1.0f });
    for (uint32_t i = 0; i < 4; ++i) {
        m_vertices[base + i].tangent = tangent;
    }

    AddQuad(base, base + 1, base + 2, base + 3);
}

void MeshBuilder::AddSphere(const math::Vector3& center, float radius, int segments, int rings)
{
    const int seg  = (std::max)(3, segments);
    const int ring = (std::max)(2, rings);
    const uint32_t base = static_cast<uint32_t>(m_vertices.size());
    const int stride = seg + 1;

    // s = 経度 θ, t = 緯度 φ。Cross(∂p/∂θ, ∂p/∂φ) が外向きになる並び。
    for (int j = 0; j <= ring; ++j) {
        const float v   = static_cast<float>(j) / static_cast<float>(ring);
        const float phi = v * kPi;
        const float sinPhi = std::sin(phi);
        const float cosPhi = std::cos(phi);
        for (int i = 0; i <= seg; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(seg);
            const float theta = u * kTwoPi;
            const math::Vector3 normal{ sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta) };
            const uint32_t index = Push(center + normal * radius, normal, { u, v });
            m_vertices[index].tangent =
                math::Vector3{ -std::sin(theta), 0.0f, std::cos(theta) }.NormalizedOr(math::Vector3::RIGHT);
        }
    }

    for (int j = 0; j < ring; ++j) {
        for (int i = 0; i < seg; ++i) {
            const uint32_t s0t0 = base + static_cast<uint32_t>(j * stride + i);
            const uint32_t s1t0 = s0t0 + 1;
            const uint32_t s0t1 = s0t0 + static_cast<uint32_t>(stride);
            const uint32_t s1t1 = s0t1 + 1;
            AddQuad(s0t1, s1t1, s1t0, s0t0);
        }
    }
}

void MeshBuilder::AddDisc(const math::Vector3& center, const math::Vector3& normal,
                          float radius, int segments, float innerRadius)
{
    const int seg = (std::max)(3, segments);
    math::Vector3 n, right, up;
    AxisBasis(normal, n, right, up);
    const float inner = (std::clamp)(innerRadius, 0.0f, radius);

    // s = 半径, t = 角度 の順にすると Cross(∂p/∂s, ∂p/∂t) が n を向く。
    const uint32_t base = static_cast<uint32_t>(m_vertices.size());
    for (int j = 0; j <= seg; ++j) {
        const float t     = static_cast<float>(j) / static_cast<float>(seg);
        const float theta = t * kTwoPi;
        const float cosTheta = std::cos(theta);
        const float sinTheta = std::sin(theta);
        const math::Vector3 radial = right * cosTheta + up * sinTheta;
        for (int i = 0; i <= 1; ++i) {
            const float rho   = i == 0 ? inner : radius;
            const float scale = radius > 0.0f ? rho / radius : 0.0f;
            const uint32_t index = Push(center + radial * rho, n,
                                        { 0.5f + cosTheta * scale * 0.5f,
                                          0.5f + sinTheta * scale * 0.5f });
            m_vertices[index].tangent = right;
        }
    }

    for (int j = 0; j < seg; ++j) {
        const uint32_t t0Inner = base + static_cast<uint32_t>(j * 2);
        const uint32_t t0Outer = t0Inner + 1;
        const uint32_t t1Inner = t0Inner + 2;
        const uint32_t t1Outer = t0Inner + 3;
        if (inner <= 0.0f) {
            // 内側は 1 点に潰れるので三角形 1 枚で足りる。
            AddTriangle(t1Inner, t1Outer, t0Outer);
        } else {
            AddQuad(t1Inner, t1Outer, t0Outer, t0Inner);
        }
    }
}

void MeshBuilder::AddPolygon(std::span<const math::Vector3> points, const math::Vector3& normal)
{
    if (points.size() < 3) {
        return;
    }
    const math::Vector3 n = normal.NormalizedOr(math::Vector3::UP);
    math::Vector3 axis, right, up;
    AxisBasis(n, axis, right, up);

    math::Vector3 centroid = math::Vector3::ZERO;
    for (const math::Vector3& point : points) {
        centroid += point;
    }
    centroid = centroid / static_cast<float>(points.size());

    const uint32_t base = static_cast<uint32_t>(m_vertices.size());
    for (const math::Vector3& point : points) {
        // UV は重心を原点にした平面座標。絶対座標のままだと桁が大きくなりタイリングが破綻する。
        const math::Vector3 local = point - centroid;
        const uint32_t index = Push(point, n,
            { math::Vector3::Dot(local, right), math::Vector3::Dot(local, up) });
        m_vertices[index].tangent = right;
    }
    const uint32_t count = static_cast<uint32_t>(points.size());
    for (uint32_t i = 1; i + 1 < count; ++i) {
        AddTriangle(base, base + i, base + i + 1);
    }
}

/// @name 加工

void MeshBuilder::Transform(const math::Matrix4& matrix)
{
    TransformRange(0, static_cast<uint32_t>(m_vertices.size()), matrix);
}

void MeshBuilder::TransformRange(uint32_t firstVertex, uint32_t count, const math::Matrix4& matrix)
{
    const math::Matrix4 normalMatrix = math::Matrix4::InverseTransposeAffine(matrix);
    const uint32_t last = (std::min)(static_cast<uint32_t>(m_vertices.size()), firstVertex + count);
    for (uint32_t i = firstVertex; i < last; ++i) {
        MeshVertex& vertex = m_vertices[i];
        vertex.position = TransformPoint(matrix, vertex.position);
        vertex.normal   = TransformDirection(normalMatrix, vertex.normal)
                              .NormalizedOr(math::Vector3::UP);
        vertex.tangent  = TransformDirection(matrix, vertex.tangent)
                              .NormalizedOr(math::Vector3::RIGHT);
    }
}

void MeshBuilder::Append(const MeshBuilder& other)
{
    const uint32_t offset = static_cast<uint32_t>(m_vertices.size());
    m_vertices.insert(m_vertices.end(), other.m_vertices.begin(), other.m_vertices.end());
    m_indices.reserve(m_indices.size() + other.m_indices.size());
    for (uint32_t index : other.m_indices) {
        m_indices.push_back(index + offset);
    }
}

void MeshBuilder::Append(const MeshBuilder& other, const math::Matrix4& matrix)
{
    const uint32_t offset = static_cast<uint32_t>(m_vertices.size());
    Append(other);
    TransformRange(offset, static_cast<uint32_t>(other.m_vertices.size()), matrix);
}

void MeshBuilder::RecalculateNormals()
{
    for (MeshVertex& vertex : m_vertices) {
        vertex.normal = math::Vector3::ZERO;
    }

    // 正規化しない面法線をそのまま足すと、面積が大きい面ほど強く効く (面積重み付き)。
    for (std::size_t i = 0; i + 2 < m_indices.size(); i += 3) {
        const uint32_t ia = m_indices[i];
        const uint32_t ib = m_indices[i + 1];
        const uint32_t ic = m_indices[i + 2];
        if (ia >= m_vertices.size() || ib >= m_vertices.size() || ic >= m_vertices.size()) {
            continue;
        }
        const math::Vector3 normal = FaceNormal(m_vertices[ia].position,
                                                m_vertices[ib].position,
                                                m_vertices[ic].position);
        m_vertices[ia].normal += normal;
        m_vertices[ib].normal += normal;
        m_vertices[ic].normal += normal;
    }

    for (MeshVertex& vertex : m_vertices) {
        vertex.normal = vertex.normal.NormalizedOr(math::Vector3::UP);
    }
}

void MeshBuilder::RecalculateTangents()
{
    std::vector<math::Vector3> accumulated(m_vertices.size(), math::Vector3::ZERO);

    for (std::size_t i = 0; i + 2 < m_indices.size(); i += 3) {
        const uint32_t ia = m_indices[i];
        const uint32_t ib = m_indices[i + 1];
        const uint32_t ic = m_indices[i + 2];
        if (ia >= m_vertices.size() || ib >= m_vertices.size() || ic >= m_vertices.size()) {
            continue;
        }

        const math::Vector3 edge1 = m_vertices[ib].position - m_vertices[ia].position;
        const math::Vector3 edge2 = m_vertices[ic].position - m_vertices[ia].position;
        const float du1 = m_vertices[ib].uv.x - m_vertices[ia].uv.x;
        const float dv1 = m_vertices[ib].uv.y - m_vertices[ia].uv.y;
        const float du2 = m_vertices[ic].uv.x - m_vertices[ia].uv.x;
        const float dv2 = m_vertices[ic].uv.y - m_vertices[ia].uv.y;

        // UV が潰れている面は接線を決められない。寄与を捨てて隣の面に任せる。
        const float determinant = du1 * dv2 - du2 * dv1;
        if (std::fabs(determinant) < 1e-12f) {
            continue;
        }
        const float inverse = 1.0f / determinant;
        const math::Vector3 tangent = (edge1 * dv2 - edge2 * dv1) * inverse;

        accumulated[ia] += tangent;
        accumulated[ib] += tangent;
        accumulated[ic] += tangent;
    }

    for (std::size_t i = 0; i < m_vertices.size(); ++i) {
        const math::Vector3& normal = m_vertices[i].normal;
        // Gram-Schmidt で法線に直交させる。どの面からも寄与が無かった頂点は既定軸へ逃がす。
        const math::Vector3 projected =
            accumulated[i] - normal * math::Vector3::Dot(normal, accumulated[i]);
        m_vertices[i].tangent = projected.NormalizedOr(math::Vector3::RIGHT);
    }
}

void MeshBuilder::FlipNormals()
{
    for (MeshVertex& vertex : m_vertices) {
        vertex.normal = -vertex.normal;
    }
}

void MeshBuilder::Subdivide(int levels)
{
    for (int level = 0; level < levels; ++level) {
        if (m_indices.empty()) {
            return;
        }

        // 稜線ごとに中点を 1 個だけ作る。作り直すと隣の面と頂点が割れて隙間になる。
        std::unordered_map<uint64_t, uint32_t> midpoints;
        const auto midpoint = [&](uint32_t a, uint32_t b) {
            const uint64_t key = a < b
                ? (static_cast<uint64_t>(a) << 32) | b
                : (static_cast<uint64_t>(b) << 32) | a;
            const auto found = midpoints.find(key);
            if (found != midpoints.end()) {
                return found->second;
            }

            const MeshVertex& va = m_vertices[a];
            const MeshVertex& vb = m_vertices[b];
            MeshVertex mid;
            mid.position = (va.position + vb.position) * 0.5f;
            mid.normal   = ((va.normal + vb.normal) * 0.5f).NormalizedOr(va.normal);
            mid.tangent  = ((va.tangent + vb.tangent) * 0.5f).NormalizedOr(va.tangent);
            mid.uv       = { (va.uv.x + vb.uv.x) * 0.5f, (va.uv.y + vb.uv.y) * 0.5f };
            mid.color    = { (va.color.x + vb.color.x) * 0.5f, (va.color.y + vb.color.y) * 0.5f,
                             (va.color.z + vb.color.z) * 0.5f, (va.color.w + vb.color.w) * 0.5f };

            const uint32_t index = static_cast<uint32_t>(m_vertices.size());
            m_vertices.push_back(mid);
            midpoints.emplace(key, index);
            return index;
        };

        std::vector<uint32_t> next;
        next.reserve(m_indices.size() * 4);
        for (std::size_t i = 0; i + 2 < m_indices.size(); i += 3) {
            const uint32_t a = m_indices[i];
            const uint32_t b = m_indices[i + 1];
            const uint32_t c = m_indices[i + 2];
            const uint32_t ab = midpoint(a, b);
            const uint32_t bc = midpoint(b, c);
            const uint32_t ca = midpoint(c, a);
            // 4 枚とも元の三角形と同じ巻き順で並べる (裏返さない)。
            const uint32_t subTriangles[4][3] = {
                { a, ab, ca }, { ab, b, bc }, { ca, bc, c }, { ab, bc, ca }
            };
            for (const auto& tri : subTriangles) {
                next.push_back(tri[0]);
                next.push_back(tri[1]);
                next.push_back(tri[2]);
            }
        }
        m_indices = std::move(next);
    }
}

} // namespace fbzz::scene
