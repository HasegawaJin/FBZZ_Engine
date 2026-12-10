/// @file    RenderMode.hpp
/// @brief   Raster 方式と独立した描画モードの要求。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once

#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstdint>
#include <iterator>
#include <tuple>

namespace fbzz::renderer {

enum class RenderMode : uint8_t {
    RASTER,
    HYBRID,
    PATH_TRACING,
};

enum class PathTracingProfile : uint8_t {
    REFERENCE,
    GAME,
};

enum class PrimaryVisibility : uint8_t {
    RASTER,
    CAMERA_RAY,
};

enum class RayExecution : uint8_t {
    NONE,
    INLINE_RAY_QUERY,
};

/// @note 要求は解決時に書き換えない。効果の要求は HYBRID のときだけ有効。
struct RenderModeRequest {
    RenderMode mode = RenderMode::RASTER;  ///< 描画方式 (ラスタライズ / レイトレースなど)。
    PathTracingProfile pathProfile = PathTracingProfile::REFERENCE;  ///< パストレーシングのプロファイル。
    bool rayShadow = false;  ///< レイトレースで影を求めるか。
    bool rayReflection = false;  ///< レイトレースで反射を求めるか。
    bool rayDiffuseGi = false;  ///< レイトレースで拡散 GI を求めるか。
};

/// @brief RenderMode の保存名。添字が列挙値の整数表現。ファイルに書く綴りなので変えない。
inline constexpr const char* const RENDER_MODE_NAMES[] = {"Raster", "Hybrid", "PathTracing"};

/// @brief PathTracingProfile の保存名。添字が列挙値の整数表現。ファイルに書く綴りなので変えない。
inline constexpr const char* const PATH_TRACING_PROFILE_NAMES[] = {"Reference", "Game"};

/// @brief RenderModeRequest の項目一覧。全項目をアセット (.fzdata) と ProjectSettings.toml の `[render]` が同じキーで保存する。
inline constexpr auto RENDER_MODE_REQUEST_FIELDS = std::tuple{
    AssetField("mode", &RenderModeRequest::mode).Named(RENDER_MODE_NAMES, std::size(RENDER_MODE_NAMES)).InProject("mode"),
    AssetField("pathProfile", &RenderModeRequest::pathProfile)
        .Named(PATH_TRACING_PROFILE_NAMES, std::size(PATH_TRACING_PROFILE_NAMES)).InProject("pathProfile"),
    AssetField("rayShadow", &RenderModeRequest::rayShadow).InProject("rayShadow"),
    AssetField("rayReflection", &RenderModeRequest::rayReflection).InProject("rayReflection"),
    AssetField("rayDiffuseGi", &RenderModeRequest::rayDiffuseGi).InProject("rayDiffuseGi"),
};
static_assert(IsCompleteSettingFieldList<RenderModeRequest>(RENDER_MODE_REQUEST_FIELDS),
    "RenderModeRequest にメンバーを足したら RENDER_MODE_REQUEST_FIELDS へも 1 行足すこと。");

/// @brief RenderModeRequest の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<RenderModeRequest> = RENDER_MODE_REQUEST_FIELDS;

}
