/// @file    IRenderer.hpp
/// @brief   Renderer バックエンドの抽象インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note 上位レイヤーはバックエンド具象を直接参照せず、このインターフェースだけを使う。
/// @note リソース生成は ResourceManager に閉じ、描画 API は Submit / Dispatch に集約する。
#pragma once
#include <Graphics/Renderer/Resources/Textures/UploadStatus.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <functional>
#include <string>
#include <vector>
#include "Graphics/Renderer/Commands/ComputeCall.hpp"
#include "Graphics/RayTracing/AccelerationStructure.hpp"
#include "Graphics/Renderer/Commands/DrawCall.hpp"
#include "Graphics/Renderer/Resources/Format.hpp"
#include "Graphics/Renderer/Platform/GraphicsCapabilities.hpp"
#include "Graphics/Renderer/Diagnostics/GpuProfiler.hpp"
#include "Graphics/Renderer/View/Lighting/IIblBaker.hpp"
#include "Graphics/Renderer/Resources/Buffers/IBuffer.hpp"
#include "Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp"
#include "Graphics/Renderer/State/IPipelineState.hpp"
#include "Graphics/Renderer/Resources/Textures/IRenderTarget.hpp"
#include "Graphics/Renderer/Shaders/IShader.hpp"
#include "Graphics/Renderer/Resources/Textures/ITexture.hpp"
#include "Graphics/Renderer/State/RenderState.hpp"
#include "Graphics/Renderer/State/PipelineRequest.hpp"
#include "Graphics/Renderer/Resources/ResourceHandle.hpp"
#include "Graphics/Renderer/Resources/Textures/SamplerMode.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer {

class ResourceManager;

/// @note RenderTarget 内部 SRV のどちらを TextureTag 化するかを表す。
/// @note bool 引数では Color / Depth の意味が呼び出し側から読めず、誤指定に気づきにくいため。
enum class RenderTargetTextureKind : uint8_t {
    Color,
    Depth,
};

/// @note 複数の描画先が所有するカラー面を、指定順で同じ MRT へ束縛する。
struct RenderTargetColorAttachment {
    ResourceHandle<RenderTargetTag> target; ///< MRT へ束縛するカラー面の所有元を指す非所有ハンドル。
    uint32_t colorIndex = 0; ///< target 内のカラー面の添字。MRT 上の位置は呼び出し元の配列順で決まる。
};

class IRenderer {
public:
    virtual ~IRenderer() = default;

    /// @note アクティブな描画バックエンドの表示名。
    /// @note ウィンドウタイトル等の UI 表示用。上位が具象型へダウンキャストしないための情報提供 API。
    virtual const char* GetBackendName() const { return "Unknown"; }

    /// @brief ExecuteIndirect による描画を実行できるか。
    /// @return 未対応バックエンドの既定値は false。
    virtual bool SupportsIndirectDraw() const { return false; }
    /// @brief Mesh Shader による描画を実行できるか。
    /// @return 未対応バックエンドの既定値は false。
    virtual bool SupportsMeshShaders() const { return false; }

    /// @note GPU バックエンドが保持するパイプライン参照を解除し、デバイス破棄前の状態を確定する。
    /// @note バインド中のリソースはバックエンド側に参照が残るため、ResourceManager が
    /// @note       ネイティブリソースを破棄する前に明示的な終了処理が要る。
    virtual void Shutdown() = 0;

    virtual void BeginFrame() = 0;
    virtual void EndFrame() = 0;
    /// @note バッチなど画面外の成果物も描く呼び手は true にし、DXGI occlusion 中も frame を記録する。
    virtual void SetRenderWhenOccluded(bool enabled) { (void)enabled; }
    virtual void Clear(const math::Vector4& color) = 0;

    virtual void Submit(const DrawCall& call, ResourceManager& resources) = 0;
    /// @note 診断画像を描き、呼び出し前の描画先・ビューポート・シザーへ戻す。
    /// @note パス境界でのみ呼ぶ。後続の Submit は自身の描画状態を束縛すること。
    /// @note 未対応のバックエンドでは false を返す。
    virtual bool RenderDebugPreview(const DrawCall&,
                                    ResourceHandle<RenderTargetTag>,
                                    ResourceManager&) { return false; }
    virtual void Dispatch(const ComputeCall& call, ResourceManager& resources) = 0;
    /// @note 相互依存しない Dispatch 群の UAV バリアをバッチ末尾へまとめる。
    /// @note スキニングのように各 Dispatch が別バッファへ書くパスでは、Dispatch ごとの
    /// @note       ResourceBarrier 呼び出しは不要。未対応バックエンドは既定の no-op でよい。
    virtual void BeginComputeBatch() {}
    virtual void EndComputeBatch() {}

