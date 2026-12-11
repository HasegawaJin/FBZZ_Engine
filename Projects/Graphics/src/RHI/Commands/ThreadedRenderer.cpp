/// @file    ThreadedRenderer.cpp
/// @brief   IRenderer の各呼び出しを、呼び出し表の分類に従って RenderCommandTransport へ記録・同期し、描画スレッドで実デバイスを呼ぶ。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "ThreadedRenderer.hpp"
#include "NativeCommandExecution.hpp"
#include "RenderFacadeRegistry.hpp"
#include "ThreadedImGuiRenderer.hpp"
#include "ThreadedRendererHooks.hpp"
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <cassert>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief 遅延実行する描画。キューが引数を所有し、実行先と資源管理者はキューの消化まで借用する。
// 以下 2 つは、描画命令・計算命令を「あとで描画スレッドが実行する」ための包み。
// 呼び出し時の引数 (call) をコピーして持つので、記録した側が元の値を書き換えても、積んだ内容は変わらない。
struct SubmitCommand {
    IRenderer& renderer; ///< このキューを消化するネイティブ描画先。
    ResourceManager& resources; ///< 描画ハンドルを解決する作成元。
    DrawCall call; ///< 記録時点の描画引数。

    void operator()() const { renderer.Submit(call, resources); }
};

/// @brief 遅延実行する計算。記録側が引数を書き換えても投入済みの内容を維持する。
struct DispatchCommand {
    IRenderer& renderer; ///< このキューを消化するネイティブ描画先。
    ResourceManager& resources; ///< 計算ハンドルを解決する作成元。
    ComputeCall call; ///< 記録時点のディスパッチ引数。

    void operator()() const { renderer.Dispatch(call, resources); }
};

} // namespace

// 本物の描画器 (native) を包んで、別スレッドで動かす描画器を作る。
// 呼び出し側 (ゲームのスレッド) が出す描画命令を、いったん列 (キュー) に積み、描画スレッドが順に native へ流す。
// 画面サイズや垂直同期の値は、毎回スレッドをまたいで聞かなくて済むよう、作成時に控える。
ThreadedRenderer::ThreadedRenderer(std::unique_ptr<IRenderer> native)
    : ThreadedRendererResources(m_transport, std::move(native)), m_capabilities(m_native->GetCapabilities()),
      m_supportsIndirectDraw(m_native->SupportsIndirectDraw()),
      m_supportsMeshShaders(m_native->SupportsMeshShaders()),
      m_width(m_native->GetWidth()), m_height(m_native->GetHeight()), m_vsync(m_native->GetVSync())
{
    // native 側が CPU 処理を頼む相手に、自分を登録する。さらに、窓口 (自分) と実体 (自分) の組を登録簿へ入れ、逆引きできるようにする。
    m_native->SetCpuExecutor(this);
    RenderFacadeRegistry::Register(*this, *this);
}

// 壊れる前に登録簿から外し、描画スレッドを止めて後片付けする。
ThreadedRenderer::~ThreadedRenderer()
{
    RenderFacadeRegistry::Unregister(*this);
    Shutdown();
}

// CPU 側 1 フレームの記録を始める。serial はフレームの通し番号。
void ThreadedRenderer::BeginCpuFrame(uint64_t serial)
{
    m_transport.BeginCpuFrame(serial);
}

// 積んだ命令がすべて描画スレッドで実行し終わるまで待つ。CPU がリソースの中身を読む前などに使う。
void ThreadedRenderer::WaitForCpuFrame()
{
    m_transport.WaitForCpuFrame();
}

// 記録中のフレームを取りやめる。まだ公開していない命令は捨てられる。
void ThreadedRenderer::CancelCpuFrame()
{
    m_transport.CancelCpuFrame();
}

// native がスキニングの事前準備に対応しているかを返す。
bool ThreadedRenderer::SupportsPreparedSkinning() const noexcept
{
    return prepared_skinning_detail::HasRegisteredBackend(*m_native);
}

// リソース操作を描画スレッドで実行し、終わるまで待つ (SyncCall)。GPU リソースの作成・破棄は描画スレッドで行う必要があるため。
void ThreadedRenderer::ExecuteResourceOperation(const std::function<void()>& operation)
{
    SyncCall<RendererCall::ExecuteResourceOperation>(operation);
}

