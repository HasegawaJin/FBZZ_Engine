/// @file    ViewGpuProfiling.cpp
/// @brief   ビューの GPU 計測の準備と、計測結果をパスの撮影へ公開する処理。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Features/Pipeline/View/ViewGpuProfiling.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {

GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderViewInputs& context, IGpuProfiler& profiler,
    RenderViewResources& view, uint32_t viewKey, uint64_t sceneGeneration)
{
    // このビューの GPU 計測 (パスごとの GPU 時間) の準備をする。計測の呼び出し先 (フック) を設定し、どのフレーム・ビュー・シーン・出力のものかを示す情報 (メタデータ) を返す。
    // メタデータがあるので、数フレーム遅れて届く計測値を、正しいビューに結び付けられる。
    FBZZ_PROFILE_SCOPE("RenderSystem::GpuProfilerSetup");
    profiler.GpuProfCollect();
    // 同じ区間のフックを、このビューのパイプラインと、入れ子のパイプラインを持つ処理 (context.gpuScopes) の両方へ渡す。
    view.pipeline.SetGpuProfilerHooks(
        [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); },
        [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); });
    context.gpuScopes.begin = [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); };
    context.gpuScopes.end = [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); };

    GpuProfilerViewMetadata metadata;
    metadata.applicationFrameSerial = context.resources.Lifetime().FrameStamp();
    metadata.viewId = viewKey;
    metadata.sceneGeneration = sceneGeneration;
    metadata.resourceEpoch = context.resources.Lifetime().CurrentEpoch().GetGeneration(); // 診断表示用の値。照合には使わない。
    metadata.outputId = context.outputRT.id;
    metadata.outputGeneration = context.outputRT.gen;
    metadata.width = view.width;
    metadata.height = view.height;
    return metadata;
}

void FinishViewPassCapture(const IGpuProfiler& profiler, const RenderViewResources& view, RenderPassCapture* capture)
{
    // パスごとの描画結果の保存 (キャプチャ) を終える。保存が要求されていないときは何もしない。
    if (!capture) {
        return;
    }
    FBZZ_PROFILE_SCOPE("RenderSystem::CaptureFinish");
    capture->Finish(view.pipeline.LastReport(), profiler.GpuProfGetSnapshot(), view.pipeline.LastGpuProfilerView());
}

} // namespace fbzz::renderer
