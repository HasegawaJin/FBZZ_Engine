/// @file    WaterDrawResources.hpp
/// @brief   水面描画パス群 (水面・水中アトラス・水面境界・選択マスク) が共有する GPU 資源の持ち主と、カメラ定数の更新。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
namespace fbzz::renderer {

/// @note LAYOUT: Assets/Shaders/Common/CameraConstants.hlsli と完全に一致させること。末尾の wireframeMode は HLSL の waterWireframeMode (cameraPassFlag と同じ枠)。
struct WaterCameraCB {
    math::Matrix4 view, projection, viewProjection, invViewProjection;  ///< ビュー・射影・ビュー射影・その逆行列。
    math::Vector3 cameraPos;  ///< カメラの位置 (ワールド空間 [m])。
    float nearZ, farZ, waterSsrEnabled, isOrthographic, wireframeMode;  ///< 近平面・遠平面・水面 SSR の有効フラグ・正射影フラグ・ワイヤーフレームモード。
};
static_assert(sizeof(WaterCameraCB) == 288);

/// @brief 水面描画が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note 描画関数は作られた資源を使うだけで、リセット世代は見ない。
struct WaterDrawResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> waterShader, selectionShader, copyColorShader, depthCopyShader;  ///< 水面・選択・色コピー・深度コピーのシェーダー。
    ResourceHandle<ShaderTag> mediumAtlasShader, interfaceShader, crestSprayShader;  ///< 水中アトラス・水面境界・波頭しぶきのシェーダー。
    ResourceHandle<PipelineStateTag> waterPSO, wireframePSO, selectionPSO;  ///< 水面・ワイヤーフレーム・選択のパイプライン状態。
    ResourceHandle<PipelineStateTag> mediumAtlasPSO, interfacePSO, crestSprayPSO;  ///< 水中アトラス・水面境界・波頭しぶきのパイプライン状態。
    ResourceHandle<ConstantBufferTag> cameraCB, waterCB, effectCB, mediumCaptureCB, zoneAppearanceCB;  ///< カメラ・水面・効果・水中キャプチャ・領域外観の定数バッファ。
    ResourceHandle<TextureTag> black, neutralRipple;  ///< 黒の代替テクスチャと、波紋の無い中立の波紋テクスチャ。
    DynamicStructuredBufferPool patchInstances{16};  ///< パッチインスタンスの動的バッファプール。
    std::unique_ptr<GpuGeometrySelection> geometrySelection;  ///< GPU によるジオメトリ選択。
    bool indirectPathReported = false;  ///< 間接描画の経路を報告済みか。
    std::unordered_set<uint64_t> rejectedGeometryWarnings;  ///< 警告を出した拒否済みジオメトリのキー。
    uint64_t appearanceShaderVersion = 0;  ///< 外観シェーダーの版。
    std::unordered_map<uint64_t, bool> defaultWaterAppearances;  ///< 既定の外観を使う水域のキャッシュ。

    void CreateResources(ResourceManager& resources) override;
    void ReleaseResources(ResourceManager& resources) override;

    /// @brief 水面描画用のカメラ定数 (WaterCameraCB) を cameraCB へ書き込む。
    /// @param[in,out] ctx 描画パスの文脈。メインカメラ・TAA ジッター・設定を読み、資源の更新を行う。
    /// @param[in] cameraOverride 別カメラで描くときのカメラ。nullptr ならメインカメラ。
    /// @note 別カメラのときはジッター・画面空間反射・診断表示を適用しない。
    void UpdateCamera(const RenderViewInputs& ctx, const Camera* cameraOverride = nullptr) const;

    /// @brief appearance が標準の水面シェーダーと同じファイルを指すか調べる。
    /// @param[in,out] resources シェーダーの取得に使う資源管理。
    /// @param[in] appearance 調べる外観シェーダー。
    /// @return 標準の水面シェーダーと同一なら true。結果はシェーダー版が変わるまで defaultWaterAppearances に覚える。
    /// @note GUID 経由とパス経由の読み込みでは、同じ標準シェーダーでもハンドルが異なりうる。
    [[nodiscard]] bool IsDefaultAppearance(ResourceManager& resources, ResourceHandle<ShaderTag> appearance);

    /// @brief 水面の面ストリップと三角形リストの両方を、描画先ごとに要求する。
    /// @param[in,out] sink 要求の受け取り口。
    /// @param[in] ctx 描画設定。ストリップは rasterGeometryMode が TRIANGLE_STRIP のときだけ使われる。
    /// @param[in] shader 描画に使うシェーダー。
    /// @param[in] state 描画に使う PSO 記述。
    /// @param[in] target 描画先。無効なら何もしない。
    static void RequestSurfacePipeline(PipelineRequestSink& sink, const RenderViewInputs& ctx,
        ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state,
        ResourceHandle<RenderTargetTag> target);
};

/// @brief ResourceManager ごとの WaterDrawResources を返す (初回に作る)。
[[nodiscard]] WaterDrawResources& GetWaterDrawResources(ResourceManager& resources);
}
