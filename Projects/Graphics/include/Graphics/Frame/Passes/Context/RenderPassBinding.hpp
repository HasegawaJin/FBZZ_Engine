/// @file    RenderPassBinding.hpp
/// @brief   パス文脈の GraphicsContext・RenderView・ビュー資源への参照。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/IRenderResourceFactory.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <Graphics/Frame/Passes/Context/RenderGpuScopes.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief パスが使うデバイスの狭い入口 (記録・問い合わせ・資源操作・加速構造)、資源管理器、RenderView (カメラ・設定・出力)、ビューが持つ資源ハンドルへの参照。
/// @note RenderPassContext が束ねる基底型の 1 つ。パスには IRenderer 全体を渡さず、IRenderer を分けたもののうちパスが使う 4 つだけを持つ。
/// @note 4 つの参照は、構築に渡した 1 つのデバイス (描画スレッドが有効なら ThreadedRenderer) の別々の窓口で、同じ実体を指す。
/// @note   commands: 描画・コンピュートの記録、描画先の束縛、PSO の要求 (IRenderContext)。
/// @note   info: 名前・寸法・能力の読み取り (IRendererInfo)。
/// @note   resourceOps: 記録と直列化が要る資源操作 (IRenderResourceFactory の公開部分: 読み戻し・空の畳み込み・資源操作の直列化)。
/// @note   rayTracing: 加速構造の構築 (IRayTracingDevice)。レイトレーシングの拡張だけが使う。
/// @note フレームの開始・終了と GPU 計測のビュー設定はここに無い。組み立て側 (RenderSystem・ViewPipeline・抽出) が IRenderer を別に受け取る。
/// @note パスの GPU 計測の区間だけは gpuScopes (開始・終了のフック) で渡す。入れ子のパイプラインを持つ処理がそのまま引き継ぐ。
/// @note PSO の申告の集約と作成 (FlushPipelineRequests) は RenderPipeline の仕事で、パスは RequestPipelines で申告するだけにする。
/// @note 構築は 2 通り。組み立て側は IRenderer& から作り、パスの文脈を複製する側 (別ビューの撮影など) は元の文脈のデバイスを引き継ぐ。
/// @note 先頭の {} は RenderPassInputs、2 つ目の { device, resources, camera, settings, outputRT, cullingMask, handles } がこの型。
/// @see Docs/design/graphics-library.md
/// @see Docs/design/graphics-architecture.md
struct RenderPassBinding {
    /// @brief 1 つのデバイスから窓口を作る。組み立て側が IRenderer を持っているときの入口。
    /// @param[in] device 窓口の実体。呼び出し元が所有し、文脈より長く生きること。描画スレッドが有効なら ThreadedRenderer を渡す。
    /// @param[in] resourceManager GPU 資源を解決・更新する管理器。
    /// @param[in] viewCamera このビューの姿勢・射影。
    /// @param[in] viewSettings 当該ビューの有効パスと表示品質。
    /// @param[in] output 最終出力先。
    /// @param[in] layerMask 当該ビューで描画を許すレイヤーのビット集合。
    /// @param[in] passHandles 当該ビューへ割り当てたパス資源。
    RenderPassBinding(renderer::IRenderer& device, renderer::ResourceManager& resourceManager,
                      const renderer::Camera& viewCamera, const renderer::RenderSettings& viewSettings,
                      renderer::ResourceHandle<renderer::RenderTargetTag> output, uint32_t layerMask,
                      RenderPassHandles& passHandles)
        : commands(device), info(device), resourceOps(device), rayTracing(device), resources(resourceManager),
          camera(viewCamera), settings(viewSettings), outputRT(output), cullingMask(layerMask), handles(passHandles) {}

    /// @brief 元の文脈と同じデバイス・資源管理器を引き継ぎ、ビューの設定だけ差し替える。別ビューの撮影が元の文脈と同じデバイスを使い続けるための入口。
    /// @param[in] source デバイスの窓口と資源管理器を引き継ぐ元の文脈。
    /// @param[in] viewCamera 撮影ビューの姿勢・射影。
    /// @param[in] viewSettings 撮影ビューの設定。
    /// @param[in] output 撮影ビューの出力先。
    /// @param[in] layerMask 撮影ビューで描画を許すレイヤーのビット集合。
    /// @param[in] passHandles 撮影ビューへ割り当てたパス資源。
    RenderPassBinding(const RenderPassBinding& source, const renderer::Camera& viewCamera,
                      const renderer::RenderSettings& viewSettings,
                      renderer::ResourceHandle<renderer::RenderTargetTag> output, uint32_t layerMask,
                      RenderPassHandles& passHandles)
        : commands(source.commands), info(source.info), resourceOps(source.resourceOps), rayTracing(source.rayTracing),
          resources(source.resources), camera(viewCamera), settings(viewSettings), outputRT(output),
          cullingMask(layerMask), handles(passHandles), gpuScopes(source.gpuScopes) {}

    renderer::IRenderContext& commands; ///< 描画・コンピュートの記録、描画先の束縛、PSO の要求の窓口。呼び出し元所有のデバイスを指す。
    const renderer::IRendererInfo& info; ///< 寸法と能力を読む窓口。commands と同じデバイスを指す。
    renderer::IRenderResourceFactory& resourceOps; ///< 記録と直列化が要る資源操作の窓口。commands と同じデバイスを指す。
    renderer::IRayTracingDevice& rayTracing; ///< 加速構造を構築する窓口。commands と同じデバイスを指す。
    renderer::ResourceManager& resources; ///< GPU 資源を解決・更新する呼び出し元所有の管理器。
    const renderer::Camera& camera; ///< このビューの姿勢・射影を提供する借用カメラ。
    const renderer::RenderSettings& settings; ///< 当該ビューの有効パスと表示品質を決める借用設定。
    renderer::ResourceHandle<renderer::RenderTargetTag> outputRT; ///< 最終出力先となる非所有レンダーターゲット。
    uint32_t cullingMask; ///< 当該ビューで描画を許すレイヤーのビット集合。
    RenderPassHandles& handles; ///< 当該ビューへ割り当てたパス資源の非所有参照。
    RenderGpuScopes gpuScopes; ///< パスの GPU 計測の区間を開始・終了するフック。組み立て側が GPU 計測の対象ビューで設定し、未設定なら何もしない。
};

}
