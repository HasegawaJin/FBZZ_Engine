/// @file    MeshBuilder.hpp
/// @brief   スクリプトから手続き的にメッシュを組み立てる CPU 側の作業台
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Api.hpp>

#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::scene {

/// @note MeshBuilder が積む頂点。GPU へ渡す並びそのままなので変換コピーが要らない。
using MeshVertex = renderer::Vertex;

/// @brief 手続きメッシュの «どこが変わったか»。
/// @note トポロジを変えずに頂点だけ動かす演出 (脈動・波打ち・なびき) ではインデックスバッファが変わらないため、頂点だけの更新を明示できるようにする。
enum class MeshDirty {
    None,      ///< @note 変更なし。アップロードしない。
    Vertices,  ///< @note 頂点だけ変わった。インデックスバッファには触らない。
    All        ///< @note 頂点数・三角形が変わった。両方を上げ直す。
};

/// @note 頂点とインデックスを積み上げてメッシュ 1 個ぶんの形を作る。

/// @note GPU リソースには触れない純粋な CPU 側のデータで、アップロードは
/// @note ScriptMeshProxy::Apply → RuntimeMeshSystem が LateUpdate に行う。
/// @note スクリプトのフィールドとして持ち続けても、毎フレーム作り直しても構わない。

/// @note 座標系はすべてオブジェクトのローカル空間。ワールド空間で組みたい場合は
/// @note GameObject を原点に置くか、Transform() で自分で移す。
class MeshBuilder {
public:
    /// @name 状態
    /// @{

    /// @brief 積んだ頂点と添字をすべて消す。
    FBZZ_ENGINE_API void Clear();
    /// @brief 頂点と添字の領域を確保する。
    /// @param[in] vertexCount 頂点数。
    /// @param[in] indexCount 添字数。
    /// @note 積む量が読めているときに確保しておく。毎フレーム組み直す形では効きが大きい。
    FBZZ_ENGINE_API void Reserve(std::size_t vertexCount, std::size_t indexCount);

    /// @brief 三角形が 1 つも無いか返す。
    [[nodiscard]] bool     Empty()         const { return m_indices.empty(); }
    /// @brief 頂点数を返す。
    [[nodiscard]] uint32_t VertexCount()   const { return static_cast<uint32_t>(m_vertices.size()); }
    /// @brief 添字数を返す。
    [[nodiscard]] uint32_t IndexCount()    const { return static_cast<uint32_t>(m_indices.size()); }
    /// @brief 三角形の数を返す。
    [[nodiscard]] uint32_t TriangleCount() const { return static_cast<uint32_t>(m_indices.size() / 3); }

    /// @brief 頂点の配列を返す。
    /// @note 積んだ頂点への直接アクセス。トポロジを変えずに頂点だけ動かす演出に使う。
    [[nodiscard]] std::vector<MeshVertex>&       Vertices()       { return m_vertices; }
    /// @brief 頂点の配列を返す (const 版)。
    [[nodiscard]] const std::vector<MeshVertex>& Vertices() const { return m_vertices; }
    /// @brief 添字の配列を返す。
    [[nodiscard]] std::vector<uint32_t>&         Indices()        { return m_indices; }
    /// @brief 添字の配列を返す (const 版)。
    [[nodiscard]] const std::vector<uint32_t>&   Indices()  const { return m_indices; }
    /// @}

    /// @name 手組み
    /// @{

    /// @brief 頂点を 1 つ足す。
    /// @param[in] vertex 足す頂点。
    /// @return 足した頂点の添字。
    /// @note 頂点を 1 個足してその添字を返す。
    FBZZ_ENGINE_API uint32_t AddVertex(const MeshVertex& vertex);
    /// @brief 位置・法線・UV を指定して頂点を足す。現在の既定色を使う。
    /// @param[in] position 位置。
    /// @param[in] normal 法線。
    /// @param[in] uv UV 座標。
    /// @return 足した頂点の添字。
    FBZZ_ENGINE_API uint32_t AddVertex(const math::Vector3& position,
                       const math::Vector3& normal,
                       const math::Vector2& uv);
    /// @brief 頂点を足す。頂点ごとに色を指定する。
    /// @param[in] position 位置。
    /// @param[in] normal 法線。
    /// @param[in] uv UV 座標。
    /// @param[in] color 頂点色 (RGBA)。
    /// @return 足した頂点の添字。
    FBZZ_ENGINE_API uint32_t AddVertex(const math::Vector3& position,
                       const math::Vector3& normal,
                       const math::Vector2& uv,
                       const math::Vector4& color);