    /// @brief ここから EndAsyncCompute までの Dispatch を非同期コンピュートキューへ記録する。
    /// @return 非同期キューへ載せたなら true。false のときは何も変わらず描画キューのまま続く。
    /// @pre 区間の中で Submit (描画) を呼ばないこと。描画先は区間の外で束縛し直される。
    /// @note 呼ぶ側は true / false のどちらでも同じ結果になるように書くこと。使えるかどうかは
    /// @note       機械と設定で変わり、絵が変わってはいけない。
    /// @note 区間へ入る時点で描画の列を割るため、直前までの描画がそこで GPU へ投入される。
    /// @see Docs/design/async-compute.md
    virtual bool BeginAsyncCompute(ResourceManager&) { return false; }
    /// @brief 非同期区間を閉じ、以降の描画がその完了を待つようにする。
    /// @note BeginAsyncCompute が false を返した場合も呼んでよい (no-op)。
    virtual void EndAsyncCompute() {}

    /// @brief 描画パイプライン (PSO) の作成を要求する。作成は FlushPipelineRequests まで行わない。
    /// @param[in] request 作る PSO の入力。重複や作成済みの要求は無視する。
    /// @param[in] resources request のハンドルを解決する管理器。
    /// @note 描画の記録順に処理される。描画命令が引く PSO は、Flush 済みなら探すだけで得られる。
    virtual void RequestPipeline(const PipelineRequest&, ResourceManager&) {}
    /// @brief 要求済みの PSO をまとめて作る。パスの準備を終えた後、描画の記録前に呼ぶ。
    /// @note 作成に失敗した PSO は再試行せず、その PSO を使う描画は捨てられる。
    virtual void FlushPipelineRequests() {}
    /// @return 描画の記録中に (準備段階を経ずに) 作られた PSO の累計数。移行が済んだパスだけなら増えない。
    /// @note 描画スレッドと同期するため診断・テスト専用。フレームの記録中には呼ばない。
    [[nodiscard]] virtual uint64_t GetLatePipelineBuildCount() const { return 0; }
    virtual void Resize(uint32_t width, uint32_t height) = 0;
    virtual uint32_t GetWidth() const = 0;
    virtual uint32_t GetHeight() const = 0;

    /// @note Present の垂直同期。既定は無効。
    /// @note フレームレート制御は Time::targetFps に任せる。Present の待ちを描画同期に混ぜると
    /// @note       プロファイラ上で描画コストと区別できなくなる。
    /// @note 有効にすると tearing 許可フラグは自動的に落ちる (併用は DXGI が拒否する)。
    virtual void SetVSync(bool) {}
    [[nodiscard]] virtual bool GetVSync() const { return false; }

    virtual void SetRenderTarget(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources) = 0;
    /// @brief 束縛中の RT の深度を最遠値へ戻す (RenderTargetDesc::reversedZ なら 0、それ以外は 1)。
    /// @note 値を引数で受けないのは、RT の深度の向きと食い違ったクリアで深度テストが全滅するため。
    virtual void ClearDepth() = 0;
    /// @pre GraphicsCapabilities::depthRegionClear が有効で、矩形が現在の深度ターゲット内に収まること。
    virtual void ClearDepthRegion(uint32_t, uint32_t, uint32_t, uint32_t) {}

