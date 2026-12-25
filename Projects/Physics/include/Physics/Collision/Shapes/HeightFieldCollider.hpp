/// @file    HeightFieldCollider.hpp
/// @brief   ハイトマップ地形向け最適化コライダー。
/// @author  Hasegawa Jin
/// @date    2026-06-16

/// @note 均一な格子を使い、ローカルの頂点・添字の配列を持たずにワールド三角形を生成する。
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Collision/BroadPhase/BVHNode.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::physics
{

class HeightFieldCollider : public Collider
{
public:
    /// @brief 高さサンプルの格子から高さ場を作り、BVH を構築する。
    /// @param[in] heightSamples 行優先、値域 [-1, 1]。maxHeight を掛けた値がローカル高さ。
    /// @param[in] rowCount 行数（ローカル Z 方向）。
    /// @param[in] columnCount 列数（ローカル X 方向）。
    /// @param[in] cellSize 高さサンプル間の間隔 [m]。
    /// @param[in] maxHeight 正規化した高さへ掛ける尺度 [m]。
    /// @param[in] holeMask セルの行優先配列。非 0 が穴で、空またはセル数と違う配列は穴なしとして扱う。
    /// @see Docs/design/terrain-layers.md §4 穴
    FBZZ_PHYSICS_API HeightFieldCollider(const std::vector<float>& heightSamples,
                                        int rowCount, int columnCount,
                                        float cellSize, float maxHeight,
                                        std::vector<std::uint8_t> holeMask = {});

    AABB         GetAABB() const override { return m_worldAABB; }
    ColliderType GetType() const override { return ColliderType::HEIGHT_FIELD; }

    /// @brief 姿勢だけの変更は、格子と三角形の対応を保ったまま BVH の境界を更新する。
    FBZZ_PHYSICS_API void Update(const math::Vector3& worldPosition,
                                const math::Quaternion& worldRotation) override;
    /// @brief スケールを含むワールド変換を反映して BVH を更新する。
    /// @param[in] worldPosition 高さ場のワールド位置 [m]。
    /// @param[in] worldRotation 高さ場のワールド姿勢。
    /// @param[in] worldScale 軸別スケール。
    FBZZ_PHYSICS_API void UpdateWithScale(const math::Vector3& worldPosition,
                                         const math::Quaternion& worldRotation,
                                         const math::Vector3& worldScale);

    /// @brief 高さサンプルを置き換え、BVH を再構築する。
    /// @note 高さや穴が変わったときは格子を置き換えて BVH を再構築する。
    /// @param[in] heightSamples 新しい高さサンプル。規約はコンストラクタと同じ。
    /// @param[in] rowCount 行数（ローカル Z 方向）。
    /// @param[in] columnCount 列数（ローカル X 方向）。
    /// @param[in] cellSize 高さサンプル間の間隔 [m]。
    /// @param[in] maxHeight 正規化した高さへ掛ける尺度 [m]。
    /// @param[in] holeMask コンストラクタと同じ規約。空なら穴なし。
    FBZZ_PHYSICS_API void Rebuild(const std::vector<float>& heightSamples,
                                 int rowCount, int columnCount,
                                 float cellSize, float maxHeight,
                                 std::vector<std::uint8_t> holeMask = {});

    const BVHTree& GetBVH() const { return m_bvh; }

    /// @return 指定したセルが穴なら true。範囲外は false。
    [[nodiscard]] FBZZ_PHYSICS_API bool IsHoleCell(int cellColumn, int cellRow) const;
    /// @return 穴マスク。穴なしなら空。
    const std::vector<std::uint8_t>& GetHoles() const { return m_holeMask; }

    /// @return 格子点のワールド座標。
    /// @param[in] vertexColumn 頂点の列番号。0 以上 GetCols() 未満。
    /// @param[in] vertexRow 頂点の行番号。0 以上 GetRows() 未満。
    [[nodiscard]] math::Vector3 WorldVertex(int vertexColumn, int vertexRow) const { return ToWorld(LocalVertex(vertexColumn, vertexRow)); }

    int   GetRows()      const { return m_rowCount; }
    int   GetCols()      const { return m_columnCount; }
    float GetCellSize()  const { return m_cellSize; }
    float GetMaxHeight() const { return m_maxHeight; }

    /// @brief 形の版。形か姿勢が変わるたびに進む。可視化が、前に作った線をまだ使えるか調べるために読む。
    [[nodiscard]] uint64_t GetShapeRevision() const { return m_shapeRevision; }

private:
    int   m_rowCount = 0; ///< 高さサンプルの行数。ローカル Z 方向。
    int   m_columnCount = 0; ///< 高さサンプルの列数。ローカル X 方向。
    float m_cellSize  = 1.0f; ///< 高さサンプル間のローカル間隔 [m]。
    float m_maxHeight = 1.0f; ///< 正規化された高さサンプルへ掛ける局所の高さ尺度 [m]。

    std::vector<float> m_heightSamples; ///< セルの頂点に対応する行優先の正規化高さサンプル。
    std::vector<std::uint8_t> m_holeMask; ///< @note 空、またはセル数と同じ長さ。

    BVHTree m_bvh; ///< 高さ場のワールド三角形を問い合わせるための BVH。
    uint64_t m_shapeRevision = 0; ///< 三角形を作り直すか置き直すたびに進める番号。
    AABB    m_worldAABB; ///< 更新済み高さ場のワールド境界 [m]。

    math::Vector3    m_worldPosition; ///< 高さ場を配置するワールド位置 [m]。
    math::Quaternion m_worldRotation; ///< 高さ場の局所軸を回転するワールド姿勢。
    math::Vector3    m_worldScale = { 1.f, 1.f, 1.f }; ///< 高さ場の局所位置に掛ける軸別スケール。

    /// @brief 格子点のローカル座標を返す。
    /// @param[in] vertexColumn 頂点の列番号。
    /// @param[in] vertexRow 頂点の行番号。
    FBZZ_PHYSICS_API math::Vector3 LocalVertex(int vertexColumn, int vertexRow) const;
    /// @brief ローカル座標へ scale → rotation → translation を掛ける。
    FBZZ_PHYSICS_API math::Vector3 ToWorld(const math::Vector3& localPosition) const;

    /// @brief 穴を除いた全セルを、現在の変換でワールド空間の三角形へ展開する。
    [[nodiscard]] std::vector<Triangle> BuildWorldTriangles() const;
    /// @brief 三角形の入力上の番号から格子を逆算し、BVH の葉への所属を維持する。
    void UpdateWorldTriangles(std::vector<Triangle>& worldTriangles) const;

    /// @brief 穴マスクの大きさがセル数と違う、または穴が 1 つも無いなら空にする。
    FBZZ_PHYSICS_API void SanitizeHoles();
    /// @brief 現在の transform を使って BVH をフル再構築する。
    FBZZ_PHYSICS_API void RebuildBVH();
    /// @brief 木の構造はそのままに、現在の transform で三角形を置き直して AABB を refit する。
    FBZZ_PHYSICS_API void RefitTransform();
};

} // namespace fbzz::physics
