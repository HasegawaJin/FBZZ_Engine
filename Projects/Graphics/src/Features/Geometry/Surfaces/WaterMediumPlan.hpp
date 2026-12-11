/// @file    WaterMediumPlan.hpp
/// @brief   水中媒質の計画 (水域候補・テーブルの配置・画面タイル) の内部宣言。PrepareWaterMediumResources が組み合わせて使う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Resources/WaterMediumViewData.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <array>
#include <cstdint>
#include <vector>
/// @note 水中媒質のテーブル・アトラスの上限、グリッド、行数の定数と、水域候補の計画に使う内部型。
namespace fbzz::renderer::water_medium {

constexpr uint32_t ATLAS_RESOLUTION = 1024u;
constexpr uint32_t MAXIMUM_TILE_RESOLUTION = 512u;
constexpr uint32_t MINIMUM_TILE_RESOLUTION = 64u;
constexpr uint32_t GRID_RESOLUTION = 16u;
constexpr uint32_t GRID_CELL_COUNT = GRID_RESOLUTION * GRID_RESOLUTION;
constexpr uint32_t SCREEN_TILE_COUNT = 16u;
constexpr uint32_t MAXIMUM_BODIES = 256u;
constexpr uint32_t MAXIMUM_BOXES_PER_BODY = 64u;
constexpr uint32_t MAXIMUM_PLUMES_PER_BODY = 64u;
constexpr uint32_t MAXIMUM_TABLE_ROWS = 65536u;
constexpr uint32_t HEADER_ROWS = 5u;
constexpr uint32_t BODY_ROWS = 12u;
constexpr uint32_t EXCLUSION_ROWS = 4u;
constexpr uint32_t PLUME_ROWS = 2u;
constexpr float MINIMUM_BOUNDS_SPAN = 1.0e-5f;

/// @brief ワールド軸に沿った 3 次元境界。
struct Bounds3 {
    math::Vector3 minimum{}; ///< ワールド軸に沿った境界の最小座標 [m]。
    math::Vector3 maximum{}; ///< ワールド軸に沿った境界の最大座標 [m]。
};

/// @brief 画面を SCREEN_TILE_COUNT x SCREEN_TILE_COUNT に分けたときの、水が見えうるタイルのビットマスク (行ごと)。
using ScreenTileRows = std::array<uint16_t, SCREEN_TILE_COUNT>;

using math::IsFinite;

/// @brief 3 行のベクトルがすべて有限か。
[[nodiscard]] inline bool IsFinite(const std::array<math::Vector4, 3>& rows)
{
    return IsFinite(rows[0]) && IsFinite(rows[1]) && IsFinite(rows[2]);
}

/// @brief 行列の全要素が有限か。
[[nodiscard]] inline bool IsFinite(const math::Matrix4& matrix)
{
    for (const auto& row : matrix.m) {
        for (float value : row) {
            if (!IsFinite(value)) {
                return false;
            }
        }
    }
    return true;
}

/// @brief 1 つの水域の、このビューで扱う範囲・検索境界・除外領域とプルームの候補。
/// @note RenderInputs の水面入力を借りる (medium)。パックの対象になる水域 1 つにつき 1 つ作る。
struct BodyCandidate {
    uint32_t inputIndex = 0; ///< RenderInputs::water 内の入力番号。
    uint64_t ownerKey = 0; ///< 水域の重複検出と無効化の報告に使う安定キー。
    int32_t priority = 0; ///< 水域が重なったときの優先度。
    const WaterMediumInput* medium = nullptr; ///< 現在の RenderInputs から借りる水域設定。
    math::Vector4 bounds{}; ///< このビューで扱うワールド XZ 境界。順序は最小 X/Z、最大 X/Z。
    math::Vector3 queryMinimum{}; ///< 除外領域とプルームの検索に使うワールド境界の下端。
    math::Vector3 queryMaximum{}; ///< 除外領域とプルームの検索に使うワールド境界の上端。
    std::vector<uint32_t> exclusionIndices; ///< medium->exclusions 内の、検索境界と重なる除外領域の番号。
    std::vector<uint32_t> plumeIndices; ///< medium->plumes 内の、検索境界と重なるプルームの番号。
    uint32_t cellMinX = 0; ///< 水域を覆う候補グリッドの最小 X セル。
    uint32_t cellMinZ = 0; ///< 水域を覆う候補グリッドの最小 Z セル。
    uint32_t cellMaxX = 0; ///< 水域を覆う候補グリッドの最大 X セル。
    uint32_t cellMaxZ = 0; ///< 水域を覆う候補グリッドの最大 Z セル。
    bool variableDepth = false; ///< 地形テクスチャから位置ごとの水深を求めるかどうか。
    float depthQuantization = 0.0f; ///< 地形に格納した水深の量子化誤差の上限 [m]。
    bool horizon = false; ///< 遠景の海面を含むように水域の XZ 境界を求めるかどうか。
    float certifiedDisplacement = 0.0f; ///< 矩形水域の内部を保証する計算に使うワールド Y の変位上限 [m]。安全余白を含む。
    float physicalMinimumY = 0.0f; ///< 水域の物理的なワールド Y 下限 [m]。
    float physicalMaximumY = 0.0f; ///< 水域の物理的なワールド Y 上限 [m]。