// スキニングの GPU 作業を描画スレッドで準備して、結果を受け取る。
std::unique_ptr<prepared_skinning_detail::NativeWork> ThreadedRenderer::PrepareSkinning(ResourceManager& resources,
    ResourceHandle<ShaderTag> shader, std::span<const CapturedSkinningRequest> requests,
    std::span<const math::Matrix4> matrices)
{
    return SyncCall<RendererCall::PrepareSkinning>([&] { return prepared_skinning_detail::PrepareExactNative(*m_native, resources, shader, requests, matrices); });
}

// リソース更新 (CPU から GPU への書き込み) を、描画スレッドの命令列へ積む。描画スレッド自身からなら積まずに false を返し、呼び出し側が直接実行する。
// 事前に立てられた目印 (CPU 影コピー・バッファー状態を保つ転送) を読み取り、命令に付けて記録する。
bool ThreadedRenderer::RecordResourceUpdate(std::function<void()> operation)
{
    const bool cpuShadowTransfer = threaded_renderer_hooks::ConsumeCpuShadowTransfer(*this);
    const bool preservesBuffers = threaded_renderer_hooks::ConsumeBufferStatePreservingTransfer(*this);
    if (IsRenderThread()) {
        return false;
    }
    RecordCall<RendererCall::RecordResourceUpdate>(std::move(operation), OpaqueQueueOrigin::RESOURCE_UPDATE,
        preservesBuffers ? VertexBufferAccess::PRESERVING : VertexBufferAccess::UNKNOWN, cpuShadowTransfer);
    return true;
}

// 描画スレッドを止める。止める直前に、記録中のビューを閉じ、native の後片付けも描画スレッド上で行う。
void ThreadedRenderer::Shutdown()
{
    m_transport.Shutdown([this] {
        CloseRecordedGpuViews();
        m_native->SetCpuExecutor(nullptr);
        m_native->Shutdown();
    });
}

// 1 フレームの始まりを記録する。保留中のサイズ変更があれば、その前に native へ反映する命令を積む。
// プロファイラーの有効状態も一緒に渡し、描画スレッド側の計測を呼び出し側と合わせる。
void ThreadedRenderer::BeginFrame()
{
    // 実デバイスはフレームの開始でバックバッファを束縛し直すので、覚えている描画先も合わせる。
    m_boundTarget = {};
    if (m_resizePending) {
        const auto width = m_width, height = m_height;
        m_transport.Record([this, width, height] { m_native->Resize(width, height); });
        m_resizePending = false;
    }
    const auto serial = m_transport.ApplicationSerial();
    const bool recording = profiler::Profiler::IsEnabled();
    m_transport.RecordBufferStatePreserving([this, serial, recording] {
        m_workerFrameTimeline = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::WORKER_FRAME, {}, 0, true);
        profiler::Profiler::SetEnabled(recording);
        profiler::Profiler::BeginFrame(serial, profiler::ProfileRecorder::NowMs());
        CloseRecordedGpuViews();
        m_native->BeginFrame();
    }, OpaqueQueueOrigin::BEGIN_FRAME);
}

// 1 フレームの終わりを記録し、公開する。描画スレッドで native のフレームを終えたあと、GPU プロファイラーの結果を控える。
// 控えは別スレッドから読まれるので、ミューテックスで守る。
void ThreadedRenderer::EndFrame()
{
    m_transport.EndCpuFrame([this] {
        CloseRecordedGpuViews();
        m_native->EndFrame();
        profiler::frame_timeline::End(m_workerFrameTimeline);
        m_workerFrameTimeline = 0;
        profiler::Profiler::EndFrame();
        std::lock_guard lock(m_snapshotMutex);
        m_completedGpuSnapshot = m_native->GpuProfGetSnapshot();
        m_completedGpuResults = m_native->GpuProfGetResults();
    });
}

// 画面を指定の色で塗りつぶす命令を積む。
void ThreadedRenderer::Clear(const math::Vector4& color)
{
    RecordBufferPreservingCall<RendererCall::Clear>([this, color] { m_native->Clear(color); });
}

// 描画 1 回ぶんの命令を積む。引数は SubmitCommand がコピーして持つ。
void ThreadedRenderer::Submit(const DrawCall& call, ResourceManager& resources)
{
    // 描画を積む前に PSO の作成を先回りさせる。描画スレッドがこの描画を記録するころには、たいてい作り終えている。
    PrecompileSubmittedDraw(call, m_boundTarget, resources);
    RecordCall<RendererCall::Submit>(SubmitCommand{*m_native, resources, call});
}

