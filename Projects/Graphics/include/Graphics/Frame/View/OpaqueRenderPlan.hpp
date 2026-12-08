/// @file    OpaqueRenderPlan.hpp
/// @brief   不透明の描画方式と画面空間入力を資源の可用性から解決する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>

namespace fbzz::renderer {

struct RenderSettings;

enum class OpaqueRenderPath : uint8_t {
    FORWARD,
    FORWARD_DEPTH_NORMAL,
    DEFERRED,
};

/// @note 資源の確保は呼び出し側で済ませる。解決中に GPU や Scene を参照しない。
struct OpaqueRenderAvailability {
    bool depthNormal = false;  ///< 深度・法線の事前パスが使えるか。
    bool deferredLighting = false;  ///< ディファードライティングが使えるか。
    bool depthCopy = false;  ///< 深度コピーが使えるか。
};

struct OpaqueRenderPlan {
    OpaqueRenderPath path = OpaqueRenderPath::FORWARD;  ///< 不透明描画の経路。
    /// @brief 同じ計画かを比較する。
    bool operator==(const OpaqueRenderPlan&) const = default;

    /// @brief ディファードライティングを使う計画か。
    /// @return 使うなら true。
    [[nodiscard]] bool UsesDeferredLighting() const
    {
        return path == OpaqueRenderPath::DEFERRED;
    }

    /// @brief 画面空間の入力 (深度・法線など) を持つ計画か。
    /// @return 持つなら true。
    [[nodiscard]] bool HasScreenSpaceInputs() const
    {
        return path != OpaqueRenderPath::FORWARD;
    }
};

/// @return Deferred の必須資源が欠けた場合は Forward。本描画前に必要なプリパスも同時に決める。
/// @note ライト供給の LINEAR / CLUSTERED は直交するため、この解決に含めない。
/// @see Docs/design/graphics-library.md
[[nodiscard]] FBZZ_GRAPHICS_API OpaqueRenderPlan ResolveOpaqueRenderPlan(
    const RenderSettings& settings, const OpaqueRenderAvailability& availability);

} // namespace fbzz::renderer
