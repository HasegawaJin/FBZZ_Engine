/// @file    ReflectionProbeComponent.hpp
/// @brief   局所的な環境反射を静的または実行時キューブマップで提供するプローブコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note EnvironmentLightComponent はシーン全体のグローバル IBL を管理するが、室内や窓際など
/// @note 局所的に異なる反射環境が必要な場所には別のキューブマップが要る。
#pragma once
#include <Engine/Scene/Components/Rendering/TransientGpuState.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Graphics/Features/Pipeline/Resources/ReflectionProbeResources.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <string>
namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

/// @brief 動的プローブに含める反射情報の範囲。
/// @note 空だけの更新は昼夜変化へ追従し、完全方式は室内や動く配置物の反射を得る。
/// @note 完全方式は 6 面分のジオメトリ描画を要するため、用途ごとに明示選択する。
enum class ReflectionProbeCaptureMode : uint8_t {
    Static = 0,
    DynamicSky,
    DynamicScene,
    SURFACE_CAMERA = 3, ///< 所有メッシュの albedo に、ローカル +Z 方向を撮影した単一の HDR 面を渡す。
    BATCHED_SURFACE_CAMERA = 4 ///< 同時に表示される面をまとめて撮影し、毎フレーム HDR を更新する。
};

/// @note GPU 所有権と再確保用キャッシュは Component の値コピーへ含めない。
struct ReflectionProbeComponentGpuState : renderer::ReflectionProbeResources {
    float lastCaptureTime = -1.0e30f; ///< 最後に反射を公開したゲーム内時刻（秒）。
    renderer::OwnedResource<renderer::RenderTargetTag> surfaceTarget; ///< 鏡面専用のカラー・深度を所有する。
    uint64_t lastSurfaceFrame = UINT64_MAX; ///< 同じ資源フレーム内の追加ビューからの二重描画を防ぐ。
    uint64_t surfaceDemandFrame = UINT64_MAX; ///< 投影した表示面が撮影を必要とした資源フレーム番号。
};

struct ReflectionProbeComponent : TransientGpuState<ReflectionProbeComponentGpuState> {
    bool          enabled         = true;
    std::string   cubemapPath; ///< 静的環境キューブマップ (.dds)
    ReflectionProbeCaptureMode captureMode = ReflectionProbeCaptureMode::Static;
    uint32_t      captureResolution = 128; ///< 動的キューブマップの 1 面解像度 [px]
    int           surfaceHeight = 64; ///< SURFACE_CAMERA での画像の高さ [px]。幅は captureResolution。
    float         surfaceVerticalFov = 45.0f; ///< SURFACE_CAMERA の垂直画角 [度]。
    float         surfaceAspect = 1.0f; ///< BATCHED_SURFACE_CAMERA の撮影幅と高さの比。
    bool          excludeParentHierarchy = false; ///< 親とその全子孫を撮影から除外するか。
    float         updateInterval = 1.0f; ///< 動的キャプチャの最短更新間隔 [s]。0 なら毎フレーム
    bool          refreshRequested = true; ///< 次フレームの更新要求
    float         influenceRadius = 5.0f; ///< 球影響半径 [m]
    float         intensity       = 1.0f; ///< 反射強度スケール
    bool          boxInfluence    = false; ///< true のときボックス影響範囲
    math::Vector3 boxExtents      = { 1.0f, 1.0f, 1.0f }; ///< ボックス半径 [m]

    const char* GetTypeName() const { return "ReflectionProbe"; }

    /// @return 所有メッシュへ補助ビューの HDR を渡すモードなら true。
    bool IsSurfaceCamera() const
    {
        return captureMode == ReflectionProbeCaptureMode::SURFACE_CAMERA
            || captureMode == ReflectionProbeCaptureMode::BATCHED_SURFACE_CAMERA;
    }

    /// @brief 主ビューの外のシーン形状・材質を要求する撮影か。
    bool CapturesSceneGeometry() const
    {
        return captureMode == ReflectionProbeCaptureMode::DynamicScene || IsSurfaceCamera();
    }

    void Reflect(IReflector& r)
    {
        r.Field("enabled",         enabled);
        r.Field("cubemapPath",     cubemapPath);
        int captureModeValue = static_cast<int>(captureMode);
        r.Field("captureMode",     captureModeValue);
        captureMode = static_cast<ReflectionProbeCaptureMode>(captureModeValue);
        int captureResolutionValue = static_cast<int>(captureResolution);
        r.Field("captureResolution", captureResolutionValue);
        captureResolution = static_cast<uint32_t>(captureResolutionValue);
        r.Field("surfaceHeight", surfaceHeight);
        r.Field("surfaceVerticalFov", surfaceVerticalFov);
        r.Field("surfaceAspect", surfaceAspect);
        r.Field("excludeParentHierarchy", excludeParentHierarchy);
        r.Field("updateInterval",  updateInterval);
        r.Field("influenceRadius", influenceRadius);
        r.Field("intensity",       intensity);
        r.Field("boxInfluence",    boxInfluence);
        r.Field("boxExtents",      boxExtents);
    }
};

}