void ThreadedRenderer::PrecompileDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources)
{
    m_native->PrecompileDraw(call, target, resources);
}

size_t ThreadedRenderer::PrecompiledDrawHash::operator()(const PrecompiledDraw& draw) const
{
    // ハンドルの値を FNV-1a で混ぜる。ふるいなので衝突しても先回りを 1 回逃すだけで、描画は正しい。
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix((uint64_t(draw.shader.id) << 32) | draw.shader.gen);
    mix(draw.shader.owner);
    mix((uint64_t(draw.state.id) << 32) | draw.state.gen);
    mix((uint64_t(draw.target.target.id) << 32) | draw.target.target.gen);
    mix(draw.target.target.owner);
    mix((uint64_t(draw.target.explicitColorCount) << 8) | (uint64_t(draw.topology) << 1) | (draw.meshShader ? 1u : 0u));
    mix(std::hash<const ResourceManager*>{}(draw.resources));
    return static_cast<size_t>(hash);
}

void ThreadedRenderer::PrecompileSubmittedDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources)
{
    // 描画スレッド上の Submit はその場で記録されるので、先回りしても間に合わない。
    if (m_transport.IsRenderThread()) {
        return;
    }

    // シェーダーを読み直すと同じハンドルの中身が変わるので、版が変わったらふるいを空にして先回りし直す。
    // 一時的なハンドル (毎フレーム作り直す描画先など) で組み合わせが増え続けないよう、上限を超えたら空にする。
    // 空にしても実デバイスの PSO キャッシュは残るので、作り直しは起きず、鍵を作り直す手間が増えるだけ。
    constexpr size_t MAX_REMEMBERED_DRAWS = 65536;
    const uint64_t shaderVersion = resources.Shaders().Version();
    if (shaderVersion != m_precompiledShaderVersion || m_precompiledDraws.size() >= MAX_REMEMBERED_DRAWS) {
        m_precompiledDraws.clear();
        m_precompiledShaderVersion = shaderVersion;
    }

    // 初めて見る組み合わせだけを実デバイスへ渡す。鍵を作るのも資源を引くのも実デバイスの仕事で、ここはハンドルを比べるだけ。
    const PrecompiledDraw draw{call.shader, call.pipelineState, target, call.topology,
                               call.meshGroupCountX > 0, &resources};
    if (m_precompiledDraws.insert(draw).second) {
        // 定常状態ではここに来ない。プロファイラーにこの区間が毎フレーム出るなら、ハンドルの組が毎フレーム変わっている。
        FBZZ_PROFILE_SCOPE("Renderer::PrecompileDraw");
        m_native->PrecompileDraw(call, target, resources);
    }
}

// GPU カリング付きの描画を積む。任意の初期化 (setup) は、参照が消える前にコピーしておく。
void ThreadedRenderer::CullDraw(const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback,
    ResourceManager& resources, const ComputeCall* setup)
{
    // 間接描画と、GPU のカリングが使えないときの代わりの描画の両方を先回りさせる。
    PrecompileSubmittedDraw(indirect, m_boundTarget, resources);
    PrecompileSubmittedDraw(fallback, m_boundTarget, resources);
    RecordCall<RendererCall::CullDraw>([this, compute, indirect, fallback, &resources,
            setup = setup ? std::optional<ComputeCall>(*setup) : std::nullopt] {
        native_command_execution::CullDraw(*m_native, resources, compute, indirect, fallback, setup ? &*setup : nullptr);
    });
}

// 計算シェーダーの起動 (ディスパッチ) を積む。
void ThreadedRenderer::Dispatch(const ComputeCall& call, ResourceManager& resources)
{
    RecordCall<RendererCall::Dispatch>(DispatchCommand{*m_native, resources, call});
}

// 計算シェーダーの結果を描画先へ合成する一連の命令を、1 つのまとまりとして積む。
void ThreadedRenderer::ComputeComposite(const ComputeCall& compute, ResourceHandle<RenderTargetTag> target,
    const DrawCall& composite, ResourceManager& resources)
{
    // 合成は target を束縛して描くので、その描画先で先回りし、以後の束縛としても覚える。
    const DrawTargetBinding binding{target, 0};
    PrecompileSubmittedDraw(composite, binding, resources);
    m_boundTarget = binding;
    RecordCall<RendererCall::ComputeComposite>([this, compute, target, composite, &resources] {
        FBZZ_PROFILE_SCOPE("Render::ComputeComposite");
        if (!m_native->TryDispatch(compute, resources)) {
            return;
        }
        m_native->SetRenderTarget(target, resources);
        m_native->Submit(composite, resources);
    });
    // 積んだ直後に、その時点までのコマンド列を公開する。
    m_transport.PublishPendingCommands();
}

