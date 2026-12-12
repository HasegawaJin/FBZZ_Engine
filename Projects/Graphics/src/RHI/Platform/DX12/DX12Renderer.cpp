/// @file    DX12Renderer.cpp
/// @brief   DirectX 12 の描画器の生成・初期化・終了と、スキニング入口。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12Renderer.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include "Resources/DX12AccelerationStructure.hpp"
#include "Resources/DX12Buffer.hpp"
#include "Resources/DX12ConstantBuffer.hpp"
#include "Commands/DX12UploadArenaSizing.hpp"
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12PipelineTargetKey.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12Texture.hpp"
#include "Baking/DX12IblBaker.hpp"
#include "Baking/DX12HdriBaker.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12StructuredBuffer.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

namespace fbzz::renderer {

namespace {
auto ReadUploadArenaSizing()
{
    // 環境変数 FBZZ_DX12_UPLOAD_ARENA_MIB から、アップロード用メモリ (アリーナ) のフレームあたりの大きさを読む。
    // アリーナは CPU が書いたデータ (定数・頂点など) を GPU へ渡すための作業用領域。未設定ならそのまま既定値を使う。
    // _dupenv_s は環境変数を安全に (確保したコピーとして) 取り出す Windows の関数。使い終わったら free で返す。
    char* configuredMiB = nullptr;
    size_t configuredLength = 0;
    const auto configReadResult = _dupenv_s(&configuredMiB, &configuredLength, "FBZZ_DX12_UPLOAD_ARENA_MIB");
    const auto uploadSizing = upload_arena_detail::ParseUploadArenaMiB(
        configuredMiB ? std::string_view{configuredMiB} : std::string_view{},
        configuredMiB != nullptr || configReadResult != 0);
    std::free(configuredMiB);
    // 指定はあったが 16/32/64/128 のどれでもなかった場合は、既定の 16 MiB を使うと警告する。
    if (!uploadSizing.valid) {
        FBZZ_LOG_WARN("DX12Renderer: invalid FBZZ_DX12_UPLOAD_ARENA_MIB; expected 16/32/64/128; using 16 MiB");
    }
    return uploadSizing;
}

} // namespace

/// @note out-of-line 定義。ここは DX12IblBaker.hpp を include 済みなので、m_iblBaker
/// @note (unique_ptr<DX12IblBaker>) のデリーターを完全型として実体化できる。
DX12Renderer::DX12Renderer() = default;

DX12Renderer::~DX12Renderer()
{
    // 描画器の破棄。スキニング用の作業プール (準備済みの変形データ) を止め、GPU がそれを使い終わるまで待つ。
    // スキニング準備の登録先からこの描画器を外す。破棄後に呼ばれないようにするため。
    prepared_skinning_detail::UnregisterBackend(*this);
    StopPreparedSkinningPool(m_preparedSkinningPool);
    // プールが GPU に仕事を出している可能性があるので、提出済みの作業の完了を待ってから破棄する。
    if (m_preparedSkinningPool) {
        m_context.GetFrameSync().Flush();
    }
}

bool DX12Renderer::Init(HWND hwnd, uint32_t width, uint32_t height)
{
    // 描画器の初期化。起動時に 1 回、次の順で GPU の土台を作る。
    // (1) デバイス・スワップチェーンなどの実行コンテキスト (2) アップロード用メモリ (3) PSO の置き場 (4) GPU 時間の計測。
    // 途中で失敗したら、それまでに作ったものを逆順で片付けて false を返す。
    // 環境変数から診断出力の設定を読む。
    m_diagnostics.Configure();
    const auto uploadSizing = ReadUploadArenaSizing();

    // 実行コンテキスト (DXGI ファクトリー・D3D12 デバイス・コマンドキュー・スワップチェーンなど) を作る。
    // これが無いと以降の GPU 操作が一切できない。
    if (!m_context.Initialize(hwnd, width, height)) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: DX12Context initialization failed");
        return false;
    }
    // 描画グラフのバリアの出し方を決める。Enhanced Barriers が使えれば Barrier、使えなければ従来の ResourceBarrier。
    m_stateTracker.SetEnhancedBarriers(m_context.GetFeatures().UsesEnhancedBarriers());
    // アップロード用メモリ (CPU から書けて GPU から読める) をフレーム数ぶん確保する。
    // フレームごとに別の領域を使うのは、GPU がまだ読んでいる前のフレームの領域を上書きしないため。
    if (!m_uploadArena.Initialize(m_context.GetDevice(), uploadSizing.bytesPerFrame)) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: UploadArena initialization failed");
        m_context.Shutdown();
        return false;
    }
    // 確保した Upload Heap の容量を記録する。明示設定時は INFO ログ無効でも確認できるようにする。
    // 確保した容量を記録する。明示設定時は INFO ログ無効でも確認できるようにする。
    const size_t totalUploadBytes = uploadSizing.bytesPerFrame * DX12FrameSync::FRAME_COUNT;
    FBZZ_LOG_INFO("DX12Renderer: UploadArena initialized (%zu bytes/frame, %u frames, %zu bytes total)",
        uploadSizing.bytesPerFrame, DX12FrameSync::FRAME_COUNT, totalUploadBytes);
    if (uploadSizing.specified) {
        std::fprintf(stderr, "UPLOAD_ARENA_CONFIG bytesPerFrame=%zu frameCount=%u totalBytes=%zu\n",
            uploadSizing.bytesPerFrame, DX12FrameSync::FRAME_COUNT, totalUploadBytes);
    }
    // PSO (描画設定の塊) の作成・キャッシュ係を初期化する。
    // bindless を使えるかで、使うルートシグネチャ (シェーダーへ渡す引数の並びの表) が変わるので、その可否を渡す。
    if (!m_pipelines.Initialize(m_context.GetDevice(), m_context.GetFeatures().SupportsBindless())) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: PsoCache/RootSignature initialization failed");
        m_uploadArena.Shutdown();
        m_context.Shutdown();
        return false;
    }
    // 計測を初期化できなくても描画は続ける (台帳は非対応として初期化される)。
    // GPU 時間の計測 (タイムスタンプクエリ) を準備する。
    (void)m_gpuProfiler.Initialize(m_context.GetDevice(), m_context.GetFrameSync());
    // スキニング (骨の動きで頂点を変形する処理) の事前計算を、この描画器の GPU で実行できるよう登録する。
    prepared_skinning_detail::RegisterBackend(*this, PrepareCapturedNative);
    return true;
}

