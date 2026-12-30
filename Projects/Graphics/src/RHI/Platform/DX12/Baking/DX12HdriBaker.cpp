/// @file    DX12HdriBaker.cpp
/// @brief   IIblBaker の DX12 実装 — HDRI equirect → 4 DDS + .ibl をフレーム非依存で同期ベイクする。
/// @author  Hasegawa Jin
/// @date    2026-07-15
/// @note 処理フロー (compiled_dx12 の bindless 対応シェーダーを使用):
/// @note [Phase 1]  equirect float* → GPU 2D → EquirectToCubemap CS × 6 面 → Env Cubemap mip0
/// @note → CaptureTexture で読み戻し → DirectXTex GenerateMipMaps で mip 連鎖生成
/// @note → *_env.dds 保存 + GPU へ mip 付きで再アップロード
/// @note [Phase 2]  IrradianceConvolution CS × 6 → *_irr.dds
/// @note PrefilteredEnvMap CS × (面 × mip) → *_prefilter.dds
/// @note BRDFIntegration CS × 1 → *_brdf.dds
/// @note IBL 記述子の保存はホストが行う。
/// @note DX12 固有事情:
/// @note - GenerateMips が無いため env mip 連鎖は CPU (DirectXTex) で作り GPU へ戻す。
/// @note - 即時実行が無いため自前コマンドリスト + フェンスで各フェーズを完全同期する。
/// @note DirectXTex が WIC を使う経路のための保険。
#pragma comment(lib, "ole32.lib")

#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12HdriBaker.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../DX12ResourceDescs.hpp"
#include "../Commands/DX12FenceCompletion.hpp"

#include <Graphics/RHI/Resources/BindlessIndices.hpp>

#include "../DX12Context.hpp"
#include "../Pipeline/DX12PsoCache.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/StringUtils.hpp>

/// @note d3d12.h (DX12HdriBaker.hpp 経由) の後に include し DX12 版 API を有効化する。
#include <DirectXTex.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fbzz::renderer {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

/// @note 定数バッファ構造体 (HLSL 側 cbuffer と 1:1 でレイアウトを合わせる)
/// コンピュートシェーダーの定数バッファ (HLSL 側と並びを合わせる)。拡散光の畳み込みと、正距円筒からキューブへの変換で共用する。
/// 定数バッファは 16 バイト境界が必要なので alignas(16)。
struct alignas(16) CbIblFace {
    uint32_t faceIndex;
    uint32_t textureSize;
    uint32_t phiSteps;   ///< IrradianceConvolution の半球積分分割数 (Equirect は 0)
    uint32_t thetaSteps;
};
/// 鏡面反射のプリフィルター用の定数バッファ。pad は 16 バイトの倍数にそろえる詰め物。
struct alignas(16) CbPrefilter {
    uint32_t faceIndex;
    uint32_t outputSize;
    float    roughness;
    uint32_t sampleCount;
    uint32_t envMipCount;
    uint32_t pad0, pad1, pad2;
};

/// @note Compute Root Signature の固定スロット割り当て (DX12PsoCache と一致)
static_assert(cb::IBL_FACE == cb::IBL_PREFILTER);
/// @note SRV / UAV テーブルは bindless 移行で撤去済み。添字は b14 (kBindlessIndicesRootParam) で配る。


/// キューブマップと LUT は 16 ビット浮動小数の RGBA。HDR の明るさを保て、32 ビットより容量が半分になる。
/// 正距円筒の元画像は 32 ビット浮動小数のまま GPU へ渡す (精度を落とさずに読み込むため)。
constexpr DXGI_FORMAT CUBE_FORMAT     = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT EQUIRECT_FORMAT = DXGI_FORMAT_R32G32B32A32_FLOAT;

/// @note Editor DDS ベイクは高品質な半球積分 (DX11 と同じ 200×50=10000 サンプル) を使う。
constexpr uint32_t IRRADIANCE_PHI   = 200;
constexpr uint32_t IRRADIANCE_THETA = 50;

/// @note shader-visible ヒープと CB リングの容量。1 フェーズ内の全 Dispatch 分を賄えれば十分
/// @note (BeginRecording でリセットするため、最大フェーズ = irradiance6 + prefilter(6×最大8) + brdf1)。
/// 1 フェーズ内の Dispatch に必要な数を賄える大きさにしている (上のコメント参照)。
constexpr uint32_t DESCRIPTOR_CAPACITY = 512;
constexpr size_t   CONSTANT_CAPACITY   = 64u * 1024u;

