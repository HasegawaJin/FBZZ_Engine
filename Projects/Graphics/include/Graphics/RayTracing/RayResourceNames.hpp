/// @file    RayResourceNames.hpp
/// @brief   レイ追跡 (RenderGraph) の資源名の定数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>

#include <string_view>

/// @note レイ追跡の実験経路が RenderGraph へ申告する資源名。ビュー共通の名前は ResourceNames.hpp。
/// @note 添字付きの名前 (*_PREFIX) は IndexedResourceName で作る。
namespace fbzz::renderer::resname {

inline constexpr std::string_view RAY_SCENE_TLAS = "RaySceneTLAS"; ///< シーン全体の最上位加速構造。
inline constexpr std::string_view RAY_HIT_RECORDS = "RayHitRecords"; ///< ヒット記録のバッファ。
inline constexpr std::string_view RAY_PATH_RESULT = "RayPathResult"; ///< パストレースの出力色。
inline constexpr std::string_view RAY_GAME_TRANSPORT = "RayGameTransport"; ///< ゲーム向けレイ追跡の輸送バッファ。
inline constexpr std::string_view RAY_GAME_SURFACE = "RayGameSurface"; ///< ゲーム向けレイ追跡のヒット面バッファ。
inline constexpr std::string_view RAY_SURFACE_MATERIALS = "RaySurfaceMaterials"; ///< ヒット面の材質表。
inline constexpr std::string_view RAY_REFLECTION_RESULT = "RayReflectionResult"; ///< レイ反射の最終結果。
inline constexpr std::string_view RAY_REFLECTION_RAW = "RayReflectionRaw"; ///< レイ反射の再構成前の結果。
inline constexpr std::string_view RAY_REFLECTION_HALF_RAW = "RayReflectionHalfRaw"; ///< レイ反射の半解像度の再構成前の結果。
inline constexpr std::string_view RAY_GAME_HISTORY_NEXT = "RayGameHistoryNext"; ///< ゲーム向けレイ追跡の次フレームへ渡す再構成履歴。
inline constexpr std::string_view RAY_DEBUG_RESULT = "RayDebugResult"; ///< レイ追跡デバッグの出力。
inline constexpr std::string_view RAY_REFLECTION_SURFACE = "RayReflectionSurface"; ///< レイ反射の今フレームのヒット面。
inline constexpr std::string_view RAY_REFLECTION_HISTORY = "RayReflectionHistory"; ///< レイ反射の今フレームの履歴。
inline constexpr std::string_view RAY_REFLECTION_SHAPES = "RayReflectionShapes"; ///< レイ反射の形状表。
inline constexpr std::string_view RAY_REFLECTION_PREFILTER = "RayReflectionPrefilter"; ///< レイ反射で使う IBL のプリフィルタ。
inline constexpr std::string_view RAY_REFLECTION_LIGHT_PROBE1 = "RayReflectionLightProbe1"; ///< レイ反射で使うライトプローブ 1 (srv::RAY_REFLECTION_PROBE_OUTER)。
inline constexpr std::string_view RAY_REFLECTION_LIGHT_PROBE0 = "RayReflectionLightProbe0"; ///< レイ反射で使うライトプローブ 0 (srv::RAY_REFLECTION_PROBE)。
inline constexpr std::string_view RAY_REFLECTION_IRRADIANCE = "RayReflectionIrradiance"; ///< レイ反射で使う IBL の放射照度。
inline constexpr std::string_view RAY_REFLECTION_HISTORY_PREVIOUS = "RayReflectionHistoryPrevious"; ///< レイ反射の前フレームの履歴。
inline constexpr std::string_view RAY_REFLECTION_ENVIRONMENT_TABLE = "RayReflectionEnvironmentTable"; ///< レイ反射の環境光サンプリング表。
inline constexpr std::string_view RAY_REFLECTION_ENVIRONMENT = "RayReflectionEnvironment"; ///< レイ反射の環境マップ。
inline constexpr std::string_view RAY_REFLECTION_EMITTERS = "RayReflectionEmitters"; ///< レイ反射の発光体表。
inline constexpr std::string_view RAY_REFLECTION_DELTA_LIGHTS = "RayReflectionDeltaLights"; ///< レイ反射のデルタライト表。
inline constexpr std::string_view RAY_REFLECTION_BRDF_LUT = "RayReflectionBrdfLut"; ///< レイ反射で使う IBL の BRDF LUT。
inline constexpr std::string_view RAY_PATH_SURFACE = "RayPathSurface"; ///< パストレースの 1 次ヒット面。
inline constexpr std::string_view RAY_PATH_SHAPES = "RayPathShapes"; ///< パストレースの形状表。
inline constexpr std::string_view RAY_PATH_IDS = "RayPathIds"; ///< パストレースの識別子バッファ。
inline constexpr std::string_view RAY_PATH_HISTORY = "RayPathHistory"; ///< パストレースの履歴バッファ。
inline constexpr std::string_view RAY_PATH_ENVIRONMENT_TABLE = "RayPathEnvironmentTable"; ///< パストレースの環境光サンプリング表。
inline constexpr std::string_view RAY_PATH_ENVIRONMENT = "RayPathEnvironment"; ///< パストレースの環境マップ。
inline constexpr std::string_view RAY_PATH_EMITTERS = "RayPathEmitters"; ///< パストレースの発光体表。
inline constexpr std::string_view RAY_PATH_DELTA_LIGHTS = "RayPathDeltaLights"; ///< パストレースのデルタライト表。
inline constexpr std::string_view RAY_GAME_MOTION_INSTANCES = "RayGameMotionInstances"; ///< ゲーム向けレイ追跡の動きのあるインスタンス表。
inline constexpr std::string_view RAY_GAME_HISTORY_PREVIOUS = "RayGameHistoryPrevious"; ///< ゲーム向けレイ追跡の前フレーム再構成履歴。
inline constexpr std::string_view RAY_TLAS = "RayTLAS"; ///< ジオメトリキャッシュが組む最上位加速構造。
inline constexpr std::string_view RAY_REFLECTION_SURFACE_PREVIOUS = "RayReflectionSurfacePrevious"; ///< レイ反射の前フレームのヒット面。
inline constexpr std::string_view RAY_PATH_MATERIAL = "RayPathMaterial"; ///< パストレースの 1 次ヒット材質。
inline constexpr std::string_view RAY_PATH_GEOMETRY = "RayPathGeometry"; ///< パストレースの 1 次ヒット形状。

inline constexpr std::string_view RAY_READ_BUFFER_PREFIX = "RayReadBuffer"; ///< 間接読み出しバッファの名前の接頭辞。後ろに添字が付く。
inline constexpr std::string_view RAY_READ_TEXTURE_PREFIX = "RayReadTexture"; ///< 間接読み出しテクスチャの名前の接頭辞。後ろに添字が付く。
inline constexpr std::string_view RAY_REFLECTION_LIGHT_PROBE_PREFIX = "RayReflectionLightProbe"; ///< レイ反射のライトプローブの名前の接頭辞。後ろに添字が付く。
inline constexpr std::string_view RAY_REFLECTION_PROBE_VISIBILITY_PREFIX = "RayReflectionProbeVisibility"; ///< レイ反射のプローブ可視性の名前の接頭辞。後ろに添字が付く。

} // namespace fbzz::renderer::resname