std::unique_ptr<prepared_skinning_detail::NativeWork> DX12Renderer::PrepareCapturedNative(
    IRenderer& native, ResourceManager& resources, ResourceHandle<ShaderTag> shader,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    // キャプチャしたスキニング要求を GPU 上の計算 (コンピュート) としてまとめて準備する。
    // コンピュート用コマンドリストが記録中のときは同時に使えないので何もしない。
    // 登録時に型を消して渡されているので、ここで DX12Renderer へ戻す。
    auto& renderer = static_cast<DX12Renderer&>(native);
    if (renderer.m_context.GetFrameSync().IsComputeListOpen()) {
        return {};
    }
    // 作業プールは最初に必要になったときに作る (使わないゲームでは作らない)。
    if (!renderer.m_preparedSkinningPool) {
        renderer.m_preparedSkinningPool = CreatePreparedSkinningPool(renderer.m_context);
    }
    const DX12PreparedSkinningRefs refs{renderer.m_preparedSkinningPool, renderer.m_context,
        renderer.m_pipelines.GetCache(), renderer.m_stateTracker, resources};
    return PrepareDX12Skinning(refs, shader, requests, matrices);
}

void DX12Renderer::Shutdown()
{
    // 描画器の終了。GPU が動作中の資源を解放しないよう、先に GPU の完了を待ってから、作った順と逆に片付ける。
    prepared_skinning_detail::UnregisterBackend(*this);
    StopPreparedSkinningPool(m_preparedSkinningPool);
    // 記録中のコンピュートのまとまりがあれば閉じる。
    m_compute.EndComputeBatch();
    // GPU に提出した作業がすべて終わるまで待つ。以降の解放で使用中の資源を壊さないため。
    m_context.GetFrameSync().Flush();
    m_preparedSkinningPool.reset();
    m_iblBaker.reset();
    m_gpuProfiler.Shutdown();
    m_pipelines.Shutdown();
    m_stateTracker.Clear();
    m_uploadArena.Shutdown();
    m_context.Shutdown();
}

} // namespace fbzz::renderer
