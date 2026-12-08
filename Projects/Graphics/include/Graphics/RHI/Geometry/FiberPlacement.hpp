/// @file    FiberPlacement.hpp
/// @brief   UV に依存しない表面ペイントと決定的なチャンク単位の草配置。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <array>
#include <functional>
#include <map>

namespace fbzz::renderer {
inline constexpr uint32_t FIBER_MAX_PAINT_CELLS = 1048576;
inline constexpr uint32_t FIBER_MAX_PLACEMENT_BLADES = 2000000;

struct FiberPaintValue {
    float density = 1.0f;  ///< 草の密度の倍率。
    float length = 1.0f;  ///< 草の長さの倍率。
    /// @brief 同じペイント値かを比較する。
    bool operator==(const FiberPaintValue&) const = default;
};
/// @note セルは元三角形番号と重心座標の格子に結合する。位置・UV・GPU 資源を保存しない。
struct FiberPaintData {
    uint64_t meshSignature = 0;  ///< ペイント対象メッシュの署名。署名が違うデータは別メッシュのものとして扱う。
    float cellSize = 0.5f;  ///< ペイントセル分割の目標辺長 [m] (メッシュのローカル空間)。
    FiberPaintValue defaults;  ///< ペイントされていないセルに使う既定値。
    std::map<uint64_t, FiberPaintValue> cells;  ///< 元三角形番号と重心座標格子から作ったキーごとのペイント値。
    /// @brief 同じペイントデータかを比較する。
    bool operator==(const FiberPaintData&) const = default;
};
enum class FiberPaintMode { DENSITY, LENGTH, SMOOTH };
struct FiberPaintStroke {
    math::Vector3 from{}, to{};  ///< ストローク線分の始点と終点 (ワールド空間 [m])。
    float radius = 2.0f;  ///< ブラシ半径 [m]。
    float target = 1.0f;  ///< DENSITY / LENGTH で目標にする値 [0,1]。
    float softness = 0.35f;  ///< 縁へ向かう重みの減衰幅 [0,1]。0 なら縁まで一定。
    float maxSlope = 55.0f;  ///< 塗る面の最大傾斜角 [度、0..90]。
    FiberPaintMode mode = FiberPaintMode::DENSITY;  ///< ストロークが変更する値の種類。
};
struct FiberPlacementOptions {
    float density = 200.0f;  ///< ワールド面積 [m²] あたりの草の本数。
    float width = 0.015f;  ///< 草 1 本の幅 [m]。
    float chunkSize = 4.0f;  ///< 配置を再生成する単位となるチャンクの 1 辺 [m]。
    float maxSlope = 55.0f;  ///< 草を生やす面の最大傾斜角 [度]。
    uint32_t seed = 1;  ///< 決定的な乱数配置の種。
    uint32_t maxBlades = 1000000;  ///< 配置する草の総本数の上限。
    math::Matrix4 world = math::Matrix4::Identity();  ///< メッシュのローカル空間からワールド空間への変換。
};
/// @note タイルの原点・辺は Mesh のローカル空間。境界タイルは三角形、内部タイルは平行四辺形。
struct FiberPlacementTile {
    uint64_t key = 0;  ///< タイルを識別するキー。
    uint32_t triangle = 0;  ///< 元三角形の番号。
    uint32_t divisions = 1;  ///< タイル辺の分割数。
    math::Vector3 origin{}, edgeU{}, edgeV{}, normal{};  ///< タイルの原点・辺 U/V・法線 (メッシュのローカル空間)。
    math::Vector2 uv{}, uvU{}, uvV{};  ///< タイル原点の UV と辺 U/V に沿った UV 差分。
    bool half = false;  ///< true なら三角形タイル (平行四辺形の半分)。
};
struct FiberPlacementChunk {
    std::array<int, 3> cell{};  ///< チャンクの整数格子座標。
    std::vector<FiberPlacementTile> tiles;  ///< チャンクに属するタイル。
    std::vector<FiberBladeRoot> roots;  ///< タイルから生成した草の根元。
    math::Vector3 center{};  ///< チャンクの境界球の中心。
    float radius = 0;  ///< チャンクの境界球の半径。
    uint64_t contentSignature = 0;  ///< タイルとペイント値から求めた内容署名。変わったときだけ根元を再生成する。
    uint64_t revision = 0;  ///< チャンクを更新するたびに増える版番号。
};
/// @note 根元は派生キャッシュ。ペイント変更時は内容署名が変わったチャンクだけ再生成する。
struct FiberPlacementCache {
    uint64_t layoutSignature = 0;  ///< メッシュのレイアウト署名。
    uint64_t optionsSignature = 0;  ///< 配置オプションの署名。
    uint64_t revision = 0;  ///< キャッシュ全体の版番号。
    uint32_t bladeCount = 0;  ///< キャッシュ内の草の総本数。
    std::vector<FiberPlacementChunk> chunks;  ///< 配置済みのチャンク。
};

/// @return 不正または CPU 三角形なしなら 0。UV は署名へ含めない。
[[nodiscard]] FBZZ_GRAPHICS_API uint64_t FiberMeshSignature(const Mesh& mesh);
/// @return 失敗時 out は未変更。重複 UV、UV なしを受理する。
[[nodiscard]] FBZZ_GRAPHICS_API bool CreateFiberPaintData(const Mesh& mesh, float cellSize, float density, FiberPaintData& out);
[[nodiscard]] FBZZ_GRAPHICS_API bool ValidateFiberPaintData(const FiberPaintData& data);
/// @brief ペイント値や設定が変わった草のチャンクを再生成する。
/// @param[in] mesh 配置先の CPU 頂点と三角形を持つメッシュ。
/// @param[in] paint mesh の三角形に対応する密度と長さのペイント値。
/// @param[in] options ワールド変換、ワールド面積 [m²] あたりの密度、幅 [m] と生成予算。
/// @param[in,out] cache 既存の配置を参照し、成功時に再生成したチャンクを反映する。
/// @note options.world は有限かつ可逆なアフィン行列。
/// @return 不正入力・トポロジー不一致・総本数超過は false。失敗時 cache は未変更。
[[nodiscard]] FBZZ_GRAPHICS_API bool UpdateFiberPlacement(const Mesh& mesh, const FiberPaintData& paint,
    const FiberPlacementOptions& options, FiberPlacementCache& cache);
/// @brief 草のペイント値を線分ブラシで更新する。
/// @param[in] mesh ペイント先の CPU 頂点と三角形を持つメッシュ。
/// @param[in] world メッシュのローカル空間からワールド空間への可逆なアフィン変換。
/// @param[in] stroke ワールド [m] の線分と半径、適用するペイント値とモード。
/// @param[in,out] data 元のペイント値を参照し、成功時に変更したセルだけを更新する。
/// @param[out] changed 変更したセルの数。失敗時は 0。
/// @param[in] visible 指定時はセル中心と元三角形番号で可視性を判定する。空なら可視性制限なし。
/// @return 入力やセル数が上限を超えるなど更新できない場合は false。data は未変更。
/// @note 密度は目標値への max/min 適用で、反復回数に依存しない。
[[nodiscard]] FBZZ_GRAPHICS_API bool PaintFiberSurface(const Mesh& mesh, const math::Matrix4& world,
    const FiberPaintStroke& stroke, FiberPaintData& data, uint32_t& changed,
    const std::function<bool(const math::Vector3&, uint32_t)>& visible = {});
/// @note ray の方向は正規化済みワールド空間。distance は最も近い正の交差 [m] で更新する。
[[nodiscard]] FBZZ_GRAPHICS_API bool RaycastFiberSurface(const Mesh& mesh, const math::Matrix4& world,
    const math::Vector3& origin, const math::Vector3& direction, float& distance, uint32_t& triangle);
} // namespace fbzz::renderer
