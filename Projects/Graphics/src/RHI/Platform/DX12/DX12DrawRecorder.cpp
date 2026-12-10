/// @file    DX12DrawRecorder.cpp
/// @brief   DirectX 12 の描画命令の記録の流れ (入力の検証 → PSO → 束縛 → 発行) と、捨てた描画の警告。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12DrawRecorder.hpp"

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
#include <functional>
#include <string>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

#include "DX12RendererSupport.hpp"

namespace fbzz::renderer {

using dx12_renderer_detail::ContainsBinding;

namespace {
/// PIX のキャプチャで、キューブマップ (全方位の環境マップ) を撮る区間を見分けるためのイベント色 (ARGB)。
constexpr uint32_t PIX_CUBE_CAPTURE_COLOR = 0xff65b891u;
} // namespace

DX12DrawRecorder::DX12DrawRecorder(DX12Context& context, DX12UploadArena& uploadArena, DX12PipelineResolver& pipelines,
    DX12StateTracker& stateTracker, DX12RenderTargetState& targetState, DX12RootBindingCache& rootBindings,
    DX12FrameDiagnostics& diagnostics)
    : m_context(context), m_uploadArena(uploadArena), m_pipelines(pipelines), m_stateTracker(stateTracker),
      m_targetState(targetState), m_rootBindings(rootBindings), m_diagnostics(diagnostics)
{
}

bool DX12DrawRecorder::TrySubmit(const DrawCall& call, ResourceManager& resources)
{
    // DrawCall 1 件分の描画命令を記録する。描画ループの中心になる関数。
    // 手順は、(1) 入力の検証 (2) PSO の取得 (3) 定数・添字・頂点入力の束縛 (4) 描画命令の記録。
    // コマンドリストを変更する前に検証をすべて済ませ、失敗しても中途半端な状態を残さない。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return RejectDraw("frame closed", call, resources);
    }

    // スキニング (骨の動きで頂点を変形する処理) をあらかじめ GPU で済ませた結果を使う描画なら、その出力を解決する。
    PreparedDraw skinning;
    if (!ResolvePreparedDraw(call, skinning)) {
        return RejectDraw("prepared skinning", call, resources);
    }

    // シェーダーと描画設定 (ブレンド・深度・カリングなど) のハンドルを実体へ引く。無ければ描けない。同じ警告を毎フレーム出さないよう 1 回だけ出す。
    auto* shader = static_cast<DX12Shader*>(resources.Get(call.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(call.pipelineState));
    if (!shader || !state) {
        if (!m_reportedMissingDrawResource) {
            FBZZ_LOG_WARN("DX12DrawRecorder::Submit: missing draw resource "
                          "(shader=%u:%u valid=%d, pso=%u:%u valid=%d)",
                          call.shader.id, call.shader.gen, shader != nullptr,
                          call.pipelineState.id, call.pipelineState.gen, state != nullptr);
            m_reportedMissingDrawResource = true;
        }
        return false;
    }

    // 描画命令を変える条件と、リソースの競合を記録前に確認する。
    // メッシュシェーダー (頂点シェーダーの代わりに頂点とプリミティブをまとめて生成する新しい方式) で描くかを判定する。
    const bool meshDispatch = call.meshGroupCountX > 0;
    if (!ValidateDrawTopology(call, *shader)) {
        return RejectDraw("topology", call, resources);
    }
    if (!ValidateDrawReads(call, resources, skinning, meshDispatch)) {
        return RejectDraw("buffer reads", call, resources);
    }
    // 間接描画のときは、GPU のバッファの引数をどう解釈するか示すコマンドシグネチャを選び、その検証もする。
    ID3D12CommandSignature* indirectSignature = nullptr;
    if (call.indirectArguments.IsValid()) {
        indirectSignature = ResolveIndirectSignature(call, meshDispatch);
        if (!ValidateIndirectDraw(call, resources, meshDispatch, indirectSignature)) {
            return RejectDraw("indirect arguments", call, resources);
        }
    }
    // 描画先がリサイズなどで解放済みになっていないか確認する。解放済みへ描くと GPU エラーになるため。
    if (m_targetState.IsRenderTargetLost(&resources)) {
        m_targetState.ReportLostRenderTarget("Submit");
        return RejectDraw("render target lost", call, resources);
    }
    // 現在の描画先を取り出す。PSO は描画先の色フォーマットなどに合わせて作るので、PSO の選択に使う。
    const auto* currentTarget = m_targetState.ResolveRenderTarget(&resources);
    if (!ValidateDrawColorReads(call, resources)) {
        return RejectDraw("color attachment read", call, resources);
    }

    // 描画先の形式に合う PSO と、要求されたコマンドを記録できるリストを選ぶ。
    // 描画先の形式に合う PSO を取得する (事前に作ってあれば再利用し、無ければ作る)。
    auto* pipeline = m_pipelines.ResolveDraw(call, *shader, *state, currentTarget, m_targetState.GetColorAttachmentCount());
    if (!pipeline) {
        return RejectDraw("pipeline state object", call, resources);
    }
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: graphics command list is unavailable");
        return false;
    }
    // メッシュシェーダーの DispatchMesh を呼ぶには、新しいインターフェース (CommandList6) が要る。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList6> meshCommands;
    const bool needsDirectMeshList = meshDispatch && !indirectSignature;
    if (needsDirectMeshList && FAILED(commands->QueryInterface(IID_PPV_ARGS(&meshCommands)))) {
        FBZZ_LOG_ERROR("DX12DrawRecorder::Submit: Mesh Shader command list interface is unavailable");
        return false;
    }