/// @brief ベイク入力と、デバイスの準備を確かめる。足りなければログを出して false。
bool ValidateBakeInput(const IblBakeInput& input, bool deviceReady)
{
    if (!input.pixels || input.equirectW == 0 || input.equirectH == 0) {
        FBZZ_LOG_ERROR("DX12HdriBaker: pixel data is empty");
        return false;
    }
    if (input.compiledShadersDir.empty()) {
        FBZZ_LOG_ERROR("DX12HdriBaker: compiledShadersDir is not set");
        return false;
    }
    if (!deviceReady) {
        FBZZ_LOG_ERROR("DX12HdriBaker: DX12 device or root signature is invalid");
        return false;
    }
    return true;
}

/// @brief env キューブの mip 0 を CPU へ読み戻し、縮小画像 (ミップ) を 1×1 まで生成する。
/// GPU のミップ自動生成 (GenerateMips) が D3D12 には無いので、ミップ連鎖は CPU のライブラリ (DirectXTex) で作る。
/// ミップは遠くや粗い反射を読むときのちらつきを抑える。
bool BuildEnvMipChain(ID3D12CommandQueue* queue, ID3D12Resource* envMip0, DirectX::ScratchImage& envChain)
{
    DirectX::ScratchImage envMip0Image;
    if (FAILED(DirectX::CaptureTexture(
            queue, envMip0, /*isCubeMap*/ true, envMip0Image,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: CaptureTexture failed for the env cubemap");
        return false;
    }
    // FANT(=box) の非 WIC パスを強制する。WIC/COM 初期化状態に依存せず、FP16 cube を確実に処理する。
    const auto mipFilter = static_cast<DirectX::TEX_FILTER_FLAGS>(
        DirectX::TEX_FILTER_FANT | DirectX::TEX_FILTER_FORCE_NON_WIC);
    if (FAILED(DirectX::GenerateMipMaps(
            envMip0Image.GetImages(), envMip0Image.GetImageCount(), envMip0Image.GetMetadata(),
            mipFilter, /*levels=*/0, envChain))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: GenerateMipMaps failed for the env cubemap");
        return false;
    }
    return true;
}

/// @brief 出力先フォルダを (無ければ) 作り、mip 連鎖付きの env キューブを DDS で保存する。
bool SaveEnvChain(const DirectX::ScratchImage& envChain, const std::string& outputDir, const std::string& envPath)
{
    std::error_code ec;
    fs::create_directories(util::StringUtils::ToWide(outputDir), ec);
    if (ec) {
        return false;
    }
    if (FAILED(DirectX::SaveToDDSFile(
            envChain.GetImages(), envChain.GetImageCount(), envChain.GetMetadata(),
            DirectX::DDS_FLAGS_NONE, util::StringUtils::ToWide(envPath).c_str()))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to save *_env.dds [%s]", envPath.c_str());
        return false;
    }
    return true;
}

} // namespace

DX12HdriBaker::DX12HdriBaker(ID3D12Device* device, ID3D12RootSignature* rootSignature)
    : m_device(device), m_rootSignature(rootSignature)
{
    // ベイクに使う GPU デバイスと、コンピュート用ルートシグネチャ (シェーダーへ渡す引数の表) を借りて保持する。
}

DX12HdriBaker::~DX12HdriBaker()
{
    // 定数バッファは Map したままなので、破棄時に Unmap する。
    if (m_constantUpload && m_constantMapped) {
        m_constantUpload->Unmap(0, nullptr);
    }
}

/// @note メインエントリー

DX12HdriBaker::Resource DX12HdriBaker::RenderEnvMip0(const IblBakeInput& input)
{
    // 正距円筒 (地球儀の地図のように全方位を 1 枚の長方形に広げた画像) を、キューブマップの mip 0 へ変換する。
    // GPU 完了まで生存させる upload バッファは、この関数の中で ExecuteAndWait まで持つ。
    Resource equirectTex;
    Resource equirectUpload;
    Resource envMip0 = CreateCubemap(input.envCubemapSize, 1);
    if (!envMip0 || !BeginRecording()) {
        return {};
    }
    // CPU の画像を GPU のテクスチャへコピーする命令を記録し、入力画像を読むためのビュー (SRV) を作る。
    if (!UploadEquirect(input.pixels, input.equirectW, input.equirectH, equirectTex, equirectUpload)) {
        return {};
    }
    const uint32_t equirectSrv = CreateEquirectSrv(equirectTex.Get());
    for (uint32_t face = 0; face < 6; ++face) {
        // キューブの 6 面それぞれについて、コンピュートシェーダーで面のピクセルごとに正距円筒画像から色を引いて書き込む。
        const CbIblFace cb{face, input.envCubemapSize, 0, 0};
        if (!DispatchFace({m_psoEquirect.Get(), equirectSrv, envMip0.Get(), face, 0, input.envCubemapSize}, &cb, sizeof(cb))) {
            return {};
        }
    }
    // ここまで記録した命令を GPU で実行して、完了まで待つ。
    if (!ExecuteAndWait()) {
        return {};
    }
    return envMip0;
}

bool DX12HdriBaker::DispatchFace(const FaceJob& job, const void* constants, size_t constantsSize)
{
    // 定数を積み、書き込み先の面の UAV を作って、シェーダーを 1 回記録する。どれかが作れなければ失敗。
    const auto cbVA = PushConstants(constants, constantsSize);
    const auto uav  = CreateFaceUav(job.target, job.face, job.mip);
    if (!cbVA || job.srv == INVALID_BINDLESS_INDEX || uav == INVALID_BINDLESS_INDEX) {
        return false;
    }
    Dispatch(job.pso, cbVA, job.srv, uav, job.size);
    return true;
}

bool DX12HdriBaker::ConvolveEnvironment(const IblBakeInput& input,
    const std::vector<D3D12_SUBRESOURCE_DATA>& envSubresources, uint32_t envMipCount,
    Resource& irradianceCube, Resource& prefilterCube, Resource& brdfLut)
{
    // ミップ付きの環境キューブマップを GPU に作り直し、CPU のミップ連鎖をアップロードする。畳み込みはこのミップを使うため。
    Resource envCube = CreateCubemap(input.envCubemapSize, envMipCount);
    // 計算結果の出力先を作る。拡散光 (イラディアンス)・粗さ別の反射 (プリフィルター)・BRDF LUT (視線角と粗さから反射率を引く表)。
    irradianceCube = CreateCubemap(input.irradianceSize, 1);
    prefilterCube  = CreateCubemap(input.prefilteredSize, input.prefilteredMipCount);
    brdfLut        = CreateLut(input.brdfLutSize);
    if (!envCube || !irradianceCube || !prefilterCube || !brdfLut) {
        return false;
    }
    // env の subresource upload バッファ (GPU 完了まで生存)
    Resource envUpload;
    if (!BeginRecording()) {
        return false;
    }
    // env cube は CreateCubemap が UAV 状態で作るので、アップロードのため COPY_DEST へ戻す。
    // リソースバリアは、資源の用途の切り替えを GPU に伝える命令。アップロード後は、コンピュートシェーダーが読む状態へ切り替える。
    Transition(envCube.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!RecordUpload(envCube.Get(), envSubresources.data(),
                      static_cast<uint32_t>(envSubresources.size()), envUpload)) {
        return false;
    }
    Transition(envCube.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // 畳み込みの入力として環境キューブを読むためのビュー (SRV) を作る。
    const uint32_t envSrv = CreateCubeSrv(envCube.Get(), envMipCount);
    if (envSrv == INVALID_BINDLESS_INDEX) {
        return false;
    }
    // Irradiance (6 面): 半球を φ 200 × θ 50 の格子で積分する。
    for (uint32_t face = 0; face < 6; ++face) {
        const CbIblFace cb{face, input.irradianceSize, IRRADIANCE_PHI, IRRADIANCE_THETA};
        if (!DispatchFace({m_psoIrradiance.Get(), envSrv, irradianceCube.Get(), face, 0, input.irradianceSize}, &cb, sizeof(cb))) {
            return false;
        }
    }
    // Prefilter (面 × mip)。roughness は mip を [0,1] に均等割りする。
    for (uint32_t mip = 0; mip < input.prefilteredMipCount; ++mip) {
        const uint32_t mipSize = (std::max)(1u, input.prefilteredSize >> mip);
        const float roughness = input.prefilteredMipCount > 1
            ? static_cast<float>(mip) / static_cast<float>(input.prefilteredMipCount - 1) : 0.0f;
        for (uint32_t face = 0; face < 6; ++face) {
            const CbPrefilter cb{face, mipSize, roughness, input.sampleCount, envMipCount, 0, 0, 0};
            if (!DispatchFace({m_psoPrefilter.Get(), envSrv, prefilterCube.Get(), face, mip, mipSize}, &cb, sizeof(cb))) {
                return false;
            }
        }
    }
    // BRDF LUT を 1 回で計算する (CB 無し / SRV 無し。シェーダーは GetDimensions で寸法を得る)。
    const auto uav = CreateLutUav(brdfLut.Get());
    if (uav == INVALID_BINDLESS_INDEX) {
        return false;
    }
    Dispatch(m_psoBrdf.Get(), 0, INVALID_BINDLESS_INDEX, uav, input.brdfLutSize);
    return ExecuteAndWait();
}

bool DX12HdriBaker::Bake(
    const IblBakeInput& input, const std::string& outputDir,
    const std::string& baseName, IblBakeOutput& output)
{
    // HDRI (広い明るさの範囲を持つ全天球画像) から環境ライティング用のファイルを焼く (ベイク) 入口。
    // 手順は、(1) 正距円筒画像をキューブマップへ変換 (2) CPU でミップ連鎖を作る (3) 拡散光・鏡面反射・BRDF LUT を GPU で計算 (4) DDS ファイルへ保存。
    // フレーム描画とは独立した専用のキューで実行し、各段階で GPU の完了を待つ。
    if (!ValidateBakeInput(input, m_device && m_rootSignature)) {
        return false;
    }
    // ベイク用の共通資源 (キュー・アロケーター・フェンス・ヒープ) と、4 本のコンピュート PSO を準備する。
    if (!EnsureCommon() || !EnsurePipelines(input.compiledShadersDir)) {
        return false;
    }
    // 進捗を呼び出し側へ知らせる。false が返ったらユーザーによる中止なので、処理を打ち切る。
    const auto report = [&](int percent) { return !input.reportProgress || input.reportProgress(percent); };
    if (!report(25)) {
        return false;
    }
    // 正距円筒画像から環境キューブマップの mip 0 を生成し、CPU へ読み戻してミップ連鎖を作る。
    DirectX::ScratchImage envChain;
    {
        // 大きい HDRI では数百 MB になり得るため、mip 0 は連鎖を作ったらすぐ手放す。
        Resource envMip0 = RenderEnvMip0(input);
        if (!envMip0 || !BuildEnvMipChain(m_queue.Get(), envMip0.Get(), envChain)) {
            return false;
        }
    }
    const uint32_t envMipCount = static_cast<uint32_t>(envChain.GetMetadata().mipLevels);
    // 出力ファイル名を作る。env・irr・prefilter・brdf の 4 つの DDS (GPU がそのまま読める形式のテクスチャファイル)。
    auto makePath = [&](const char* suffix) {
        return outputDir + "/" + baseName + suffix + ".dds";
    };
    const std::string envPath       = makePath("_env");
    const std::string irrPath       = makePath("_irr");
    const std::string prefilterPath = makePath("_prefilter");
    const std::string brdfPath      = makePath("_brdf");
    if (!report(55)) {
        return false;
    }
    // 畳み込み用に mip 連鎖付き env cube を GPU へ再アップロードし、拡散光・反射・BRDF LUT を計算する。
    std::vector<D3D12_SUBRESOURCE_DATA> envSubresources;
    if (FAILED(DirectX::PrepareUpload(
            m_device.Get(), envChain.GetImages(), envChain.GetImageCount(),
            envChain.GetMetadata(), envSubresources))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: PrepareUpload failed for the env cubemap");
        return false;
    }
    Resource irradianceCube, prefilterCube, brdfLut;
    if (!ConvolveEnvironment(input, envSubresources, envMipCount, irradianceCube, prefilterCube, brdfLut)) {
        return false;
    }
    // ここまでを中止可能とする。書き出し開始後は最後まで一連の出力を確定させる。
    if (!report(90)) {
        return false;
    }
    // 読み戻して DDS 保存 (irradiance / prefilter は cube、brdf は 2D)。
    if (!SaveEnvChain(envChain, outputDir, envPath) || !SaveDds(irradianceCube.Get(), true, irrPath)
        || !SaveDds(prefilterCube.Get(), true, prefilterPath) || !SaveDds(brdfLut.Get(), false, brdfPath)) {
        return false;
    }
    // 呼び出し側へ、書き出したファイルのパスを返す。
    output.envCubemapPath      = envPath;
    output.irradiancePath      = irrPath;
    output.prefilteredPath     = prefilterPath;
    output.brdfLutPath         = brdfPath;
    output.prefilteredMipCount = input.prefilteredMipCount;
    return true;
}

/// @note 初期化

bool DX12HdriBaker::EnsureCommon()
{
    // ベイク専用の GPU 資源を 1 回だけ作る。描画用のキューとは別に専用のキューを持つので、描画を止めずにベイクできる。
    // 作る物は、コマンドキュー・アロケーター・フェンス・シェーダーから見えるヒープ・定数バッファ用のアップロード領域。
    // 構築済み
    if (m_constantMapped) {
        return true;
    }

    // 描画用のキュー・コンテキストを待たせず、ベイク所有のコマンドとリソースだけを実行する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Multi-engine synchronization
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    // 描画・コンピュートの両方を実行できる万能の種類のキューにする。
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)))) {
        return false;
    }
    SetObjectName(m_queue.Get(), "HDRI Bake Queue");

    if (FAILED(m_device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocator)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create the command allocator");
        return false;
    }
    SetObjectName(m_allocator.Get(), "HDRI Bake Allocator");
    if (FAILED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create the fence");
        return false;
    }
    SetObjectName(m_fence.Get(), "HDRI Bake Fence");
    // シェーダーから見えるディスクリプターヒープ。bindless の添字はこの中の位置。
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = DESCRIPTOR_CAPACITY;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_descriptorHeap)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create the descriptor heap");
        return false;
    }
    SetObjectName(m_descriptorHeap.Get(), "HDRI Bake Descriptors");
    m_descriptorIncrement = m_device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // 定数バッファのアップロード領域 (64 KiB)。1 フェーズ内の全 Dispatch の定数を溜められる大きさ。
    D3D12_RESOURCE_DESC cbDesc = MakeBufferResourceDesc(CONSTANT_CAPACITY);
    const auto uploadHeap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    if (FAILED(m_device->CreateCommittedResource(
            &uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&m_constantUpload)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create the constant buffer upload resource");
        return false;
    }
    SetObjectName(m_constantUpload.Get(), "HDRI Bake Constants");
    // CPU から読まないことを宣言して Map する。書き込み専用なのでドライバーが余計な処理を省ける。
    const D3D12_RANGE noRead{0, 0};
    if (FAILED(m_constantUpload->Map(0, &noRead, reinterpret_cast<void**>(&m_constantMapped)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to map the constant buffer");
        return false;
    }
    return true;
}

bool DX12HdriBaker::EnsurePipelines(const std::string& compiledShadersDir)
{
    // 4 本のコンピュートシェーダーをコンパイル済みファイル (CSO) から読み込んで PSO にする。フォルダが変わらなければ再利用する。
    if (m_psoEquirect && m_loadedCompiledDir == compiledShadersDir)
        // 同じディレクトリで構築済み
        return true;

    m_psoEquirect   = LoadComputePso(compiledShadersDir + "IBL.EquirectToCubemap.cs.cso");
    m_psoIrradiance = LoadComputePso(compiledShadersDir + "IBL.IrradianceConvolution.cs.cso");
    m_psoPrefilter  = LoadComputePso(compiledShadersDir + "IBL.PrefilteredEnvMap.cs.cso");
    m_psoBrdf       = LoadComputePso(compiledShadersDir + "PostProcess.AmbientOcclusion.BRDFIntegration.cs.cso");
    if (!m_psoEquirect || !m_psoIrradiance || !m_psoPrefilter || !m_psoBrdf) {
        m_loadedCompiledDir.clear();
        return false;
    }
    m_loadedCompiledDir = compiledShadersDir;
    return true;
}

ComPtr<ID3D12PipelineState> DX12HdriBaker::LoadComputePso(const std::string& csoPath)
{
    // コンパイル済みシェーダー (CSO) のファイルを読み、コンピュート PSO を作る。
    const auto blob = LoadBinary(csoPath);
    if (blob.empty()) {
        FBZZ_LOG_ERROR("DX12HdriBaker: cannot load CSO [%s]", csoPath.c_str());
        return nullptr;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_rootSignature.Get();
    desc.CS = {blob.data(), blob.size()};
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create compute PSO [%s]", csoPath.c_str());
        return nullptr;
    }
    SetObjectName(pso.Get(), csoPath);
    return pso;
}

/// @note フェーズ制御

bool DX12HdriBaker::BeginRecording()
{
    // 命令の記録を開始する。コマンドリストを作り直し、ヒープとルートシグネチャを設定する。
    // 定数とディスクリプターの使用位置も先頭に戻す (1 フェーズごとに使い切りで再利用する)。
    // 前回のベイクが記録途中で中断していても、未提出のリストを破棄して新しく記録できる。
    m_commandList.Reset();
    if (FAILED(m_allocator->Reset())) {
        return false;
    }
    if (FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocator.Get(),
            nullptr, IID_PPV_ARGS(&m_commandList)))) {
        return false;
    }
    SetObjectName(m_commandList.Get(), "HDRI Bake List");
    ID3D12DescriptorHeap* heaps[] = {m_descriptorHeap.Get()};
    m_commandList->SetDescriptorHeaps(1, heaps);
    m_commandList->SetComputeRootSignature(m_rootSignature.Get());
    m_descriptorOffset = 0;
    m_constantOffset = 0;
    return true;
}

