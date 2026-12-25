/// @file    DX12RendererResources.cpp
/// @brief   DirectX 12 の描画器の GPU 資源の生成・読み戻し・IBL ベイクの入口 (IRenderResourceOperations)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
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
#include "Resources/DX12ResourceHeap.hpp"
#include "Resources/DX12StructuredBuffer.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <DirectXTex.h>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

namespace fbzz::renderer {

std::unique_ptr<IAccelerationStructure> DX12Renderer::CreateNativeAccelerationStructure(
    const AccelerationStructureDesc& desc, ResourceManager& resources)
{
    // 加速構造 (レイトレーシングで光線と形の交差を高速に調べるための GPU 用データ構造) を作る。
    // 生成に失敗したら nullptr を返す。
    auto structure = std::make_unique<DX12AccelerationStructure>();
    if (!structure->Init(m_context, m_stateTracker, desc, resources)) {
        return nullptr;
    }
    return structure;
}

bool DX12Renderer::BakeSkyLight(
    ResourceHandle<RenderTargetTag> handle, ResourceManager& resources,
    const SkyLightBakeParams& params, std::unique_ptr<ITexture>& outIrradiance,
    std::unique_ptr<ITexture>& outPrefilter)
{
    // 空 (スカイ) のキューブマップから、環境ライティング用の 2 枚のテクスチャを焼く (ベイク)。
    // ひとつは拡散光用のイラディアンスマップ、もうひとつは反射用のプリフィルターマップ (粗さごとにミップを分けたもの)。
    // キューブマップは立方体の 6 面で全方位の景色を持つテクスチャ。ハンドルから描画先の実体を引く。
    auto* targetBase = resources.Get(handle);
    auto* target = targetBase ? static_cast<DX12RenderTarget*>(targetBase) : nullptr;
    // キューブマップではない描画先は対象外。
    if (!target || !target->IsCubemap()) {
        return false;
    }
    // PIX のキャプチャで、このベイク区間が名前で見えるようにイベントを開く (スコープを抜けると自動で閉じる)。
    DX12ScopedPixEvent bakeEvent(m_context.GetFrameSync(), m_context.GetFrameSync().GetCommandList(),
        "Probe/Sky IBL Convolve target=" + std::to_string(handle.id)
            + ":" + std::to_string(handle.gen), 0xff65b891u);
    // ベイク用の部品は最初に必要になったときだけ作る (使わないゲームでは作らない)。
    if (!m_iblBaker) {
        m_iblBaker = std::make_unique<DX12IblBaker>(
            &m_context, &m_stateTracker, &m_pipelines.GetCache(), &m_uploadArena);
    }
    std::unique_ptr<DX12Texture> irradiance;
    std::unique_ptr<DX12Texture> prefilter;
    // 畳み込み (全方向の光を周囲から平均して、ぼかした環境光を作る処理) を GPU のコンピュートで実行する。
    if (!m_iblBaker->Convolve(*target, params, irradiance, prefilter)) {
        return false;
    }
    // 成功したときだけ出力へ渡す。失敗時は呼び出し側の値を変えない。
    outIrradiance = std::move(irradiance);
    outPrefilter = std::move(prefilter);
    return true;
}

std::unique_ptr<IIblBaker> DX12Renderer::CreateIblBaker()
{
    // HDRI (広い明るさの範囲を持つ全天球画像) をキューブマップへ変換するベイカーを作って返す。
    // コンピュート用のルートシグネチャ (シェーダーへ渡す引数の並びの表) は PSO キャッシュのものを共有する。
    return std::make_unique<DX12HdriBaker>(m_context.GetDevice(), m_pipelines.GetCache().GetComputeRootSignature());
}

/// @note RT のカラーを CPU 側 ScratchImage として掴む。PNG 化と数値評価で同じ読み戻しを共有する。
static bool CaptureDX12RenderTargetImage(DX12Context& context, const DX12StateTracker& tracker, IRenderTarget* base,
                                         DirectX::ScratchImage& outImage)
{
    // レンダーターゲットの 0 番の色を CPU へ読み戻して画像にする。スクリーンショットや自動テストの画像比較に使う。
    // IRenderTarget を DX12 の実体へ戻す。資源が無ければ読み戻せない。
    auto* target = static_cast<DX12RenderTarget*>(base);
    if (target == nullptr) {
        return false;
    }
    ID3D12Resource* resource = target->GetColorResource(0);
    if (resource == nullptr) {
        return false;
    }

    // 追跡中の現在の状態を取得する。読み戻しは資源を一度コピー元状態にして戻すので、元の状態を知っておく必要がある。
    D3D12_RESOURCE_STATES state;
    if (!tracker.ReadState(resource, state)) {
        return false;
    }
    // 非表示ビューは ImGui がサンプリングしない。実際の状態を渡し、同期読み戻し後に同じ状態へ戻す。
    // DirectXTex の CaptureTexture は、GPU の資源を CPU が読めるメモリへコピーし、完了を待って画像として返す。
    // ここでは完了を待つので重い (描画の最中に毎フレーム呼ぶものではない)。
    const HRESULT result = DirectX::CaptureTexture(context.GetFrameSync().GetCommandQueue(), resource, false, outImage, state, state);
    if (FAILED(result)) {
        FBZZ_LOG_ERROR("DX12Renderer: Render target readback failed (0x%08X)", static_cast<unsigned>(result));
    }
    return SUCCEEDED(result);
}

bool DX12Renderer::CaptureRenderTargetToPng(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources,
                                            std::vector<uint8_t>& outPng, uint32_t& outWidth, uint32_t& outHeight)
{
    // レンダーターゲットを読み戻して PNG のバイト列にする。
    DirectX::ScratchImage captured;
    if (!CaptureDX12RenderTargetImage(m_context, m_stateTracker, resources.Get(rt), captured)) {
        return false;
    }
    return detail::EncodeCapturedImageToPng(captured, outPng, outWidth, outHeight);
}

bool DX12Renderer::CaptureRenderTargetToLinearRGBA(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources,
                                                   std::vector<float>& outRgba, uint32_t& outWidth, uint32_t& outHeight)
{
    // レンダーターゲットを読み戻して、リニア (ガンマ補正前) の RGBA 浮動小数に変換する。数値で画像を評価するために使う。
    DirectX::ScratchImage captured;
    if (!CaptureDX12RenderTargetImage(m_context, m_stateTracker, resources.Get(rt), captured)) {
        return false;
    }
    return detail::ReadCapturedImageAsLinearRGBA(captured, outRgba, outWidth, outHeight);
}

std::unique_ptr<IBuffer> DX12Renderer::CreateNativeVertexBuffer(
    const void* data, size_t sizeBytes, uint32_t stride)
{
    // 頂点バッファ (メッシュの頂点データを置く GPU バッファ) を作る。stride は頂点 1 個のバイト数。
    auto buffer = std::make_unique<DX12Buffer>();
    if (!buffer->Init(&m_context, data, sizeBytes, stride, DX12Buffer::Kind::Vertex)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IBuffer> DX12Renderer::CreateNativeGpuWritableVertexBuffer(
    size_t sizeBytes, uint32_t stride)
{
    // GPU が書き込める頂点バッファを作る。スキニングなどのコンピュート処理の出力先に使う。
    auto buffer = std::make_unique<DX12Buffer>();
    if (!buffer->InitGpuWritableVertex(&m_context, &m_stateTracker, sizeBytes, stride)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IBuffer> DX12Renderer::CreateNativeIndexBuffer(const void* data, uint32_t count)
{
    // インデックスバッファ (どの頂点で三角形を作るかの番号列) を作る。要素は 32 ビットの整数。
    auto buffer = std::make_unique<DX12Buffer>();
    if (!buffer->Init(&m_context, data, static_cast<size_t>(count) * sizeof(uint32_t),
                      0, DX12Buffer::Kind::Index)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IConstantBuffer> DX12Renderer::CreateNativeConstantBuffer(size_t sizeBytes)
{
    // 定数バッファ (行列や色などの値をシェーダーへ渡す小さなバッファ) を作る。
    // アップロードアリーナから毎フレーム領域を切り出して使う。
    auto buffer = std::make_unique<DX12ConstantBuffer>();
    if (!buffer->Init(&m_uploadArena, sizeBytes)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IShader> DX12Renderer::CreateNativeShader(const std::string& path)
{
    // シェーダーファイルを読み込んで、シェーダー資源を作る。
    auto shader = std::make_unique<DX12Shader>();
    if (!shader->Init(path)) {
        return nullptr;
    }
    return shader;
}

std::unique_ptr<IShader> DX12Renderer::LoadCompiledShader(const std::string& path)
{
    // コンパイル済みの結果が使えるときだけ、シェーダー資源を作る。ファイルを読むだけで、描画の状態には触れない。
    auto shader = std::make_unique<DX12Shader>();
    if (!shader->Init(path, StaleShaderPolicy::REFUSE)) {
        return nullptr;
    }
    return shader;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTexture(const std::string& path)
{
    // 画像ファイルからテクスチャを作る。作ったらバリアの状態追跡へ登録する。
    // PIXEL_SHADER_RESOURCE は「ピクセルシェーダーで読む」状態で、普通のテクスチャの定位置。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->Init(&m_context, path)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTextureFromData(
    const uint8_t* rgba, uint32_t width, uint32_t height)
{
    // メモリ上の RGBA ピクセル列からテクスチャを作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromData(&m_context, rgba, width, height)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTextureFromDataMips(
    const TextureMipData* mips, uint32_t mipCount)
{
    // ミップ (縮小画像の連なり。遠くを描くときのちらつきを防ぐ) を最初から持つデータからテクスチャを作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromDataMips(&m_context, mips, mipCount)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTextureFromDataMipsAsync(
    const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken)
{
    // ミップ付きテクスチャを、非同期のアップロードで作る。GPU への転送完了は outUploadToken で後から確認する。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromDataMipsAsync(&m_context, mips, mipCount, outUploadToken)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

bool DX12Renderer::CanStageTextures() const
{
    // 準備と投入を分けられるのは、専用のコピーキューで転送するときだけ。
    return m_context.GetUploads().UsesCopyQueue();
}

std::unique_ptr<IStagedTexture> DX12Renderer::StageNativeTexture(const TextureMipData* mips, uint32_t mipCount)
{
    // 転送先と転送元の確保、画素のコピーを、呼んだスレッドで済ませる。
    return DX12Texture::Stage(m_context, mips, mipCount);
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTextureFromStaged(IStagedTexture& staged, uint64_t& outUploadToken)
{
    // 準備を終えた転送を投入する。準備した実体は、この描画器の StageNativeTexture が作ったものだけが届く。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromStaged(&m_context, static_cast<DX12StagedTexture&>(staged), outUploadToken)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

bool DX12Renderer::IsUploadComplete(uint64_t uploadToken) const
{
    // 指定のアップロードが GPU 側で完了したかを返す。
    return GetUploadStatus(uploadToken) == UploadStatus::COMPLETE;
}

UploadStatus DX12Renderer::GetUploadStatus(uint64_t uploadToken) const
{
    // アップロードの進み具合をアップロードキューへ問い合わせる。
    return m_context.GetUploads().GetUploadStatus(uploadToken);
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTexture3DFromData(
    const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth)
{
    // 3D テクスチャ (幅・高さ・奥行きを持つ体積データ) を作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromData3D(&m_context, rgba, width, height, depth)) {
        return nullptr;
    }
    texture->RegisterState(&m_stateTracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeTextureFromRenderTarget(
    IRenderTarget& renderTarget, uint32_t index, RenderTargetTextureKind kind)
{
    // レンダーターゲットの色または深度を、後で読めるテクスチャとして包む (コピーせずに同じ資源を指す)。
    // 深度は専用の読み取り用フォーマットで見る。
    auto& target = static_cast<DX12RenderTarget&>(renderTarget);
    ID3D12Resource* resource = kind == RenderTargetTextureKind::Depth
        ? target.GetDepthResource() : target.GetColorResource(index);
    const DXGI_FORMAT format = kind == RenderTargetTextureKind::Depth
        ? target.GetDepthSrvFormat() : target.GetColorFormat();
    // そのレンダーターゲットの資源を指す DX12Texture を作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitFromResource(&m_context, resource, format,
                                   target.GetWidth(), target.GetHeight())) {
        return nullptr;
    }
    return texture;
}

std::unique_ptr<IPipelineState> DX12Renderer::CreateNativePipelineState(const PipelineStateDesc& desc)
{
    // 描画設定 (ブレンド・深度・カリングなど) の記述を保持するだけの軽い資源。実際の PSO はシェーダーと組み合わせて後で作る。
    return std::make_unique<DX12PipelineState>(desc);
}

std::unique_ptr<IRenderTarget> DX12Renderer::CreateNativeRenderTarget(
    uint32_t width, uint32_t height, const RenderTargetDesc& desc)
{
    // 描画先 (色と深度のテクスチャの組) を作る。
    auto target = std::make_unique<DX12RenderTarget>();
    if (!target->Init(&m_context, &m_stateTracker, width, height, desc)) {
        return nullptr;
    }
    return target;
}

std::unique_ptr<IRenderTarget> DX12Renderer::CreateNativeCubemapRenderTarget(
    uint32_t size, uint32_t mipCount)
{
    // キューブマップの描画先 (6 面を持つ。反射や環境光の生成に使う) を作る。
    auto target = std::make_unique<DX12RenderTarget>();
    if (!target->InitCubemap(&m_context, &m_stateTracker, size, mipCount)) {
        return nullptr;
    }
    return target;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeCubeTextureFromRenderTarget(IRenderTarget& renderTarget)
{
    // キューブマップの描画先を、サンプリングできるキューブテクスチャとして包む。キューブマップでなければ nullptr。
    auto& target = static_cast<DX12RenderTarget&>(renderTarget);
    if (!target.IsCubemap()) {
        return nullptr;
    }
    // そのキューブマップの資源を指す DX12Texture を作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitCubeFromResource(&m_context, target.GetCubeResource(), target.GetColorFormat(),
                                       target.GetWidth(), target.GetMipCount())) {
        return nullptr;
    }
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeComputeTexture(uint32_t width, uint32_t height)
{
    // コンピュートシェーダーが書き込める (UAV: 順不同の読み書き用ビューを持つ) 2D テクスチャを作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitForCompute(&m_context, &m_stateTracker, width, height)) {
        return nullptr;
    }
    return texture;
}

namespace {

// Resource Heap Tier 1 は、描画先・深度のテクスチャと、それ以外のテクスチャを同じヒープに置けない。Tier 2 は 1 つにまとめられる。
// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_heap_tier D3D12_RESOURCE_HEAP_TIER
ResourceHeapKind PlacedHeapKind(const DX12Context& context, bool isRenderTargetOrDepth)
{
    if (context.GetFeatures().GetResourceHeapTier() != D3D12_RESOURCE_HEAP_TIER_1) {
        return ResourceHeapKind::ALL;
    }
    return isRenderTargetOrDepth ? ResourceHeapKind::RT_DS_TEXTURES : ResourceHeapKind::NON_RT_DS_TEXTURES;
}

} // namespace

std::unique_ptr<IResourceHeap> DX12Renderer::CreateNativeResourceHeap(const ResourceHeapDesc& desc)
{
    // 配置リソースの置き場になるヒープを作る。
    auto heap = std::make_unique<DX12ResourceHeap>();
    if (!heap->Init(&m_context, desc)) {
        return nullptr;
    }
    return heap;
}

std::unique_ptr<IRenderTarget> DX12Renderer::CreateNativePlacedRenderTarget(
    uint32_t width, uint32_t height, const RenderTargetDesc& desc, IResourceHeap& heap, uint64_t offset)
{
    // ヒープの offset へ描画先を置く。置いた直後は未活性。
    auto* const dxHeap = heap.BacksMemory() ? static_cast<DX12ResourceHeap*>(&heap) : nullptr;
    auto target = std::make_unique<DX12RenderTarget>();
    if (!dxHeap || !target->InitPlaced(&m_context, &m_stateTracker, width, height, desc, dxHeap->GetHeap(), offset)) {
        return nullptr;
    }
    return target;
}

PlacedAllocationInfo DX12Renderer::QueryNativeRenderTargetAllocation(
    uint32_t width, uint32_t height, const RenderTargetDesc& desc) const
{
    // 描画先 (色の面と深度) をヒープへ置くのに要る大きさを、デバイスへ問い合わせる。
    PlacedAllocationInfo info;
    if (!DX12RenderTarget::QueryAllocation(&m_context, width, height, desc, info.sizeBytes, info.alignment)) {
        return {};
    }
    info.kind = PlacedHeapKind(m_context, true);
    return info;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativePlacedComputeTexture(
    uint32_t width, uint32_t height, IResourceHeap& heap, uint64_t offset)
{
    // ヒープの offset へコンピュート用テクスチャを置く。置いた直後は未活性。
    auto* const dxHeap = heap.BacksMemory() ? static_cast<DX12ResourceHeap*>(&heap) : nullptr;
    auto texture = std::make_unique<DX12Texture>();
    if (!dxHeap || !texture->InitForComputePlaced(&m_context, &m_stateTracker, width, height, dxHeap->GetHeap(), offset)) {
        return nullptr;
    }
    return texture;
}

PlacedAllocationInfo DX12Renderer::QueryNativeComputeTextureAllocation(uint32_t width, uint32_t height) const
{
    // コンピュート用テクスチャをヒープへ置くのに要る大きさを、デバイスへ問い合わせる。
    PlacedAllocationInfo info;
    if (!DX12Texture::QueryComputeAllocation(&m_context, width, height, info.sizeBytes, info.alignment)) {
        return {};
    }
    info.kind = PlacedHeapKind(m_context, false);
    return info;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeComputeTexture3D(
    uint32_t width, uint32_t height, uint32_t depth)
{
    // コンピュートシェーダーが書き込める 3D テクスチャを作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitForCompute3D(&m_context, &m_stateTracker, width, height, depth)) {
        return nullptr;
    }
    return texture;
}

std::unique_ptr<ITexture> DX12Renderer::CreateNativeDynamicTexture(
    uint32_t width, uint32_t height, DynamicTextureFormat format)
{
    // CPU から毎フレーム書き換える動的テクスチャを作る。
    auto texture = std::make_unique<DX12Texture>();
    if (!texture->InitDynamic(&m_context, &m_stateTracker, width, height, format)) {
        return nullptr;
    }
    return texture;
}

std::unique_ptr<IStructuredBuffer> DX12Renderer::CreateNativeStructuredBuffer(
    const void* data, uint32_t count, uint32_t stride)
{
    // 構造化バッファ (同じ型の要素が並んだ配列をシェーダーから読むバッファ) を作る。読み取り専用。
    auto buffer = std::make_unique<DX12StructuredBuffer>();
    if (!buffer->Init(&m_context, &m_stateTracker, data, count, stride, DX12StructuredBufferKind::UPLOAD)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IStructuredBuffer> DX12Renderer::CreateNativeGpuLocalStructuredBuffer(
    const void* data, uint32_t count, uint32_t stride)
{
    // GPU 専用メモリに置く構造化バッファを作る。CPU からは触れないが GPU が最速で読める。
    auto buffer = std::make_unique<DX12StructuredBuffer>();
    if (!buffer->Init(&m_context, &m_stateTracker, data, count, stride, DX12StructuredBufferKind::GPU_LOCAL_READ_ONLY)) {
        return nullptr;
    }
    return buffer;
}

std::unique_ptr<IStructuredBuffer> DX12Renderer::CreateNativeRWStructuredBuffer(
    const void* data, uint32_t count, uint32_t stride)
{
    // 読み書き可能な構造化バッファ (RW) を作る。コンピュートシェーダーが書き込むのに使う。
    auto buffer = std::make_unique<DX12StructuredBuffer>();
    if (!buffer->Init(&m_context, &m_stateTracker, data, count, stride, DX12StructuredBufferKind::READ_WRITE)) {
        return nullptr;
    }
    return buffer;
}

} // namespace fbzz::renderer