    /// @brief 水域の検索境界 (queryMinimum / queryMaximum) と、変位の保証量・物理的な Y 範囲を求める。
    /// @param[in] input この水域の水面入力。
    /// @return 境界が有限で順序が正しければ true。
    [[nodiscard]] bool BuildQueryBounds(const RenderWaterInput& input);

    /// @brief 検索境界と重なる除外領域とプルームの番号を集める。
    /// @return 入力が不正、または 1 水域あたりの上限を超えたら false。
    [[nodiscard]] bool GatherRelevantFeatures();
};

/// @brief 水中描画向けの検索境界と GPU 定数を作れる水域か確認する。
/// @param[in] input 水域の境界、変換と光学パラメーター。
/// @return パックに使う値が有限で、境界と距離の範囲が成立する場合は true。
[[nodiscard]] bool HasValidSource(const RenderWaterInput& input);

/// @brief カメラの視錐台の近・遠平面の角を、ワールド XZ 平面へ投影した矩形を求める。
/// @param[out] outBounds 最小 X/Z、最大 X/Z の順の矩形。失敗時は書き込まない。
[[nodiscard]] bool ComputeCameraXZBounds(const Camera& camera, math::Vector4& outBounds);

/// @brief 水域 (波・水深・光路の余白込み) が視錐台と交わるか。
[[nodiscard]] bool IsVisibleInFrustum(const RenderWaterInput& input, const math::Frustum& frustum);

/// @brief 水域の XZ 境界を、ビューの範囲と光路の届く範囲へ切り詰める。
/// @param[in] medium 水域の設定。
/// @param[in] viewBounds ComputeCameraXZBounds が返したビューの XZ 矩形。
/// @param[in] horizontalMargin 波による水平方向の余白。
/// @param[out] outBounds 切り詰めた XZ 矩形。
/// @return 結果が有限で、幅が MINIMUM_BOUNDS_SPAN を超えれば true。
[[nodiscard]] bool ClipToViewAndLightRange(const WaterMediumInput& medium, const math::Vector4& viewBounds,
    float horizontalMargin, math::Vector4& outBounds);

/// @brief 光学計算が及ぶ範囲を画面タイルへ投影し、水が見えうるタイルを rows へ書く。
/// @param[in] camera このビューの姿勢・射影。
/// @param[in] layout TAA ジッター (taaJitterNdcX・taaJitterNdcY) を持つビューの配置。
/// @param[in] bodies パック対象の水域。
/// @param[out] rows 画面タイルの行 (上から) ごとのビットマスク。
/// @return 計算できなければ false。
[[nodiscard]] bool BuildScreenTileRows(const Camera& camera, const RenderViewLayout& layout, const std::vector<BodyCandidate>& bodies,
    ScreenTileRows& rows);

/// @brief 水域の並びから GPU テーブルの行数を数え、行へ詰める。
/// @note 水域 → 格子セル → 候補の 3 層の索引と、水域・除外領域・プルームの行を RGBA32F の行列にする。
/// @note Measure で数えた値を Pack が使うので、Measure のあとに水域の並びを変えずに Pack を呼ぶこと。
class TableLayout {
public:
    /// @brief アトラスのタイル 1 辺の画素数を水域数から決める。水域が多いほど小さい。
    [[nodiscard]] static uint32_t ChooseTileResolution(uint32_t bodyCount);

    /// @brief 全水域の境界と候補数を数え、水域ごとのセル範囲を更新して、必要な行数を返す。
    /// @param[in,out] bodies 水域の並び。cellMin/Max を書き込む。
    /// @return 必要な行数。全体の境界が不正なら UINT64_MAX。
    [[nodiscard]] uint64_t Measure(std::vector<BodyCandidate>& bodies);

    /// @brief 水域の並びを GPU テーブルの行へ詰める。
    /// @param[in] bodies Measure に渡した水域の並び。
    /// @param[in] tileResolution アトラスのタイル 1 辺の画素数。
    /// @param[out] outRows テーブルの行。
    /// @param[out] outViewBodies 水域ごとのアトラスタイルの位置。
    /// @return 行数が上限内で、書いた行数が Measure の値と一致すれば true。
    [[nodiscard]] bool Pack(const std::vector<BodyCandidate>& bodies, uint32_t tileResolution,
        std::vector<math::Vector4>& outRows, std::vector<WaterMediumViewBody>& outViewBodies) const;

private:
    math::Vector4 m_globalBounds{}; ///< 全水域の XZ 境界の和。最小 X/Z、最大 X/Z の順。
    uint64_t m_candidateCount = 0; ///< 格子セルごとの候補の総数。
    uint64_t m_exclusionCount = 0; ///< 全水域の除外領域の総数。
    uint64_t m_plumeCount = 0; ///< 全水域のプルームの総数。
};
}
