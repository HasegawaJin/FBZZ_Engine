/// @file    DX12IblBaker.cpp
/// @brief   TextureCube SRVから面×mip UAVへIBL Computeを記録する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12IblBaker.hpp"

#include "../DX12Context.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../Pipeline/DX12PsoCache.hpp"
#include "../Resources/DX12RenderTarget.hpp"
#include "../Pipeline/DX12Shader.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include "../Resources/DX12Texture.hpp"
#include "../Commands/DX12UploadArena.hpp"
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Core/Logger/Logger.hpp>
#include <array>
#include <algorithm>
#include <cstring>
#include <vector>
#include <string>
#include <wrl/client.h>

namespace fbzz::renderer {

struct DX12IblBaker::CubeOutput {
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;  ///< 出力キューブマップの資源。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;  ///< 出力キューブマップの面ごとの記述子ヒープ。
    uint32_t size = 0;  ///< キューブ 1 面の解像度 [px]。
    uint32_t mipCount = 0;  ///< mip 数。
    uint32_t increment = 0;  ///< 記述子 1 個あたりのバイト数。
};

namespace {
/// コンピュートシェーダーへ渡す定数 (拡散光の畳み込み用)。定数バッファの要素は 16 バイト境界に揃える必要があるので alignas(16) を付ける。
/// face はキューブの面番号 (0〜5)、size は 1 面の解像度、phiSteps / thetaSteps は半球を積分する分割数。
struct alignas(16) FaceConstants {
    uint32_t face;
    uint32_t size;
    uint32_t phiSteps;
    uint32_t thetaSteps;
};
/// コンピュートシェーダーへ渡す定数 (鏡面反射用のプリフィルター用)。roughness は粗さ (0〜1)、sampleCount は重点サンプリングの標本数、
/// envMipCount は元の環境マップのミップ数。padding は全体の大きさを 16 バイトの倍数にするための詰め物。
struct alignas(16) PrefilterConstants {
    uint32_t face;
    uint32_t size;
    float roughness;
    uint32_t sampleCount;
    uint32_t envMipCount;
    uint32_t padding[3];
};
}

DX12IblBaker::DX12IblBaker(DX12Context* context, DX12StateTracker* tracker,
                           DX12PsoCache* psoCache, DX12UploadArena* uploadArena)
    : m_context(context), m_tracker(tracker), m_psoCache(psoCache), m_uploadArena(uploadArena) {}

/// @note 失敗したら unique_ptr を手放す。持ったままにすると次回の !m_xxxShader が false になり、
/// @note 初期化されていないシェーダーで true を返してしまう。そうなると IBL が静かに焼かれなく
/// @note なり、環境光を失った暗い画のままプロセスを再起動するまで回復しない。
bool DX12IblBaker::EnsureShaders()
{
    // IBL の計算に使う 2 本のコンピュートシェーダー (拡散光・鏡面反射) を、まだ読み込んでいなければ読み込む。
    // どちらか失敗したら false を返し、失敗の報告は同じ原因で何度も出ないよう 1 回だけにする。
    // ベイカーに必要な道具 (実行コンテキスト・バリアの追跡表・PSO キャッシュ・アップロードアリーナ) を借りて保持する。所有はしない。
    // 1 本のシェーダーを読み込むラムダ。読み込み済みなら何もしない。
    const auto ensure = [this](std::unique_ptr<DX12Shader>& shader, const char* assetPath) {
        if (shader) {
            return true;
        }
        // アセットの相対パスを、実際のファイルの場所へ解決する。
        const std::string resolved = ResolveAssetPath(assetPath);
        auto created = std::make_unique<DX12Shader>();
        if (!created->Init(resolved)) {
            if (!m_shaderFailureReported) {
                FBZZ_LOG_ERROR("DX12IblBaker: failed to load compute shader [%s] (resolved to: %s)",
                               assetPath, resolved.c_str());
                m_shaderFailureReported = true;
            }
            return false;
        }
        shader = std::move(created);
        return true;
    };

    if (!ensure(m_irradianceShader, "Assets/Shaders/IBL/IrradianceConvolution.cs.hlsl")
        || !ensure(m_prefilterShader, "Assets/Shaders/IBL/PrefilteredEnvMap.cs.hlsl")) {
        return false;
    }
    // 揃ったら次の失敗をまた報告できるようにする。
    m_shaderFailureReported = false;
    return true;
}

bool DX12IblBaker::CreateOutput(std::string_view name, uint32_t size, uint32_t mipCount, CubeOutput& output)
{
    // IBL の出力先のキューブマップ (6 面 × ミップ) を GPU 専用メモリに作り、面とミップごとの UAV を用意する。
    // UAV (順不同アクセスビュー) は、コンピュートシェーダーがテクスチャへ書き込むためのビュー。
    output.size = size;
    output.mipCount = mipCount;
    ID3D12Device* device = m_context->GetDevice();
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size;
    desc.Height = size;
    // キューブマップは 2D テクスチャが 6 枚の配列 (+X, -X, +Y, -Y, +Z, -Z の各面)。
    desc.DepthOrArraySize = 6;
    desc.MipLevels = static_cast<UINT16>(mipCount);
    // 16 ビット浮動小数の RGBA。HDR (1 を超える明るさ) の環境光を保持でき、32 ビットより容量と帯域が半分で済む。
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    // コンピュートシェーダーが書き込めるように UAV を許可する。
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output.resource)))) {
        return false;
    }
    SetObjectName(output.resource.Get(), name);
    // 面×ミップごとの UAV を並べるための、CPU 側だけで使うディスクリプターヒープ (6 × ミップ数 個分)。
    // シェーダーからは直接見えない。使う直前に bindless ヒープへ発行 (コピー) して使う。
    D3D12_DESCRIPTOR_HEAP_DESC descriptors{};
    descriptors.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    descriptors.NumDescriptors = 6 * mipCount;
    if (FAILED(device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&output.descriptors)))) {
        return false;
    }
    SetPartObjectName(output.descriptors.Get(), name, "Descriptors");
    output.increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    // 面とミップの組ごとに UAV を 1 つ作る。ビューは「配列スライス 1 枚 (= 1 面) の、指定のミップ」を指す。
    for (uint32_t mip = 0; mip < mipCount; ++mip) {
        for (uint32_t face = 0; face < 6; ++face) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = desc.Format;
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            uav.Texture2DArray.MipSlice = mip;
            uav.Texture2DArray.FirstArraySlice = face;
            uav.Texture2DArray.ArraySize = 1;
            auto handle = output.descriptors->GetCPUDescriptorHandleForHeapStart();
            handle.ptr += static_cast<SIZE_T>(mip * 6 + face) * output.increment;
            device->CreateUnorderedAccessView(output.resource.Get(), nullptr, &uav, handle);
        }
    }
    // バリアの追跡表へ、この資源の現在の状態 (UAV) を登録する。
    m_tracker->Register(output.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

bool DX12IblBaker::DispatchIrradiance(DX12RenderTarget& environment, CubeOutput& output)
{
    // 拡散光 (イラディアンス) マップを作る。
    // 環境マップの全方向の光を、各面の各ピクセルの法線方向ごとに半球で積分 (平均) して、ぼかした環境光にする。
    // 6 面それぞれについて、コンピュートシェーダーを実行する。
    // 拡散光用のコンピュート PSO を取得する。
    ID3D12PipelineState* pso = m_psoCache->GetOrCreateCompute(*m_irradianceShader);
    if (!pso) {
        return false;
    }
    ID3D12GraphicsCommandList* commands = m_context->GetFrameSync().GetCommandList();
    // 共有コマンドリストへ compute のルートシグネチャ・PSO を設定するため、
    // DX12Renderer::Submit 側の状態キャッシュを無効化させる。
    // この設定は共有コマンドリストを直接書き換える。描画側が覚えている設定が食い違わないよう、描画側の状態キャッシュを無効化する。
    m_context->GetFrameSync().MarkPipelineStateDirty();
    // コンピュート用ルートシグネチャ (シェーダーへ渡す引数の表) と PSO を設定し、bindless のヒープを束縛する。
    commands->SetComputeRootSignature(m_psoCache->GetComputeRootSignature());
    commands->SetPipelineState(pso);
    ID3D12DescriptorHeap* heaps[] = {m_context->GetDescriptors().GetResourceSrvHeap()};
    commands->SetDescriptorHeaps(1, heaps);
    // 元の環境マップを、コンピュートシェーダーが読める状態へ切り替える。
    m_tracker->Transition(commands, environment.GetCubeResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (uint32_t face = 0; face < 6; ++face) {
        // 面番号・出力サイズ・半球の積分の分割数 (φ 方向 64、θ 方向 16) を定数にまとめる。
        const FaceConstants constants{face, output.size, 64, 16};
        // 定数をアップロードアリーナへ書き、ルート CBV としてシェーダーへ渡す。
        const auto cb = m_uploadArena->Allocate(sizeof(constants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        if (!cb) {
            return false;
        }
        std::memcpy(cb.cpu, &constants, sizeof(constants));
        commands->SetComputeRootConstantBufferView(cb::IBL_FACE, cb.gpu);
        // bindless: 面ごとの UAV は «リソース自身の添字» を持てない一時ビューなので、
        // その場で枠へ発行し、ベイク終了後にまとめて返す。
        // bindless: 面ごとの UAV は «リソース自身の添字» を持てない一時ビューなので、その場で枠へ発行し、ベイク終了後にまとめて返す。
        // 入力 (環境マップの SRV) と出力 (その面の UAV) の添字を、シェーダーへ渡す束にまとめる。
        BindlessIndicesConstants indices;
        indices.Reset();
        indices.pixel[srv::IBL_SOURCE] = PublishTransient(environment.GetCubeSrv());
        auto faceUav = output.descriptors->GetCPUDescriptorHandleForHeapStart();
        faceUav.ptr += static_cast<SIZE_T>(face) * output.increment;
        indices.uav[uav::IBL_FACE] = PublishTransient(faceUav);
        const auto indexBlock = m_uploadArena->Allocate(
            sizeof(indices), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        if (!indexBlock) {
            return false;
        }
        std::memcpy(indexBlock.cpu, &indices, sizeof(indices));
        commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, indexBlock.gpu);
        // PIX のキャプチャで面ごとの実行が見えるようにイベントを付ける。
        DX12ScopedPixEvent event(m_context->GetFrameSync(), commands,
            "IBL Irradiance face=" + std::to_string(face), 0xff65b891u);
        // Dispatch でシェーダーを実行する。1 スレッドグループは 8×8 ピクセルを担当するので、必要なグループ数は解像度を 8 で切り上げて割った数。
        commands->Dispatch((output.size + 7) / 8, (output.size + 7) / 8, 1);
    }
    return true;
}

bool DX12IblBaker::DispatchPrefilter(
    DX12RenderTarget& environment, CubeOutput& output, uint32_t sampleCount)
{
    // 鏡面反射用のプリフィルター環境マップを作る。
    // ミップ段ごとに粗さ (ざらつき) を変えて、環境光を GGX 分布で重点サンプリングしてぼかす。ミップが進むほど粗い反射になる。
    // 粗さはミップ番号を (ミップ数 - 1) で割った 0〜1 の値。
    // 鏡面反射用のコンピュート PSO を取得する。
    ID3D12PipelineState* pso = m_psoCache->GetOrCreateCompute(*m_prefilterShader);
    if (!pso) {
        return false;
    }
    ID3D12GraphicsCommandList* commands = m_context->GetFrameSync().GetCommandList();
    // 共有コマンドリストへ compute のルートシグネチャ・PSO を設定するため、
    // DX12Renderer::Submit 側の状態キャッシュを無効化させる。
    // 共有コマンドリストへ直接設定するので、描画側の状態キャッシュを無効化する。
    m_context->GetFrameSync().MarkPipelineStateDirty();
    commands->SetComputeRootSignature(m_psoCache->GetComputeRootSignature());
    commands->SetPipelineState(pso);
    for (uint32_t mip = 0; mip < output.mipCount; ++mip) {
        // このミップの 1 面の解像度。1 段下がるごとに半分で、最小は 1。
        const uint32_t mipSize = (std::max)(1u, output.size >> mip);
        const float roughness = output.mipCount > 1
            ? static_cast<float>(mip) / static_cast<float>(output.mipCount - 1) : 0.0f;
        for (uint32_t face = 0; face < 6; ++face) {
            // 面・解像度・粗さ・標本数を定数にまとめる。envMipCount は 1 を渡している。
            const PrefilterConstants constants{face, mipSize, roughness, sampleCount, 1, {0, 0, 0}};
            const auto cb = m_uploadArena->Allocate(sizeof(constants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
            if (!cb) {
                return false;
            }
            std::memcpy(cb.cpu, &constants, sizeof(constants));
            commands->SetComputeRootConstantBufferView(cb::IBL_PREFILTER, cb.gpu);
            BindlessIndicesConstants indices;
            indices.Reset();
            indices.pixel[srv::IBL_SOURCE] = PublishTransient(environment.GetCubeSrv());
            auto faceUav = output.descriptors->GetCPUDescriptorHandleForHeapStart();
            faceUav.ptr += static_cast<SIZE_T>(mip * 6 + face) * output.increment;
            indices.uav[uav::IBL_FACE] = PublishTransient(faceUav);
            const auto indexBlock = m_uploadArena->Allocate(
                sizeof(indices), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
            if (!indexBlock) {
                return false;
            }
            std::memcpy(indexBlock.cpu, &indices, sizeof(indices));
            commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, indexBlock.gpu);
            // PIX のキャプチャで面・ミップごとの実行が見えるようにイベントを付ける。
            DX12ScopedPixEvent event(m_context->GetFrameSync(), commands,
                "IBL Prefilter face=" + std::to_string(face) + " mip=" + std::to_string(mip),
                0xff65b891u);
            // このミップ・この面の全ピクセルを、8×8 のグループ単位で処理する。
            commands->Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 1);
        }
    }
    return true;
}

uint32_t DX12IblBaker::PublishTransient(D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    // 一時ビューのディスクリプターを bindless ヒープの空き枠へコピーして添字を得る。後でまとめて返すために添字を覚えておく。
    const uint32_t slot = m_context->GetDescriptors().PublishBindlessDescriptor(source);
    if (slot != DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        m_transientBindless.push_back(slot);
    }
    return slot;
}

void DX12IblBaker::ReleaseTransients()
{
    // ベイク用に一時的に借りた bindless 枠を返却する。
    // FreeBindlessSlot はフェンス通過まで再利用させないので、記録済みの Dispatch が
    // まだこの添字を読んでいても安全。
    for (const uint32_t slot : m_transientBindless) {
        m_context->GetDescriptors().FreeBindlessSlot(slot);
    }
    m_transientBindless.clear();
}
bool DX12IblBaker::Convolve(
    DX12RenderTarget& environment, const SkyLightBakeParams& params,
    std::unique_ptr<DX12Texture>& irradiance, std::unique_ptr<DX12Texture>& prefilter)
{
    const uint32_t irradianceSize = params.irradianceSize;
    const uint32_t prefilterSize = params.prefilterSize;
    const uint32_t prefilterMips = params.prefilterMips;
    const uint32_t sampleCount = params.sampleCount;
    // 空のキューブマップから、環境ライティング用の 2 枚のキューブマップを焼く (ベイクする)。
    // (1) 拡散光用のイラディアンスマップ (2) 鏡面反射用のプリフィルターマップ (ミップごとに粗さが違う)。
    // フレームの記録中に呼ぶ必要があり、結果は描画で使える状態の DX12Texture として返る。
    // 3 つの要因を 1 行にまとめると、IBL が焼かれない理由が画面からも Console からも
    // 分からなくなる。環境光が丸ごと落ちる経路なので、どれで抜けたかは残す。
    // コマンドを記録できるフレームの中でなければ、コンピュートの命令を積めない。
    if (!m_context->GetFrameSync().IsFrameOpen()) {
        FBZZ_LOG_WARN("DX12IblBaker: called outside a frame; cannot bake IBL");
        return false;
    }
    // 入力はキューブマップである必要がある。
    if (!environment.IsCubemap()) {
        FBZZ_LOG_WARN("DX12IblBaker: environment render target is not a cubemap");
        return false;
    }
    if (!EnsureShaders()) {
        return false;
    }

    // スコープガードにする理由: 以降の失敗経路が 3 つあり、どれかで返し忘れると
    // ベイクを繰り返すたびに bindless 枠が減り続ける (最後は枯渇して IBL が焼けなくなる)。
    // 関数を出るときに一時枠を必ず返すための小さな後始末用の構造体。
    struct TransientGuard {
        DX12IblBaker* baker;  ///< 一時資源を片付ける対象のベイカー。
        ~TransientGuard() { baker->ReleaseTransients(); }
    } transientGuard{this};

    // 出力先を 2 つ作り、2 つの計算を実行する。どれかが失敗したら、作った資源を追跡から外し、GPU が使い終わるまで解放を遅らせて終了する。
    CubeOutput irradianceOutput;
    CubeOutput prefilterOutput;
    if (!CreateOutput("Sky Irradiance Cube", irradianceSize, 1, irradianceOutput)
        || !CreateOutput("Sky Prefilter Cube", prefilterSize, prefilterMips, prefilterOutput)
        || !DispatchIrradiance(environment, irradianceOutput)
        || !DispatchPrefilter(environment, prefilterOutput, sampleCount)) {
        m_tracker->Remove(irradianceOutput.resource.Get());
        m_tracker->Remove(prefilterOutput.resource.Get());
        m_context->GetFrameSync().DeferRelease(irradianceOutput.resource);
        m_context->GetFrameSync().DeferRelease(prefilterOutput.resource);
        return false;
    }
    // UAV バリア。コンピュートが書いた結果が、次に読まれる前にすべて書き終わっていることを GPU に保証させる。
    D3D12_RESOURCE_BARRIER barriers[2]{};
    for (uint32_t index = 0; index < 2; ++index) {
        barriers[index].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    }
    barriers[0].UAV.pResource = irradianceOutput.resource.Get();
    barriers[1].UAV.pResource = prefilterOutput.resource.Get();
    m_context->GetFrameSync().GetCommandList()->ResourceBarrier(2, barriers);
    // 焼いた 2 枚を、ピクセルシェーダーで読む状態へ切り替える。以降は通常のテクスチャとして使える。
    m_tracker->Transition(m_context->GetFrameSync().GetCommandList(), irradianceOutput.resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m_tracker->Transition(m_context->GetFrameSync().GetCommandList(), prefilterOutput.resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // 出力資源を、サンプリングできるキューブテクスチャとして包む。
    irradiance = std::make_unique<DX12Texture>();
    prefilter = std::make_unique<DX12Texture>();
    if (!irradiance->InitCubeFromResource(m_context, irradianceOutput.resource.Get(),
                                          DXGI_FORMAT_R16G16B16A16_FLOAT, irradianceSize, 1)
        || !prefilter->InitCubeFromResource(m_context, prefilterOutput.resource.Get(),
                                            DXGI_FORMAT_R16G16B16A16_FLOAT, prefilterSize, prefilterMips))
    {
        m_tracker->Remove(irradianceOutput.resource.Get());
        m_tracker->Remove(prefilterOutput.resource.Get());
        m_context->GetFrameSync().DeferRelease(irradianceOutput.resource);
        m_context->GetFrameSync().DeferRelease(prefilterOutput.resource);
        return false;
    }
    // テクスチャ側にも、バリア追跡のための現在の状態を登録する。
    irradiance->RegisterState(m_tracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    prefilter->RegisterState(m_tracker, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return true;
}

} // namespace fbzz::renderer
