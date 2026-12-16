/// @file    RenderPassNames.hpp
/// @brief   RenderGraph のパス名の定数 (名前で照合される・参照されるものだけ)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <string_view>

/// @note パスは Name() の文字列でグラフ・上書き設定 (RenderPassOverride)・診断に現れる。
/// @note 他の場所がその名前と照合するパスだけをここへ置き、Name() とそれを参照する側が同じ定数を使う。
/// @note 資源名は Frame/Resources/ResourceNames.hpp。
namespace fbzz::renderer::passname {

inline constexpr std::string_view DEFERRED_GBUFFER = "DeferredGBuffer"; ///< ディファード経路のメッシュ GBuffer 描画。
inline constexpr std::string_view FORWARD_OPAQUE = "ForwardOpaque"; ///< フォワード経路の不透明メッシュ描画。
inline constexpr std::string_view DEFERRED_FORWARD_OPAQUE = "DeferredForwardOpaque"; ///< ディファード経路でフォワード描画する不透明メッシュ。
inline constexpr std::string_view DEFERRED_SKINNED_FORWARD = "DeferredSkinnedForward"; ///< DEFERRED_FORWARD_OPAQUE の保存済み旧名。上書き設定の互換だけに使う。
inline constexpr std::string_view TERRAIN_GBUFFER = "TerrainGBuffer"; ///< ディファード経路の地形 GBuffer 描画。
inline constexpr std::string_view TERRAIN_FORWARD = "TerrainForward"; ///< フォワード経路の地形描画。
inline constexpr std::string_view DEFERRED_DEPTH_COPY = "DeferredDepthCopy"; ///< ディファード経路の深度コピー。
inline constexpr std::string_view DEFERRED_OPAQUE_DEPTH = "DeferredOpaqueDepth"; ///< ディファード経路で、GBuffer と Forward の不透明物を合わせた深度のコピー。
inline constexpr std::string_view COMPOSITE = "Composite"; ///< トーンマップを含む合成。
inline constexpr std::string_view RAY_REFLECTION = "RayReflection"; ///< レイ反射のレイ追跡。
inline constexpr std::string_view RAY_REFLECTION_TEMPORAL = "RayReflectionTemporal"; ///< レイ反射の時間方向の再構成。
inline constexpr std::string_view RAY_REFLECTION_SPATIAL = "RayReflectionSpatial"; ///< レイ反射の空間方向の再構成。
inline constexpr std::string_view RAY_PATH_TRACE = "RayPathTrace"; ///< パストレースのレイ追跡。
inline constexpr std::string_view RAY_PATH_RESOLVE = "RayPathResolve"; ///< ゲーム向けパストレースの解決。
inline constexpr std::string_view RAY_PATH_COLOR = "RayPathColor"; ///< パストレース結果の HDR への書き出し。
inline constexpr std::string_view RAY_GAME_TEMPORAL = "RayGameTemporal"; ///< ゲーム向けレイ追跡の時間方向の再構成。
inline constexpr std::string_view RAY_GAME_SPATIAL = "RayGameSpatial"; ///< ゲーム向けレイ追跡の空間方向の再構成。

} // namespace fbzz::renderer::passname