    /// @note SetViewport — 現在の描画先の一部矩形だけへ描くようビューポートを絞る。
    /// @note カスケードシャドウはシャドウマップを 2x2 タイルに分け、カスケードごとに描き込む
    /// @note       (アトラス)。深度テクスチャは 1 本のまま SRV 1 本で全カスケードを引ける。
    /// @note SetRenderTarget は呼ぶたびにビューポートを RT 全体へ戻す。
    /// @note       「SetRenderTarget → SetViewport」の順で呼び、絞った範囲は次の SetRenderTarget まで有効。
    virtual void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height) = 0;

    /// @note SetRenderTargetFace — キューブマップ RT の 1 面 (+mip) を描画先にバインドする。
    /// @note 空連動 IBL の SkyCapture が空ドームを 6 面それぞれの向きで描くために使う。
    /// @note       未対応バックエンドは no-op でよい。CreateCubemapRenderTarget 以外の RT を渡した
    /// @note       場合の挙動は実装依存。
    virtual void SetRenderTargetFace(ResourceHandle<RenderTargetTag>, uint32_t,
                                     uint32_t, ResourceManager&) {}

    /// @note かつてここに SetSampler(slot, mode) があったが削除した。サンプラーはレジスタごとに
    /// @note       意味を 1 つ固定する規約になり、正本は Assets/Shaders/Common/Binding.hlsli の SAMPLER_*
    /// @note       とバックエンド側の固定テーブル (DX12 は Root Signature の静的サンプラー) の対。
    /// @note DX12 は静的サンプラーを Root Signature へ焼き込むため 1 レジスタに 1 つの意味しか
    /// @note       持てず、動的差し替えは no-op のまま誰も気づかなかった (全画面パスの s0 が DX12 では
    /// @note       WRAP のせいで画面端が回り込む事故があった)。正本を 1 つにして構造的に防ぐ。

    /// @note GPU プロファイリング。未対応バックエンドは no-op のままでよい。
    /// @note タイムスタンプクエリで非同期に計測するため、GpuProfCollect() を呼んだ時点で
    /// @note       数フレーム前の結果が確定する (即値ではない)。
    /// @note DX12 の Begin/EndFrame は旧呼出互換の no-op。物理描画フレームが計測領域を所有する。
    virtual void GpuProfBeginFrame()                      {}
    virtual void GpuProfEndFrame()                        {}
    virtual void GpuProfBeginPass(const char*)   {}
    virtual void GpuProfEndPass(const char*)     {}
    virtual void GpuProfCollect()                         {}
    virtual const std::vector<GpuPassProfile>& GpuProfGetResults() const
    {
        static const std::vector<GpuPassProfile> s_empty;
        return s_empty;
    }

    /// @note BakeSkyLight — キャプチャ済み空キューブマップ (envCubeRT) を irradiance / prefilter キューブへ
    /// @note 畳み込み、それぞれを ITexture (TextureCube SRV) として返す。空連動 IBL の runtime 畳み込み経路。
    /// @note 畳み込み Compute は面ごとの Texture2DArray UAV を要求するバックエンド固有処理のため、
    /// @note       抽象 IRenderer は入口だけ提供する。返した ITexture は呼び出し側が
    /// @note       ResourceManager::RegisterTexture で所有する。未対応なら false。
    virtual bool BakeSkyLight(ResourceHandle<RenderTargetTag>, ResourceManager&,
                              uint32_t, uint32_t,
                              uint32_t, uint32_t,
                              std::unique_ptr<ITexture>&,
                              std::unique_ptr<ITexture>&) { return false; }

    /// @note IBL ベイク処理の実装を返す (Editor 専用)。未対応のバックエンドは nullptr を返してよい。
    /// @note IblBaker はバックエンド固有の UAV 操作を必要とするため IRenderer の factory 経由で
    /// @note       提供し、Editor が具象レンダラーへ直接ダウンキャストしなくて済むようにする。
    virtual std::unique_ptr<IIblBaker> CreateIblBaker() { return nullptr; }

    /// @note CaptureRenderTargetToPng — 指定 RenderTarget のカラーを PNG バイト列として CPU へ読み戻す。
    /// @note AI 連携 (MCP viewport.capture) が Scene View を Claude に見せるために使う。GPU 読み戻し・
    /// @note       PNG エンコードはバックエンド固有 (DX12: CommandQueue + DirectXTex) のため入口だけ提供する。
    /// @note 未対応バックエンドは false。outPng は PNG 全体のバイト列、out{Width,Height} は
    /// @note       実 RT サイズ (要求サイズではない)。
    virtual bool CaptureRenderTargetToPng(ResourceHandle<RenderTargetTag>, ResourceManager&,
                                          std::vector<uint8_t>&,
                                          uint32_t&, uint32_t&) { return false; }

    /// @note CaptureRenderTargetToLinearRGBA — 同じ RT を「絵」ではなく「数値」として読み戻す。
    /// @note PNG は 8bit UNORM へクランプされ、白飛びか単に明るいのかがエンコード時点で失われる。
    /// @note       露出・画面占有・動きの量を機械的に判定するには HDR の線形値が要る (vfx.previewMetrics が使う)。
    /// @note outRgba は width*height*4 の行優先 float 列。トーンマップもガンマ変換も行わない。
    virtual bool CaptureRenderTargetToLinearRGBA(ResourceHandle<RenderTargetTag>, ResourceManager&,
                                                 std::vector<float>&,
                                                 uint32_t&, uint32_t&) { return false; }