bool DX12HdriBaker::ExecuteAndWait()
{
    // 記録した命令を閉じて専用キューへ投入し、フェンスで完了を待つ。完全に同期するので、結果をすぐ CPU から読める。
    if (FAILED(m_commandList->Close())) {
        FBZZ_LOG_ERROR("DX12HdriBaker: command list Close failed");
        return false;
    }
    ID3D12CommandList* lists[] = {m_commandList.Get()};
    ID3D12CommandQueue* queue = m_queue.Get();
    queue->ExecuteCommandLists(1, lists);
    const uint64_t value = ++m_fenceValue;
    if (FAILED(queue->Signal(m_fence.Get(), value))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: fence Signal failed");
        return false;
    }
    return WaitForSubmittedFence(*m_fence.Get(), value);
}

/// @note ヘルパ

DX12HdriBaker::Descriptor DX12HdriBaker::AllocateDescriptor()
{
    // ベイク用ヒープの次の空き枠を 1 つ返す。CPU 側 (書き込み) と GPU 側 (参照) のハンドルと添字を持つ。
    Descriptor result;
    if (m_descriptorOffset >= DESCRIPTOR_CAPACITY) {
        FBZZ_LOG_ERROR("DX12HdriBaker: descriptor heap exhausted");
        // ptr == 0 で失敗を伝える
        return result;
    }
    const SIZE_T shift = static_cast<SIZE_T>(m_descriptorOffset) * m_descriptorIncrement;
    result.cpu = m_descriptorHeap->GetCPUDescriptorHandleForHeapStart();
    result.cpu.ptr += shift;
    result.gpu = m_descriptorHeap->GetGPUDescriptorHandleForHeapStart();
    result.gpu.ptr += shift;
    result.index = m_descriptorOffset;
    ++m_descriptorOffset;
    return result;
}