// 計算シェーダーの起動を描画スレッドで試し、記録できたかを待って受け取る。
bool ThreadedRenderer::TryDispatch(const ComputeCall& call, ResourceManager& resources)
{
    return SyncCall<RendererCall::TryDispatch>([&] { return m_native->TryDispatch(call, resources); });
}

// 複数の計算起動を描画スレッドで順に試し、結果を receipts に書く。
void ThreadedRenderer::TryDispatchSequence(std::span<const ComputeCall> calls, std::span<uint8_t> receipts,
    ResourceManager& resources, bool stopOnFailure)
{
    SyncCall<RendererCall::TryDispatchSequence>([&] { native_command_execution::DispatchSequence(*m_native, resources, calls, receipts, stopOnFailure); });
}

// デバッグ用のプレビュー描画を描画スレッドで実行し、成否を受け取る。
bool ThreadedRenderer::RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target, ResourceManager& resources)
{
    return SyncCall<RendererCall::RenderDebugPreview>([&] { return m_native->RenderDebugPreview(call, target, resources); });
}

// 計算シェーダーをまとめて記録する区間の開始 (描画スレッドへ積む)。
void ThreadedRenderer::BeginComputeBatch()
{
    RecordCall<RendererCall::BeginComputeBatch>([this] { m_native->BeginComputeBatch(); });
}

// 計算シェーダーをまとめて記録する区間の終了。
void ThreadedRenderer::EndComputeBatch()
{
    RecordCall<RendererCall::EndComputeBatch>([this] { m_native->EndComputeBatch(); });
}

// 非同期コンピュート (描画と並行して動く計算専用のキュー) の開始を描画スレッドで試し、成否を受け取る。
bool ThreadedRenderer::BeginAsyncCompute(ResourceManager& resources)
{
    return SyncCall<RendererCall::BeginAsyncCompute>([&] { return m_native->BeginAsyncCompute(resources); });
}

// 非同期コンピュートの終了を積む。
void ThreadedRenderer::EndAsyncCompute()
{
    RecordCall<RendererCall::EndAsyncCompute>([this] { m_native->EndAsyncCompute(); });
}

// ウィンドウが隠れていても描画を続けるかの設定を積む。
void ThreadedRenderer::SetRenderWhenOccluded(bool enabled)
{
    RecordCall<RendererCall::SetRenderWhenOccluded>([this, enabled] { m_native->SetRenderWhenOccluded(enabled); });
}

// 画面サイズの変更を受け付ける。
void ThreadedRenderer::Resize(uint32_t width, uint32_t height)
{
    // WM_SIZE (ウィンドウサイズ変更の通知) から、画面の表示待ち (Present) へ入らない。値だけ控え、次のフレーム開始前に描画スレッドで適用する。
    m_width = width;
    m_height = height;
    m_resizePending = true;
}

// 垂直同期 (画面の更新に描画を合わせる) の設定を控え、描画スレッドにも伝える。
void ThreadedRenderer::SetVSync(bool enabled)
{
    m_vsync = enabled;
    RecordCall<RendererCall::SetVSync>([this, enabled] { m_native->SetVSync(enabled); });
}

// 描画先 (レンダーターゲット) の切り替えを積む。
void ThreadedRenderer::SetRenderTarget(ResourceHandle<RenderTargetTag> target, ResourceManager& resources)
{
    // 先回りの鍵に使うため、生産側でも束縛中の描画先を覚える。
    m_boundTarget = DrawTargetBinding{target, 0};
    RecordBufferPreservingCall<RendererCall::SetRenderTarget>([this, target, &resources] { m_native->SetRenderTarget(target, resources); });
}

