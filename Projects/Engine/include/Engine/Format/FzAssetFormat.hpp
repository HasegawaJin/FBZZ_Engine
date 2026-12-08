/// @file    FzAssetFormat.hpp
/// @brief   fz* バイナリアセットのオンディスクレイアウト定義。
/// @author  Hasegawa Jin
/// @date    2026-06-06
///
/// @note Editor 側エクスポーターと Engine 側ローダーが同じ構造体を共有するため Engine の public include/ に置く。実行時のデシリアライズコストを最小化するため、フォーマットは「ヘッダー + 連続したフラット配列」のみで構成し、ポインタ・可変長フィールド・パディングを持たない。
#pragma once
#include <cstdint>

namespace fbzz::asset {

/// @name メッシュ形式（.mesh）
/// ヘッダー | 頂点配列 | インデックス配列。頂点型は flags で切り替え (静的: Vertex / スキン: SkinnedVertex)。
/// @{

constexpr uint32_t FZMESH_VERSION_VERTEX_COLOR = 2; ///< 静的頂点に頂点カラーを追加した版。
constexpr uint32_t FZMESH_VERSION = 3; ///< 静的メッシュで索引のあとに任意の UV2 配列を追加できる版。
constexpr uint32_t FZMESH_FLAG_SKINNED = 1u << 0;
constexpr uint32_t FZMESH_FLAG_UV2 = 1u << 1; ///< 索引の直後に静的頂点順の float2 が続く。

/// @brief v1 までの静的頂点。読み込み時の互換変換にだけ使う。
/// @note 既に焼かれた .mesh/.fzasset を作り直させないため残す。読み手はバージョンを見てこちらで読み、色を白で埋めて renderer::Vertex へ広げる。書き手は常に新版。
struct FzVertexV1 {
    float position[3]; ///< 頂点位置 (メッシュのローカル空間)。
    float normal[3]; ///< 法線。
    float tangent[3]; ///< 接線。
    float uv[2]; ///< テクスチャ座標。
};
static_assert(sizeof(FzVertexV1) == 44, "FzVertexV1 must match the pre-color renderer::Vertex");

struct FzMeshHeader {
    char     magic[4];        ///< メッシュデータの識別子 "FZMH"。
    uint32_t version; ///< 形式の版番号 FZMESH_VERSION。
    uint32_t flags;           ///< FZMESH_FLAG_SKINNED など
    uint32_t vertexCount; ///< 頂点数。
    uint32_t indexCount; ///< インデックス数。
    float    boundsCenter[3]; ///< 境界球の中心 (メッシュのローカル空間)。
    float    boundsRadius; ///< 境界球の半径。
};
static_assert(sizeof(FzMeshHeader) == 36, "FzMeshHeader size mismatch");
/// @}

/// @name スケルトン形式（.skel）
/// ヘッダー | FzSkeletonNodeData × nodeCount | FzBoneData × boneCount。各 SkeletonNode の children は childCount 個の int32_t が末尾に続く可変長エントリ。
/// @{

constexpr uint32_t FZSKEL_VERSION = 1;

struct FzSkelHeader {
    char     magic[4];        ///< スケルトンデータの識別子 "FZSK"。
    uint32_t version; ///< 形式の版番号 FZSKEL_VERSION。
    int32_t  rootNodeIndex; ///< ルートノードの添字。
    uint32_t nodeCount; ///< ノード数。
    uint32_t boneCount; ///< ボーン数。
    float    rootInverse[16]; ///< 行優先の Matrix4
};
static_assert(sizeof(FzSkelHeader) == 84, "FzSkelHeader size mismatch");

/// @brief 1 SkeletonNode のシリアライズ形式。children は直後に childCount × int32_t が続く。
struct FzSkeletonNodeData {
    char     name[64]; ///< ノード名 (終端 NUL を含む)。
    int32_t  parentIndex; ///< 親ノードの添字。ルートは負値。
    int32_t  boneIndex; ///< 対応するボーンの添字。ボーンでなければ負値。
    float    bindTranslation[3]; ///< バインド姿勢の平行移動。
    float    bindRotation[4];     ///< x,y,z,w
    float    bindScale[3]; ///< バインド姿勢のスケール。
    float    localBindTransform[16]; ///< バインド姿勢のローカル変換行列 (行優先 4x4)。
    uint32_t childCount;          ///< 直後: childCount × int32_t
};
static_assert(sizeof(FzSkeletonNodeData) == 180, "FzSkeletonNodeData size mismatch");

/// @brief 1 Bone のシリアライズ形式。
struct FzBoneData {
    char     name[64]; ///< ボーン名 (終端 NUL を含む)。
    int32_t  nodeIndex; ///< ボーンが付くノードの添字。
    float    offsetMatrix[16]; ///< メッシュ空間からボーン空間への変換行列 (行優先 4x4)。
    float    _pad;    ///< 64 バイトアライン
};
static_assert(sizeof(FzBoneData) == 136, "FzBoneData size mismatch");
/// @}

/// @name アニメーションクリップ形式（.anim）
/// ヘッダー | FzAnimTrackHeader × trackCount | 各トラックの keyframe 配列。
/// @{

constexpr uint32_t FZANIM_VERSION = 3;

struct FzAnimHeader {
    char     magic[4];        ///< アニメーションデータの識別子 "FZAN"。
    uint32_t version; ///< 形式の版番号 FZANIM_VERSION。
    char     name[128]; ///< クリップ名 (終端 NUL を含む)。
    double   durationTicks; ///< クリップの長さ [tick]。
    double   ticksPerSecond; ///< 1 秒あたりの tick 数。
    uint32_t trackCount; ///< トラック数。
    uint32_t _pad; ///< 8 バイト境界へ揃える予約。0 を書く。
};
static_assert(sizeof(FzAnimHeader) == 160, "FzAnimHeader size mismatch");

/// @brief 1 トラックのヘッダー。直後に positionCount × FzVectorKey、rotationCount × FzQuaternionKey、scaleCount × FzVectorKey が続く。
struct FzAnimTrackHeader {
    char     nodeName[128]; ///< 対象ノード名 (終端 NUL を含む)。
    uint32_t positionCount; ///< 位置キーの数。
    uint32_t rotationCount; ///< 回転キーの数。
    uint32_t scaleCount; ///< スケールキーの数。
    uint32_t _pad; ///< 8 バイト境界へ揃える予約。0 を書く。
};
static_assert(sizeof(FzAnimTrackHeader) == 144, "FzAnimTrackHeader size mismatch");

struct FzVectorKey {
    double time; ///< キーの時刻 [tick]。
    float  x, y, z;
    float  _pad; ///< 24 バイトへ揃える予約。
};
static_assert(sizeof(FzVectorKey) == 24, "FzVectorKey size mismatch");

struct FzQuaternionKey {
    double time; ///< キーの時刻 [tick]。
    float  x, y, z, w;
};
static_assert(sizeof(FzQuaternionKey) == 24, "FzQuaternionKey size mismatch");
/// @}

/// @name IBL アセット descriptor (.ibl バイナリ)
/// レイアウト: FzIblHeader のみ (参照先 DDS ファイルはすべて外部パス)。
/// @note DDS は DirectX ネイティブフォーマットで再圧縮不要。バイナリに埋め込まず外部参照方式を採用しキャッシュ効率と差し替えのしやすさを両立する。パスは .ibl ファイルと同一ディレクトリからの相対パスで格納する。
/// @{

constexpr uint32_t FZIBL_VERSION = 1;

struct FzIblHeader {
    char     magic[6];               ///< IBL データの識別子 "FZIBL\0"。
    uint16_t version;                ///< IBL 形式の版番号 FZIBL_VERSION。
    uint32_t prefilteredMipCount;    ///< Prefiltered Cubemap の mip 数
    uint32_t _pad; ///< 4 バイト境界へ揃える予約。
    char     envCubemapPath[256];    ///< Environment Cubemap DDS の相対パス
    char     irradiancePath[256];    ///< Irradiance Cubemap DDS の相対パス
    char     prefilteredPath[256];   ///< Prefiltered Cubemap DDS の相対パス
    char     brdfLutPath[256];       ///< BRDF LUT DDS の相対パス
};
/// @note 6 + 2 + 4 + 4 + 256 × 4 = 1040 バイト。
static_assert(sizeof(FzIblHeader) == 1040, "FzIblHeader size mismatch");
/// @}

} // namespace fbzz::asset