private:
    friend class ResourceManager;
    friend class ThreadedRendererResources;

    virtual std::unique_ptr<IBuffer> CreateNativeVertexBuffer(const void* data, size_t sizeBytes, uint32_t stride) = 0;
    /// @note CS が書き込み、IA が頂点として読むバッファ。コンピュートスキニングの出力先。
    /// @note スキニング結果を 1 度だけ計算してシャドウ・GBuffer・Forward で共有するため、同じ
    /// @note       バッファに UAV 書き込みと頂点入力の両方を許す。未対応バックエンドは nullptr を
    /// @note       返してよい (呼び出し側は VS スキニングへフォールバックする)。
    virtual std::unique_ptr<IBuffer> CreateNativeGpuWritableVertexBuffer(size_t, uint32_t) { return nullptr; }
    virtual std::unique_ptr<IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) = 0;
    virtual std::unique_ptr<IConstantBuffer> CreateNativeConstantBuffer(size_t sizeBytes) = 0;
    virtual std::unique_ptr<IShader> CreateNativeShader(const std::string& path) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTexture(const std::string& path) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromData(const uint8_t* rgba, uint32_t width, uint32_t height) = 0;
    /// @note CPU で焼いたミップ連鎖からテクスチャを作る。未対応バックエンドは nullptr を返してよい。
    /// @note 引数は 0 段目から順に並んだ RGBA8 (各段の行ピッチは width*4 固定)。ドライバの自動生成に
    /// @note       任せないのは、勾配を格納したテクスチャのように «どう縮小すれば正しいか» を呼び出し側
    /// @note       しか知らない場合があるため。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMips(
        const TextureMipData*, uint32_t) { return nullptr; }
    /// @note CreateNativeTextureFromDataMips の待たない版。転送を投入して戻る。
    /// @param[out] outUploadToken 転送完了の判定に IsUploadComplete へ渡す値。0 は完了済み。
    /// @note mips は戻った時点で手放してよい (転送元は内部の upload メモリへ複製済み)。
    /// @note 既定は同期版へ倒す。非同期転送を持たないバックエンドもそのまま動く。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMipsAsync(
        const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken)
    {
        outUploadToken = 0;
        return CreateNativeTextureFromDataMips(mips, mipCount);
    }
    /// @note 非同期転送が GPU 上で完了したか。CPU は待たない。
    virtual bool IsUploadComplete(uint64_t) const { return true; }
    /// @brief 同期バックエンドは即時完了。非同期バックエンドはデバイス削除などの失敗も返す。
    virtual UploadStatus GetUploadStatus(uint64_t token) const
    {
        return IsUploadComplete(token) ? UploadStatus::COMPLETE : UploadStatus::PENDING;
    }
    virtual std::unique_ptr<ITexture> CreateNativeTexture3DFromData(
        const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromRenderTarget(
        IRenderTarget& rt,
        uint32_t index,
        RenderTargetTextureKind kind) = 0;
    virtual std::unique_ptr<IPipelineState> CreateNativePipelineState(const PipelineStateDesc& desc) = 0;
    virtual std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc) = 0;
    /// @note 6 面キューブマップ描画先。未対応バックエンドは nullptr を返してよい。
    virtual std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t, uint32_t) { return nullptr; }
    /// @note キューブマップ RT の TextureCube SRV を ITexture 化する (TextureTag として束縛可能にする)。
    virtual std::unique_ptr<ITexture> CreateNativeCubeTextureFromRenderTarget(IRenderTarget&) { return nullptr; }
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) = 0;
    /// @note CS が RWTexture3D として書き、後段が Texture3D として読むボリューム (フロクセル霧)。
    /// @note 未対応バックエンドは nullptr を返してよい。呼び出し側は機能そのものを落とすこと。
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture3D(
        uint32_t, uint32_t, uint32_t) { return nullptr; }
    /// @note CPU から矩形単位で書き換えられるテクスチャ。ITexture::UpdateRegion と対で使う。
    /// @note 中身は未初期化ではなくゼロクリアされた状態で返すこと。
    /// @note フォントの動的アトラス (使われたグリフだけを実行時にラスタライズして貼る) が要求する。
    /// @note       Immutable な CreateNativeTextureFromData だと 1 グリフ増えるたびに全体を作り直し
    /// @note       ハンドルも毎回変わる。未対応バックエンドは nullptr でよい (呼び出し側は静的アトラスへ縮退)。
    virtual std::unique_ptr<ITexture> CreateNativeDynamicTexture(
        uint32_t, uint32_t, DynamicTextureFormat) { return nullptr; }
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;
    /// @note 初期データだけを持つ GPU ローカル SRV。専用経路がないバックエンドは通常の SRV へ縮退する。
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeGpuLocalStructuredBuffer(
        const void* data, uint32_t elementCount, uint32_t stride)
    {
        return CreateNativeStructuredBuffer(data, elementCount, stride);
    }
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;

    /// @note 旧シェーダーの破棄前に GPU 使用と依存キャッシュを解消する。安全に切り替えられなければ false。
    virtual bool PrepareShaderReload() { return true; }