// 複数の色の描画先 (最大 8 枚) を同時に設定する。配列の中身は呼び出し側で消えうるので、固定長の配列にコピーして描画スレッドへ渡す。
bool ThreadedRenderer::SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    if (colors.empty() || colors.size() > 8u) {
        return false;
    }
    std::array<RenderTargetColorAttachment, 8> owned{};
    std::copy(colors.begin(), colors.end(), owned.begin());
    const bool bound = SyncCall<RendererCall::SetRenderTargetColors>([this, owned, count = colors.size(), &resources] {
        return m_native->SetRenderTargetColors(std::span{owned.data(), count}, resources);
    });
    // 失敗したときは実デバイスの描画先も変わらないので、覚えている描画先もそのままにする。
    if (bound) {
        m_boundTarget = DrawTargetBinding{colors.front().target, static_cast<uint32_t>(colors.size())};
    }
    return bound;
}

// 描画中に慌ててコンパイルした PSO の数 (先行コンパイルが間に合わなかった回数) を、描画スレッドで読んで返す。
uint64_t ThreadedRenderer::GetLatePipelineBuildCount() const
{
    return const_cast<ThreadedRenderer*>(this)->SyncCall<RendererCall::GetLatePipelineBuildCount>([&] { return m_native->GetLatePipelineBuildCount(); });
}

// 深度バッファー (手前か奥かを覚えている画像) をクリアする命令を積む。
void ThreadedRenderer::ClearDepth()
{
    RecordCall<RendererCall::ClearDepth>([this] { m_native->ClearDepth(); });
}

// 深度バッファーの一部の矩形だけをクリアする命令を積む。
void ThreadedRenderer::ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    RecordCall<RendererCall::ClearDepthRegion>([=, this] { m_native->ClearDepthRegion(x, y, width, height); });
}

// ヒープへ置いた描画先を使える状態にする命令 (領域の切り替え) を積む。
void ThreadedRenderer::ActivatePlacedRenderTarget(ResourceHandle<RenderTargetTag> target, ResourceManager& resources)
{
    RecordCall<RendererCall::ActivatePlacedRenderTarget>([this, target, &resources] { m_native->ActivatePlacedRenderTarget(target, resources); });
}

// ヒープへ置いたテクスチャを使える状態にする命令 (領域の切り替え) を積む。
void ThreadedRenderer::ActivatePlacedTexture(ResourceHandle<TextureTag> texture, ResourceManager& resources)
{
    RecordCall<RendererCall::ActivatePlacedTexture>([this, texture, &resources] { m_native->ActivatePlacedTexture(texture, resources); });
}

// 描画する画面上の矩形 (ビューポート) を設定する命令を積む。
void ThreadedRenderer::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    RecordCall<RendererCall::SetViewport>([=, this] { m_native->SetViewport(x, y, width, height); });
}

// キューブマップの面 (face) とミップを描画先に設定する命令を積む。
void ThreadedRenderer::SetRenderTargetFace(ResourceHandle<RenderTargetTag> target, uint32_t face, uint32_t mip, ResourceManager& resources)
{
    m_boundTarget = DrawTargetBinding{target, 0};
    RecordCall<RendererCall::SetRenderTargetFace>([this, target, face, mip, &resources] { m_native->SetRenderTargetFace(target, face, mip, resources); });
}

// レイトレーシング用の加速構造を描画スレッドで構築し、成否を受け取る。
bool ThreadedRenderer::BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources)
{
    return SyncCall<RendererCall::BuildAccelerationStructure>([&] { return m_native->BuildAccelerationStructure(handle, resources); });
}

