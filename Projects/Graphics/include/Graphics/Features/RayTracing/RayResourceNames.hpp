/// @file    RayResourceNames.hpp
/// @brief   レイ追跡 (RenderGraph) の資源の ID の定数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Resources/ResourceNames.hpp>

/// @note レイ追跡の実験経路が RenderGraph へ申告する資源の ID。ビュー共通の ID は ResourceNames.hpp。
/// @note 反射の寄与 (EXTERNAL_REFLECTION_RESULT / EXTERNAL_REFLECTION_RAW) は通常のパスも読むので ResourceNames.hpp に置く。
/// @note 実行時に数が決まる資源は GraphResourceSeries、前フレームの面と組になる資源は GraphHistoryId で表す。
namespace fbzz::renderer::resname {

inline constexpr GraphAccelId RAY_SCENE_TLAS{"RaySceneTLAS"}; ///< シーン全体の最上位加速構造。
inline constexpr GraphStructuredBufferId RAY_HIT_RECORDS{"RayHitRecords"}; ///< ヒット記録のバッファ。
inline constexpr GraphTextureId RAY_PATH_RESULT{"RayPathResult"}; ///< パストレースの出力色。
inline constexpr GraphStructuredBufferId RAY_GAME_TRANSPORT{"RayGameTransport"}; ///< ゲーム向けレイ追跡の輸送バッファ。
inline constexpr GraphStructuredBufferId RAY_GAME_SURFACE{"RayGameSurface"}; ///< ゲーム向けレイ追跡のヒット面バッファ。
inline constexpr GraphStructuredBufferId RAY_SURFACE_MATERIALS{"RaySurfaceMaterials"}; ///< ヒット面の材質表。
inline constexpr GraphTextureId RAY_REFLECTION_HALF_RAW{"RayReflectionHalfRaw"}; ///< レイ反射の半解像度の再構成前の結果。
inline constexpr GraphTextureId RAY_DEBUG_RESULT{"RayDebugResult"}; ///< レイ追跡デバッグの出力。
inline constexpr GraphStructuredBufferId RAY_REFLECTION_SHAPES{"RayReflectionShapes"}; ///< レイ反射の形状表。
inline constexpr GraphTextureId RAY_REFLECTION_PREFILTER{"RayReflectionPrefilter"}; ///< レイ反射で使う IBL のプリフィルタ。
inline constexpr GraphTextureId RAY_REFLECTION_IRRADIANCE{"RayReflectionIrradiance"}; ///< レイ反射で使う IBL の放射照度。
inline constexpr GraphStructuredBufferId RAY_REFLECTION_ENVIRONMENT_TABLE{"RayReflectionEnvironmentTable"}; ///< レイ反射の環境光サンプリング表。
inline constexpr GraphTextureId RAY_REFLECTION_ENVIRONMENT{"RayReflectionEnvironment"}; ///< レイ反射の環境マップ。
inline constexpr GraphStructuredBufferId RAY_REFLECTION_EMITTERS{"RayReflectionEmitters"}; ///< レイ反射の発光体表。
inline constexpr GraphStructuredBufferId RAY_REFLECTION_DELTA_LIGHTS{"RayReflectionDeltaLights"}; ///< レイ反射のデルタライト表。
inline constexpr GraphTextureId RAY_REFLECTION_BRDF_LUT{"RayReflectionBrdfLut"}; ///< レイ反射で使う IBL の BRDF LUT。
inline constexpr GraphTextureId RAY_PATH_SURFACE{"RayPathSurface"}; ///< パストレースの 1 次ヒット面。
inline constexpr GraphStructuredBufferId RAY_PATH_SHAPES{"RayPathShapes"}; ///< パストレースの形状表。
inline constexpr GraphStructuredBufferId RAY_PATH_IDS{"RayPathIds"}; ///< パストレースの識別子バッファ。
inline constexpr GraphStructuredBufferId RAY_PATH_HISTORY{"RayPathHistory"}; ///< パストレースの履歴バッファ。
inline constexpr GraphStructuredBufferId RAY_PATH_ENVIRONMENT_TABLE{"RayPathEnvironmentTable"}; ///< パストレースの環境光サンプリング表。
inline constexpr GraphTextureId RAY_PATH_ENVIRONMENT{"RayPathEnvironment"}; ///< パストレースの環境マップ。
inline constexpr GraphStructuredBufferId RAY_PATH_EMITTERS{"RayPathEmitters"}; ///< パストレースの発光体表。
inline constexpr GraphStructuredBufferId RAY_PATH_DELTA_LIGHTS{"RayPathDeltaLights"}; ///< パストレースのデルタライト表。
inline constexpr GraphStructuredBufferId RAY_GAME_MOTION_INSTANCES{"RayGameMotionInstances"}; ///< ゲーム向けレイ追跡の動きのあるインスタンス表。
inline constexpr GraphAccelId RAY_TLAS{"RayTLAS"}; ///< ジオメトリキャッシュが組む最上位加速構造。
inline constexpr GraphTextureId RAY_PATH_MATERIAL{"RayPathMaterial"}; ///< パストレースの 1 次ヒット材質。
inline constexpr GraphTextureId RAY_PATH_GEOMETRY{"RayPathGeometry"}; ///< パストレースの 1 次ヒット形状。


/// @name フレームをまたぐ組 (今フレームに書く面と、前フレームに書いた面)
/// @{
/// @brief レイ反射のヒット面。今フレームは RayReflectionPass が書き、再構成が前フレームの面と比べる。
inline constexpr GraphHistoryId<StructuredBufferTag> RAY_REFLECTION_SURFACE{
    GraphStructuredBufferId{"RayReflectionSurface"}, GraphStructuredBufferId{"RayReflectionSurfacePrevious"}};
/// @brief レイ反射の時間方向の再構成の履歴。
inline constexpr GraphHistoryId<StructuredBufferTag> RAY_REFLECTION_HISTORY{
    GraphStructuredBufferId{"RayReflectionHistory"}, GraphStructuredBufferId{"RayReflectionHistoryPrevious"}};
/// @brief ゲーム向けレイ追跡の再構成の履歴。今フレームの面は "RayGameHistoryNext" (次のフレームへ渡す)。
inline constexpr GraphHistoryId<StructuredBufferTag> RAY_GAME_HISTORY{
    GraphStructuredBufferId{"RayGameHistoryNext"}, GraphStructuredBufferId{"RayGameHistoryPrevious"}};
/// @}

/// @name 番号付きの並び (At(番号) で各資源。番号ごとに別の資源として宣言・申告する)
/// @{
inline constexpr GraphResourceSeries<BufferTag> RAY_READ_BUFFERS{"RayReadBuffer"}; ///< 材質やヒット表が bindless で読む頂点・インデックスのバッファ。番号は RaySceneGpu::readBuffers の添字。
inline constexpr GraphResourceSeries<TextureTag> RAY_READ_TEXTURES{"RayReadTexture"}; ///< 材質が bindless で読むテクスチャ。番号は RaySceneGpu::readTextures の添字。
inline constexpr GraphResourceSeries<TextureTag> RAY_REFLECTION_LIGHT_PROBES{"RayReflectionLightProbe"}; ///< レイ反射で使うライトプローブの SH。0 は srv::RAY_REFLECTION_PROBE、1 は srv::RAY_REFLECTION_PROBE_OUTER。
inline constexpr GraphResourceSeries<TextureTag> RAY_REFLECTION_PROBE_VISIBILITY{"RayReflectionProbeVisibility"}; ///< レイ反射で使うライトプローブの可視性。番号はプローブの番号。
inline constexpr GraphResourceSeries<BufferTag> RAY_VERTEX_BUFFERS{"RayVertex"}; ///< BLAS の構築が読む頂点バッファ。番号は RayScene::geometries の添字。
inline constexpr GraphResourceSeries<BufferTag> RAY_INDEX_BUFFERS{"RayIndex"}; ///< BLAS の構築が読むインデックスバッファ。番号は RayScene::geometries の添字。
inline constexpr GraphResourceSeries<AccelerationStructureTag> RAY_BOTTOM_LEVELS{"RayBLAS"}; ///< 形状ごとの下位の加速構造 (BLAS)。番号は RayScene::geometries の添字。
/// @}

} // namespace fbzz::renderer::resname