D3D12_GPU_VIRTUAL_ADDRESS DX12HdriBaker::PushConstants(const void* data, size_t size)
{
    // 定数を定数バッファの領域へ追記して、その GPU アドレスを返す。先頭位置は 256 バイト境界に揃える。
    // root CBV は 256B アラインが必須。
    constexpr size_t kAlign = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
    const size_t offset = (m_constantOffset + kAlign - 1) & ~(kAlign - 1);
    if (offset + size > CONSTANT_CAPACITY) {
        FBZZ_LOG_ERROR("DX12HdriBaker: constant buffer ring exhausted");
        return 0;
    }
    std::memcpy(m_constantMapped + offset, data, size);
    m_constantOffset = offset + size;
    return m_constantUpload->GetGPUVirtualAddress() + offset;
}

DX12HdriBaker::Resource DX12HdriBaker::CreateCubemap(uint32_t size, uint32_t mipCount)
{
    // キューブマップ (6 面 × ミップ) を GPU 専用メモリに作る。
    // コンピュートシェーダーが書き込めるよう UAV を許可し、初期状態も UAV にする。
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size;
    desc.Height = size;
    desc.DepthOrArraySize = 6;
    desc.MipLevels = static_cast<UINT16>(mipCount);
    desc.Format = CUBE_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    Resource resource;
    if (FAILED(m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            nullptr, IID_PPV_ARGS(&resource)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create cubemap (size=%u mip=%u)", size, mipCount);
        return nullptr;
    }
    SetIndexedObjectName(resource.Get(), "HDRI Bake Cube", size);
    return resource;
}

DX12HdriBaker::Resource DX12HdriBaker::CreateLut(uint32_t size)
{
    // BRDF LUT 用の 2D テクスチャを作る。
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size;
    desc.Height = size;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    // 実行時 ComputeTexture と同じ RGBA16F。利用側は RG のみ読む
    desc.Format = CUBE_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    Resource resource;
    if (FAILED(m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            nullptr, IID_PPV_ARGS(&resource)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create BRDF LUT (size=%u)", size);
        return nullptr;
    }
    SetObjectName(resource.Get(), "HDRI Bake BRDF LUT");
    return resource;
}

uint32_t DX12HdriBaker::CreateEquirectSrv(ID3D12Resource* equirect)
{
    // 入力の正距円筒画像を読むための SRV (シェーダー用の読み取りビュー) を、ヒープの空き枠に作って添字を返す。
    const Descriptor slot = AllocateDescriptor();
    if (!slot.cpu.ptr) {
        return INVALID_BINDLESS_INDEX;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = EQUIRECT_FORMAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    m_device->CreateShaderResourceView(equirect, &srv, slot.cpu);
    return slot.index;
}

uint32_t DX12HdriBaker::CreateCubeSrv(ID3D12Resource* cube, uint32_t mipCount)
{
    // キューブマップをキューブとして読む SRV を作る。全ミップを見える範囲にする。
    const Descriptor slot = AllocateDescriptor();
    if (!slot.cpu.ptr) {
        return INVALID_BINDLESS_INDEX;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = CUBE_FORMAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.TextureCube.MostDetailedMip = 0;
    srv.TextureCube.MipLevels = mipCount;
    m_device->CreateShaderResourceView(cube, &srv, slot.cpu);
    return slot.index;
}

uint32_t DX12HdriBaker::CreateFaceUav(
    ID3D12Resource* cube, uint32_t face, uint32_t mip)
{
    // キューブの 1 面・1 ミップへ書き込むための UAV を作る。
    const Descriptor slot = AllocateDescriptor();
    if (!slot.cpu.ptr) {
        return INVALID_BINDLESS_INDEX;
    }
    // Cubemap の各面 = Texture2DArray の 1 スライス。シェーダーは g_output[uint3(x,y,0)] を書くため
    // ArraySize=1 のビューにすることでスライス 0 = 対象面へ写る。
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = CUBE_FORMAT;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    uav.Texture2DArray.MipSlice = mip;
    uav.Texture2DArray.FirstArraySlice = face;
    uav.Texture2DArray.ArraySize = 1;
    m_device->CreateUnorderedAccessView(cube, nullptr, &uav, slot.cpu);
    return slot.index;
}

uint32_t DX12HdriBaker::CreateLutUav(ID3D12Resource* lut)
{
    // BRDF LUT へ書き込むための UAV を作る。
    const Descriptor slot = AllocateDescriptor();
    if (!slot.cpu.ptr) {
        return INVALID_BINDLESS_INDEX;
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = CUBE_FORMAT;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    m_device->CreateUnorderedAccessView(lut, nullptr, &uav, slot.cpu);
    return slot.index;
}

bool DX12HdriBaker::RecordUpload(
    ID3D12Resource* dest, const D3D12_SUBRESOURCE_DATA* subs,
    uint32_t count, Resource& uploadKeepAlive)
{
    // CPU のデータを、アップロードバッファ経由で GPU のテクスチャへコピーする命令を記録する。
    // GetCopyableFootprints でバッファ内の配置を問い合わせ、その行ピッチに合わせて 1 行ずつ書き込む。
    const D3D12_RESOURCE_DESC destDesc = dest->GetDesc();
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(count);
    std::vector<UINT> numRows(count);
    std::vector<UINT64> rowSizes(count);
    UINT64 totalBytes = 0;
    m_device->GetCopyableFootprints(&destDesc, 0, count, 0,
        layouts.data(), numRows.data(), rowSizes.data(), &totalBytes);

    D3D12_RESOURCE_DESC bufDesc = MakeBufferResourceDesc(totalBytes);
    const auto uploadHeap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    if (FAILED(m_device->CreateCommittedResource(
            &uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&uploadKeepAlive)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create upload buffer (%llu bytes)",
                       static_cast<unsigned long long>(totalBytes));
        return false;
    }
    SetObjectName(uploadKeepAlive.Get(), "HDRI Bake Upload");
    void* mappedData = nullptr;
    const D3D12_RANGE noRead{0, 0};
    if (FAILED(uploadKeepAlive->Map(0, &noRead, &mappedData))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to map upload buffer");
        return false;
    }
    auto* mapped = static_cast<uint8_t*>(mappedData);
    // GPU の要求する行ピッチ (256B アライン) に合わせて subresource を行単位でコピーする。
    for (uint32_t i = 0; i < count; ++i) {
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout = layouts[i];
        const auto* src = static_cast<const uint8_t*>(subs[i].pData);
        for (uint32_t row = 0; row < numRows[i]; ++row) {
            std::memcpy(
                mapped + layout.Offset + static_cast<SIZE_T>(layout.Footprint.RowPitch) * row,
                src + subs[i].RowPitch * row,
                static_cast<size_t>(rowSizes[i]));
        }
    }
    uploadKeepAlive->Unmap(0, nullptr);

    for (uint32_t i = 0; i < count; ++i) {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = dest;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = i;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = uploadKeepAlive.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = layouts[i];
        m_commandList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    return true;
}

bool DX12HdriBaker::UploadEquirect(
    const float* pixels, uint32_t width, uint32_t height,
    Resource& out, Resource& uploadKeepAlive)
{
    // 正距円筒画像を GPU のテクスチャへアップロードして、シェーダーが読める状態にする。
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = EQUIRECT_FORMAT;
    desc.SampleDesc.Count = 1;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    if (FAILED(m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&out)))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: failed to create equirect texture (%ux%u)", width, height);
        return false;
    }
    SetObjectName(out.Get(), "HDRI Bake Equirect Source");
    D3D12_SUBRESOURCE_DATA data{};
    data.pData = pixels;
    // RGBA float
    // 1 行のバイト数 = 幅 × 4 チャンネル (RGBA) × float のサイズ。
    data.RowPitch = static_cast<LONG_PTR>(width) * 4 * sizeof(float);
    data.SlicePitch = data.RowPitch * height;
    if (!RecordUpload(out.Get(), &data, 1, uploadKeepAlive)) {
        return false;
    }
    Transition(out.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return true;
}

void DX12HdriBaker::Transition(
    ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    // リソースバリア (状態の切り替え) を 1 つ記録する。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    m_commandList->ResourceBarrier(1, &barrier);
}

void DX12HdriBaker::Dispatch(
    ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb,
    uint32_t srvIndex, uint32_t uavIndex, uint32_t size)
{
    // コンピュートシェーダーを 1 回実行する命令を記録する。
    // PSO・定数・入力と出力の添字を設定して、size×size の領域を 8×8 のグループで処理する。
    m_commandList->SetPipelineState(pso);
    if (cb) {
        m_commandList->SetComputeRootConstantBufferView(cb::IBL_FACE, cb);
    }
    // IBL の CS は SRV を t0 (pixel[0])、UAV を u0 (uav[0]) で宣言している。
    // 添字は «このベイカーが束縛している自前ヒープ» 内の位置。
    BindlessIndicesConstants indices;
    indices.Reset();
    indices.pixel[srv::IBL_SOURCE] = srvIndex;
    indices.uav[uav::IBL_FACE]   = uavIndex;
    const auto indexBlock = PushConstants(&indices, sizeof(indices));
    if (indexBlock) {
        m_commandList->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, indexBlock);
    }
    // シェーダーの 1 グループは 8×8 スレッド。size を 8 で切り上げて割った数のグループが要る。
    const uint32_t groups = (size + 7u) / 8u;
    m_commandList->Dispatch(groups, groups, 1);
}

bool DX12HdriBaker::SaveDds(ID3D12Resource* resource, bool isCubeMap, const std::string& absPath)
{
    // GPU のテクスチャを CPU へ読み戻して DDS ファイルへ保存する。
    // 直前の Dispatch 出力先。ExecuteAndWait 済みでアイドルかつ UAV 状態のまま読み戻す。
    DirectX::ScratchImage image;
    if (FAILED(DirectX::CaptureTexture(
            m_queue.Get(), resource, isCubeMap, image,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: CaptureTexture failed [%s]", absPath.c_str());
        return false;
    }
    if (FAILED(DirectX::SaveToDDSFile(
            image.GetImages(), image.GetImageCount(), image.GetMetadata(),
            DirectX::DDS_FLAGS_NONE, util::StringUtils::ToWide(absPath).c_str()))) {
        FBZZ_LOG_ERROR("DX12HdriBaker: SaveToDDSFile failed [%s]", absPath.c_str());
        return false;
    }
    return true;
}

std::vector<uint8_t> DX12HdriBaker::LoadBinary(const std::string& path)
{
    // ファイルの中身をバイト列としてすべて読み込む。開けなければ空を返す。
    std::ifstream file(util::StringUtils::ToWide(path), std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return {};
    }
    const auto size = static_cast<size_t>(file.tellg());
    file.seekg(0);
    std::vector<uint8_t> bytes(size);
    file.read(static_cast<char*>(static_cast<void*>(bytes.data())), static_cast<std::streamsize>(size));
    return bytes;
}

} // namespace fbzz::renderer