    // メインビュー外の Probe・Sky キャプチャも、PIX から面とシェーダーを追えるようにする。
    // PIX のキャプチャで、どの面・どのシェーダーの描画か分かるイベント名を作る。
    const auto boundTarget = m_targetState.GetRenderTargetHandle();
    const std::string cubeEventName = m_targetState.HasCubeFace()
        ? "CubeCapture target=" + std::to_string(boundTarget.id)
            + ":" + std::to_string(boundTarget.gen)
            + " face=" + std::to_string(m_targetState.GetCubeFace())
            + " mip=" + std::to_string(m_targetState.GetCubeMip()) + " shader=" + shader->GetPath()
        : std::string{};
    DX12ScopedPixEvent cubeEvent(m_context.GetFrameSync(), cubeEventName.empty() ? nullptr : commands,
                                 cubeEventName, PIX_CUBE_CAPTURE_COLOR);

    // 定数・添字・頂点入力がそろった要求から、GPU が実行する描画命令を記録する。
    // 定数バッファ・bindless 添字・頂点入力をコマンドリストへ設定する。
    const DrawRecordRequest request{call, resources, skinning};
    if (!PrepareDrawBindings(*commands, *pipeline, request, *shader, meshDispatch)) {
        ++m_diagnostics.rejectedDrawPreparations;
        return RejectDraw("bindings", call, resources);
    }

    // 実際の描画命令を記録する。
    if (!RecordDraw(*commands, meshCommands.Get(), indirectSignature, request, currentTarget == nullptr)) {
        return RejectDraw("record", call, resources);
    }
    ++m_diagnostics.recordedDraws;
    return true;
}

bool DX12DrawRecorder::RejectDraw(const char* stage, const DrawCall& call, ResourceManager& resources)
{
    // 描画を記録せずに捨てる。理由を言わずに捨てると、画面から物が消える (や真っ黒になる) だけで原因の段が分からないため、
    // 段とシェーダーの組ごとに 1 回だけ警告する。同じ描画が毎フレーム捨てられても、ログは 1 行で止まる。
    // 段は文字列リテラルなのでアドレスで区別できる。シェーダーはハンドルで区別し、パスは初回の警告にだけ引く。
    const uint64_t handle = (uint64_t(call.shader.id) << 32) | call.shader.gen;
    const uint64_t key = (std::hash<const char*>{}(stage) * 1099511628211ull) ^ handle;
    if (m_dropWarnings.insert(key).second) {
        const auto* shader = static_cast<const DX12Shader*>(resources.Get(call.shader));
        const std::string shaderPath = shader ? shader->GetPath() : std::string("<no shader>");
        const auto target = m_targetState.GetRenderTargetHandle();
        FBZZ_LOG_WARN("DX12Renderer: draw dropped at %s (shader=%s target=%u:%u)",
                      stage, shaderPath.c_str(), target.id, target.gen);
    }
    return false;
}

