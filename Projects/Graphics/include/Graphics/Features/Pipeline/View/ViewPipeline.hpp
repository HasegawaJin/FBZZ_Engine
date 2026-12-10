/// @file    ViewPipeline.hpp
/// @brief   Scene に依存しない描画構成とホスト拡張の挿入点。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Passes/RenderPassInjectionPoint.hpp>
#include <Graphics/RHI/IGpuProfiler.hpp>
#include <Graphics/Features/Pipeline/View/IRenderExtension.hpp>
#include <functional>
#include <vector>

namespace fbzz::renderer {
/// @brief ビューの GPU 計測を準備し、後でパスの実行結果と照合する識別情報を返す。
/// @param[in,out] context 当該ビューの文脈。パスの計測区間のフック (gpuScopes) を profiler へつなぐ。
/// @param[in,out] profiler デバイスの計測窓口。パスの文脈は持たないので組み立て側が渡す。context と view の寿命の間、生きること。
/// @param[in,out] view 計測のフックを設定するビューの描画状態。
[[nodiscard]] FBZZ_GRAPHICS_API GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderViewInputs& context,
    IGpuProfiler& profiler, RenderViewResources& view, uint32_t viewKey, uint64_t sceneGeneration);

/// @brief 描画結果と同じビューの CPU・GPU 計測をキャプチャへ公開する。
/// @param[in] profiler GPU 計測の最新結果を読むデバイスの計測窓口。
FBZZ_GRAPHICS_API void FinishViewPassCapture(const IGpuProfiler& profiler, const RenderViewResources& view,
    RenderPassCapture* capture);

struct ViewPipelineOptions {
    std::vector<uint32_t> customAfterOpaqueIndices; ///< 不透明描画の後に挿入するカスタム効果の添字列。
    std::vector<uint32_t> customSceneHdrIndices; ///< シーンの HDR 色に適用するカスタム効果の添字列。
    std::vector<uint32_t> customPostProcessIndices; ///< ポストプロセス段階に挿入するカスタム効果の添字列。
};
/// @brief ビュー設定から実行可能なカスタムポストパスとシェーダーを準備する。
/// @param[in,out] customShaders 効果と同じ添字で並べる、読み込んだカスタムシェーダー (RenderViewResources::customPostProcessShaders)。
FBZZ_GRAPHICS_API void PrepareCustomPostProcessing(ResourceManager& resources,
    const std::vector<CustomPostProcessSettings>& effects,
    std::vector<ResourceHandle<ShaderTag>>& customShaders, ViewPipelineOptions& options, CustomPostProcessLogState& log);

/// @note 登録中だけ同期的に呼ぶ。ホストは Scene の参照を自身のパスに閉じ込める。
/// @note AfterOpaque は不透明合成後・半透明と水の前、AfterTransparent は VFX の合成後。
struct ViewPipelineExtensions {
    std::function<void()> begin; ///< ビューの描画パスの登録を開始するときに呼ぶフック。
    std::function<void()> setup; ///< 描画パス構築時にホスト側の設定を登録するフック。
    std::function<void(UserRenderPassInjectionPoint)> userPasses; ///< 指定した挿入位置にユーザーパスを登録するフック。
    std::function<void()> depthDebug; ///< 深度診断表示のパスを登録するフック。
    std::function<void()> selectionMask; ///< 選択された物体のマスク描画を登録するフック。
    std::function<void(PassResources&)> selectionOutline; ///< 選択マスクから輪郭線を合成する処理のフック。
    std::function<void(const char*)> overlayDebug; ///< 指定した描画段階に重ねる診断表示のフック。
    std::function<void()> ui; ///< ビューに重ねる UI の描画を登録するフック。
    /// @note 登録された拡張の一覧。呼び出しの間だけ借用し、保持しない。空なら拡張が足す処理は何も走らない。
    RenderExtensionList renderExtensions; ///< ビューの準備・構築に差し込む拡張 (IRenderExtension) の一覧。
};
/// @pre context とビューは登録されたパスの実行終了まで生存すること。
/// @pre PrepareViewRenderPlan で対象ビューの描画計画を解決済みであること。
/// @note options/extensions は保持しない。実行後は BeginBuild でホストのコールバックを破棄する。
    /// @note 無効な Plan は登録しない。Reference Path は Raster の照明・TAA を使用しない。
FBZZ_GRAPHICS_API void BuildViewPipeline(RenderPipeline& pipeline, RenderViewInputs& context,
    RenderViewResources& view, CommonRenderResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions = {});
}