public:
    /// @note 実機の能力だけを返す。描画パスと GPU 資源の可用性は呼び出し側で解決する。
    /// @note 既存の仮想関数の順序を変えないため、資源生成を含む宣言の末尾へ追加する。
    [[nodiscard]] virtual GraphicsCapabilities GetCapabilities() const { return {}; }

    /// @note フレーム内の DIRECT キューに 1 回だけ記録する。非同期コンピュート中やコンピュートバッチ内では呼ばない。
    /// @return 入力が無効、ハードウェアが未対応、または構造が構築済みの場合は false を返し、構築を記録しない。
    virtual bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag>, ResourceManager&) { return false; }

private:
    virtual std::unique_ptr<IAccelerationStructure> CreateNativeAccelerationStructure(
        const AccelerationStructureDesc&, ResourceManager&) { return nullptr; }

public:
    /// @return true は Dispatch の記録済みを示し、GPU 完了やシェーダーの計算結果を保証しない。
    /// @note 未対応・無効な入力・記録不能では false。既存 Dispatch の仮想関数位置を維持する。
    virtual bool TryDispatch(const ComputeCall&, ResourceManager&) { return false; }

    /// @note ビューごとのタグだけを切り替え、物理フレームの query 領域を再開始しない。
    virtual bool GpuProfBeginView(const GpuProfilerViewMetadata&) { return false; }
    virtual void GpuProfEndView() {}
    /// @note 最新の完了済み物理フレーム。available/complete と source serial を確認して消費する。
    virtual const GpuProfilerSnapshot& GpuProfGetSnapshot() const
    {
        static const GpuProfilerSnapshot s_empty;
        return s_empty;
    }

    /// @note ゲーム更新より前に開始し、EndFrame で所有済み RHI 入力を提出する。
    /// @note 単一スレッドの backend は no-op。Scene/Script の処理を Render Thread へ移さない。
    virtual void BeginCpuFrame(uint64_t) {}
    /// @note 前フレームの CPU 描画完了を待つ。ImGui の次フレーム開始と寿命変更の境界。
    virtual void WaitForCpuFrame() {}
    /// @note 未提出入力を破棄する。GPU に提出済みのフレームは WaitForCpuFrame で待つ。
    virtual void CancelCpuFrame() {}
    /// @note ResourceManager の構造変更と native 資源寿命を直列化する。戻る前に operation が完了する。
    virtual void ExecuteResourceOperation(const std::function<void()>& operation) { operation(); }
    /// @return 更新を所有済み入力へ取り込んだら true。false なら呼び出し元が同期実行する。
    /// @note operation が参照する転送元は operation 自身が所有すること。
    virtual bool RecordResourceUpdate(std::function<void()>) { return false; }
    /// @note 非同期ラッパー内部の再入判定。通常 backend は呼び出し元を実行スレッドとして扱う。
    [[nodiscard]] virtual bool IsRenderThread() const { return true; }
    /// @note native 資源の直接更新を同じ CPU executor へ橋渡しする。非所有で、Shutdown 前に解除する。
    virtual void SetCpuExecutor(IRenderer*) {}
    /// @note 起動時に host が設定する。描画完了待ち中のプラットフォーム送信メッセージを処理する。
    virtual void SetRenderWaitPump(void (*)()) {}

    /// @return true は計測区間の受付。native の開始成功や GPU 完了を保証しない。
    /// @pre true の場合だけ GpuProfEndRecordedView と対応させ、物理フレーム内で閉じる。
    /// @note 開始失敗時のパス計測と終了は executor が抑止する。描画命令は実行する。
    /// @see https://docs.godotengine.org/en/stable/classes/class_renderingserver.html#class-renderingserver-method-call-on-render-thread Render-thread callable ownership.
    virtual bool GpuProfRecordView(const GpuProfilerViewMetadata& metadata) { return GpuProfBeginView(metadata); }
    virtual void GpuProfEndRecordedView() { GpuProfEndView(); }

    /// @brief 同寸法・同形式の深度なしカラー面を 1〜8 面、MRT へ束縛する。
    /// @return 未対応・無効・重複する面では false。失敗時は既存の描画先を変更しない。
    /// @note カラー面の所有権は ResourceManager に残す。通常の SetRenderTarget で解除できる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-omsetrendertargets OMSetRenderTargets independent descriptor array.
    virtual bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment>, ResourceManager&) { return false; }
};

} // namespace fbzz::renderer