bool DX12DrawRecorder::PrepareDrawBindings(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
    const DrawRecordRequest& request, const DX12Shader& shader, bool meshDispatch)
{
    const DrawCall& call = request.call;
    ResourceManager& resources = request.resources;
    const PreparedDraw& skinning = request.skinning;
    // 描画の直前に必要な設定 (PSO・定数・添字・資源の状態・頂点入力) を、コマンドリストへ順に設定する。
    // ルートシグネチャ・PSO・ディスクリプターヒープを設定する (変化があるときだけ)。
    BindDrawPipeline(commands, pipeline);
    // b0 から順に、定数バッファの GPU アドレスを設定する。
    if (!BindDrawConstants(commands, call, resources)) {
        return false;
    }
    // テクスチャなどの読み取り遷移を予約し、bindless 添字をシェーダーへ渡す。
    if (!BindDrawResources(commands, call, resources, skinning, meshDispatch)) {
        // 添字を束縛できなくても、そこまでに積んだ遷移を同じコマンドリストで確定する。
        m_stateTracker.FlushBarriers(&commands);
        return false;
    }

    // 頂点・メッシュシェーダーが参照する資源の遷移を、描画命令より先に記録する。
    // 頂点シェーダー・メッシュシェーダーが読む資源の状態遷移を予約し、まとめてバリアを発行する。
    QueueDrawVertexReads(call, resources, skinning);
    m_stateTracker.FlushBarriers(&commands);
    if (meshDispatch) {
        return true;
    }

    // 通常描画は入力アセンブラーで頂点とインデックスを読む。
    // 通常の描画では、入力アセンブラー (IA: 頂点やインデックスを読んで三角形を組み立てる固定機能) へ頂点バッファ等を設定する。
    if (!BindDrawInputAssembler(commands, call, resources, skinning)) {
        return false;
    }
    WarnDrawVertexStride(call, resources, shader, skinning);
    return true;
}

bool DX12DrawRecorder::RecordDraw(ID3D12GraphicsCommandList& commands, ID3D12GraphicsCommandList6* meshCommands,
                              ID3D12CommandSignature* indirectSignature, const DrawRecordRequest& request,
                              bool usesBackBuffer)
{
    const DrawCall& call = request.call;
    ResourceManager& resources = request.resources;
    const PreparedDraw& skinning = request.skinning;
    // 描画命令そのものを記録する。間接描画・メッシュシェーダー・通常の描画 (インデックス付き / なし) のうち、DrawCall に合うものを選ぶ。
    // 間接描画と通常描画で共用する b15 の初期値をそろえる。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/IndirectDrawing.md State leakage.
    // 間接描画のインスタンス補正用ルート定数を 0 にそろえる。前の描画の値が残って影響しないようにするため。
    commands.SetGraphicsRoot32BitConstant(kIndirectInstanceOffsetRootParam, 0, 0);
    // スキニング結果が最新の書き込みのものか確認する。古い結果を描くと、アニメーションが 1 フレーム遅れて見える。
    if (skinning.work && !call.preparedSkinning->IsWriteCurrent(skinning.row)) {
        return false;
    }
    // バックバッファ (画面) へ描いたことを記録する。画面を更新するべきかの判断に使う。
    if (usesBackBuffer) {
        m_context.GetFrameSync().MarkBackBufferWritten();
    }

    // GPU 引数、直接 Mesh dispatch、通常の IA 描画の順に記録経路を選ぶ。
    if (indirectSignature) {
        auto* argumentBuffer = static_cast<DX12StructuredBuffer*>(resources.Get(call.indirectArguments));
        // 引数の解決を挟むため、間接命令を積む直前にも変形済み出力の版を照合する。
        if (skinning.work && !call.preparedSkinning->IsWriteCurrent(skinning.row)) {
            return false;
        }
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-executeindirect ExecuteIndirect argument buffer state and range.
        // ExecuteIndirect は、描画の引数を GPU が書いたバッファから読んで実行する命令。CPU は描画数を知らなくてよい。
        commands.ExecuteIndirect(indirectSignature, call.indirectCommandCount, argumentBuffer->GetResource(),
                                  call.indirectArgumentOffset, nullptr, 0);
        return true;
    }
    if (meshCommands) {
        // メッシュシェーダーを指定のグループ数で起動する。
        meshCommands->DispatchMesh(call.meshGroupCountX, call.meshGroupCountY, call.meshGroupCountZ);
        return true;
    }

    // インスタンス数 (同じメッシュを何個描くか) が 0 のときは 1 個として扱う。
    const uint32_t instanceCount = call.instanceCount == 0 ? 1 : call.instanceCount;
    if (call.indexCount > 0) {
        // インデックスバッファを使って描画する。インデックスは頂点の番号で、同じ頂点を使い回して三角形を組み立てられる。
        commands.DrawIndexedInstanced(call.indexCount, instanceCount, call.startIndex,
                                       static_cast<INT>(call.baseVertex), 0);
        return true;
    }
    if (call.vertexCount > 0) {
        // インデックスなしで、頂点を順に読んで描画する。
        commands.DrawInstanced(call.vertexCount, instanceCount, 0, 0);
        return true;
    }
    return false;
}


} // namespace fbzz::renderer