    /// @brief 三角形を 1 枚足す。
    /// @param[in] a 1 つ目の頂点の添字。
    /// @param[in] b 2 つ目の頂点の添字。
    /// @param[in] c 3 つ目の頂点の添字。
    /// @note 時計回りが表 (DirectX 左手系の既定カリング)。
    FBZZ_ENGINE_API void AddTriangle(uint32_t a, uint32_t b, uint32_t c);
    /// @brief 四角形を 1 枚足す。
    /// @param[in] a 1 つ目の頂点の添字。
    /// @param[in] b 2 つ目の頂点の添字。
    /// @param[in] c 3 つ目の頂点の添字。
    /// @param[in] d 4 つ目の頂点の添字。
    /// @note 四角形を a-b-c / a-c-d の 2 枚に割る。
    FBZZ_ENGINE_API void AddQuad(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
    /// @}

    /// @name 色
    /// @{

    /// @brief 以降に積む頂点の既定色を設定する。
    /// @param[in] color 既定色。
    /// @note これ以降に積む頂点の既定色。形状ヘルパーもこの色を使う。
    void SetColor(const math::Vector4& color) { m_color = color; }
    /// @}

    /// @name 形状
    /// @{
    /// @note すべて「今ある内容へ足す」。連続して呼べば 1 メッシュに複数の形が入る。

    /// @brief 中心と 2 本の半径ベクトルで板を足す。
    /// @param[in] center 中心。
    /// @param[in] right 右方向の半径ベクトル。
    /// @param[in] up 上方向の半径ベクトル。
    /// @note right / up が板の半径ベクトル (長さがそのまま半分の大きさ)。
    FBZZ_ENGINE_API void AddQuad(const math::Vector3& center,
                 const math::Vector3& right,
                 const math::Vector3& up);
    /// @brief 球を足す。
    /// @param[in] center 中心。
    /// @param[in] radius 半径。
    /// @param[in] segments 経度方向の分割数。
    /// @param[in] rings 極から極までの段数。
    /// @note 経緯度分割の球。rings は極から極までの段数。
    FBZZ_ENGINE_API void AddSphere(const math::Vector3& center, float radius, int segments = 24, int rings = 16);
    /// @}

    /// @name 加工
    /// @{

    /// @brief すべての頂点を行列で変換する。
    /// @param[in] matrix 変換行列。
    FBZZ_ENGINE_API void Transform(const math::Matrix4& matrix);
    /// @brief 頂点の範囲を行列で変換する。
    /// @param[in] firstVertex 先頭の頂点の添字。
    /// @param[in] count 変換する頂点数。
    /// @param[in] matrix 変換行列。
    FBZZ_ENGINE_API void TransformRange(uint32_t firstVertex, uint32_t count, const math::Matrix4& matrix);

    /// @brief 別の builder の内容を取り込む。
    /// @param[in] other 取り込む builder。
    /// @note 別の builder の内容を取り込む。添字は自動でずらす。
    FBZZ_ENGINE_API void Append(const MeshBuilder& other);
    /// @brief 別の builder の内容を行列で変換して取り込む。
    /// @param[in] other 取り込む builder。
    /// @param[in] matrix 変換行列。
    FBZZ_ENGINE_API void Append(const MeshBuilder& other, const math::Matrix4& matrix);

    /// @note 面法線を面積重み付きで頂点へ平均する。手組みした後は基本これを呼ぶ。
    FBZZ_ENGINE_API void RecalculateNormals();
    /// @note UV から接線を求める。法線マップを使うマテリアルで要る。
    FBZZ_ENGINE_API void RecalculateTangents();
    /// @}

private:
    /// @note 現在の色を乗せて頂点を積む内部用。
    FBZZ_ENGINE_API uint32_t Push(const math::Vector3& position, const math::Vector3& normal, const math::Vector2& uv);

    std::vector<MeshVertex> m_vertices; ///< 積んだ頂点。
    std::vector<uint32_t>   m_indices; ///< 積んだ三角形の頂点番号。
    math::Vector4           m_color{ 1.0f, 1.0f, 1.0f, 1.0f }; ///< 以降に積む頂点へ乗せる現在の色。
};

} // namespace fbzz::scene