// 以下 GpuProf 系は、GPU の処理時間を測るプロファイラーの操作を、命令列へ積む。
// GPU プロファイラーのフレーム開始。
void ThreadedRenderer::GpuProfBeginFrame()
{
    RecordCall<RendererCall::GpuProfBeginFrame>([this] { m_native->GpuProfBeginFrame(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

// GPU プロファイラーのフレーム終了。
void ThreadedRenderer::GpuProfEndFrame()
{
    RecordCall<RendererCall::GpuProfEndFrame>([this] { m_native->GpuProfEndFrame(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

// 描画パスの計測開始。直近のビューが計測対象のときだけ native へ流す。名前は文字列としてコピーする。
void ThreadedRenderer::GpuProfBeginPass(const char* name)
{
    RecordCall<RendererCall::GpuProfBeginPass>([this, name = std::string(name ? name : "Unnamed")] {
        if (m_recordedGpuViews.empty() || m_recordedGpuViews.back()) {
            m_native->GpuProfBeginPass(name.c_str());
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

// 描画パスの計測終了。開始と同じ条件で native へ流す。
void ThreadedRenderer::GpuProfEndPass(const char* name)
{
    RecordCall<RendererCall::GpuProfEndPass>([this, name = std::string(name ? name : "Unnamed")] {
        if (m_recordedGpuViews.empty() || m_recordedGpuViews.back()) {
            m_native->GpuProfEndPass(name.c_str());
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

// ビュー (カメラ 1 つぶんの描画) の計測開始を描画スレッドで行い、成否を受け取る。
bool ThreadedRenderer::GpuProfBeginView(const GpuProfilerViewMetadata& metadata)
{
    return SyncCall<RendererCall::GpuProfBeginView>([&] { return m_native->GpuProfBeginView(metadata); });
}

// ビューの計測終了を積む。
void ThreadedRenderer::GpuProfEndView()
{
    RecordCall<RendererCall::GpuProfEndView>([this] { m_native->GpuProfEndView(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

// ビューの計測開始を命令列に積む。開けたかどうかは描画スレッドで決まり、入れ子の親が計測対象でないときは開かない。
bool ThreadedRenderer::GpuProfRecordView(const GpuProfilerViewMetadata& metadata)
{
    // 記録に成功したかは描画スレッドだけが知っている。メタデータは、呼び出し側が値を書き換える前にコピーする。
    /// @see https://docs.godotengine.org/en/stable/classes/class_renderingserver.html#class-renderingserver-method-call-on-render-thread Queued render-thread calls.
    RecordCall<RendererCall::GpuProfRecordView>([this, metadata] {
        const bool parentEnabled = m_recordedGpuViews.empty() || m_recordedGpuViews.back();
        const bool opened = parentEnabled && m_native->GpuProfBeginView(metadata);
        m_recordedGpuViews.push_back(opened);
    }, OpaqueQueueOrigin::GPU_PROFILER);
    return true;
}

// GpuProfRecordView で開いたビューを閉じる。実際に開けていたときだけ native の終了を呼ぶ。
void ThreadedRenderer::GpuProfEndRecordedView()
{
    RecordCall<RendererCall::GpuProfEndRecordedView>([this] {
        assert(!m_recordedGpuViews.empty());
        if (m_recordedGpuViews.empty()) {
            return;
        }
        const bool opened = m_recordedGpuViews.back();
        m_recordedGpuViews.pop_back();
        if (opened) {
            m_native->GpuProfEndView();
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

// GPU の計測結果を回収する命令を積む。
void ThreadedRenderer::GpuProfCollect()
{
    RecordCall<RendererCall::GpuProfCollect>([this] { m_native->GpuProfCollect(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

// 最後に完了したフレームのパスごとの GPU 時間を返す。描画スレッドが更新するので、ロックしてコピーを返す。
const std::vector<GpuPassProfile>& ThreadedRenderer::GpuProfGetResults() const
{
    std::lock_guard lock(m_snapshotMutex);
    m_gpuResults = m_completedGpuResults;
    return m_gpuResults;
}

// 最後に完了したフレームの GPU 計測の概要を返す。取得方法は上と同じ。
const GpuProfilerSnapshot& ThreadedRenderer::GpuProfGetSnapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    m_gpuSnapshot = m_completedGpuSnapshot;
    return m_gpuSnapshot;
}

// 開いたままのビューの計測を、内側から順にすべて閉じる。
void ThreadedRenderer::CloseRecordedGpuViews()
{
    // 同期実行の操作が開始だけ実行したあとに、CancelCpuFrame が未実行の終了を捨てることがある。残ったビューを、ここで閉じる。
    while (!m_recordedGpuViews.empty()) {
        const bool opened = m_recordedGpuViews.back();
        m_recordedGpuViews.pop_back();
        if (opened) {
            m_native->GpuProfEndView();
        }
    }
}

// 本物の描画器と ImGui 描画器を、描画スレッド版で包み直して返す。どちらかが欠けていれば空を返す。
// 2 つは同じ転送路 (Transport) を共有し、命令の順序が保たれるようにする。
RendererBundle EnableRenderThread(RendererBundle native)
{
    if (!native.renderer || !native.imguiRenderer) {
        return {};
    }
    auto renderer = std::make_unique<ThreadedRenderer>(std::move(native.renderer));
    auto imgui = std::make_unique<ThreadedImGuiRenderer>(renderer->Transport(), std::move(native.imguiRenderer));
    return {std::move(renderer), std::move(imgui)};
}

} // namespace fbzz::renderer
