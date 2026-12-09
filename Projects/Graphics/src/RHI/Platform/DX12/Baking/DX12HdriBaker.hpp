/// @file    DX12HdriBaker.hpp
/// @brief   IIblBaker の DirectX 12 実装 — Editor 専用の HDRI (.hdr / .exr) → DDS ベイカー。
/// @author  Hasegawa Jin
/// @date    2026-07-15
/// @note 役割の切り分け:
/// @note - DX12HdriBaker (このファイル): Editor から呼ばれ、equirect float ピクセルを
/// @note 4 枚の DDS (env / irradiance / prefilter / brdf) + .ibl 記述子へ焼き出す。
/// @note DX11IblBaker::Bake() の DX12 版。IRenderer::CreateIblBaker() が生成する。
/// @note - DX12IblBaker (別ファイル): BakeSkyLight() の実行時畳み込み経路 (空連動 IBL)。
/// @note こちらは開いているフレームのコマンドリストへ記録する GPU 常駐テクスチャ生成。
/// @note 設計上の注意 (DX11IblBaker との差分):
/// @note - DX11 は即時コンテキストで完結するが、DX12 は「記録 → submit → フェンス待ち」が必要。
/// @note そのため本クラスは **フレームサイクルから独立した自前のコマンドリスト・フェンス**を持ち、
/// @note 各フェーズを同期実行する (DX11 の即時実行と同じ意味論を再現。一度きりの Editor 操作なので
/// @note GPU 完全待機のストールは許容する)。
/// @note - DX12 には ID3D11DeviceContext::GenerateMips が無い。env cubemap の mip 連鎖は
/// @note GPU で mip0 を焼いた後、DirectXTex (CPU) で生成し直して GPU へ再アップロードする。
/// @note これにより prefilter の PDF ベース LOD 参照 (firefly 低減) が DX11 と一致する。
/// @note - Compute の Root Signature / static sampler / 定数スロット契約 (b0 / t0 / u0) は
/// @note DX12PsoCache の汎用 Compute Root Signature をそのまま共有する。
/// @note 依存方向: 上位レイヤーからは IIblBaker* としてのみ触れられる (DX12 型は漏らさない)。
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/IIblBaker.hpp>
/// @note INVALID_BINDLESS_INDEX 用。
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer {

class DX12HdriBaker final : public IIblBaker {
public:
    FBZZ_GRAPHICS_API DX12HdriBaker(ID3D12Device* device, ID3D12RootSignature* rootSignature);
    FBZZ_GRAPHICS_API ~DX12HdriBaker() override;

    /// @note HDRI → DDS × 4 + .ibl。失敗時は false (例外は投げない)。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Bake(
        const IblBakeInput& input,
        const std::string&  outputDir,
        const std::string&  baseName,
        IblBakeOutput&      output) override;

private:
    using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;

    /// @note shader-visible ヒープから 1 スロット確保して CPU/GPU ハンドルと添字を返す。
    struct Descriptor {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu{};  ///< CPU 側のディスクリプタハンドル。
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};  ///< GPU 側のディスクリプタハンドル。
        /// @note 自前ヒープ内の添字。
        /// @note これがそのまま bindless の添字になる理由: ResourceDescriptorHeap[] は
        /// @note       «そのとき束縛されているヒープ» を引く。このベイカーは自分のヒープを
        /// @note       SetDescriptorHeaps しているので、共有ヒープの永続レンジへ複製する必要がない。
        uint32_t index = INVALID_BINDLESS_INDEX;
    };

    /// @note 一度だけ構築する device レベルのリソース (キュー・アロケーター・フェンス・ヒープ・CB アップロード)。
    FBZZ_GRAPHICS_API bool EnsureCommon();
    /// @note input.compiledShadersDir が変わった場合のみ 4 つの Compute PSO を再ロードする。
    FBZZ_GRAPHICS_API bool EnsurePipelines(const std::string& compiledShadersDir);
    FBZZ_GRAPHICS_API Microsoft::WRL::ComPtr<ID3D12PipelineState> LoadComputePso(const std::string& csoPath);

    /// @note フェーズ境界。BeginRecording でアロケーターとリング (ヒープ / CB) をリセットし、
    /// @note ExecuteAndWait で submit → フェンス完全待機する。
    FBZZ_GRAPHICS_API bool BeginRecording();
    FBZZ_GRAPHICS_API bool ExecuteAndWait();

    /// @note shader-visible CBV/SRV/UAV ヒープからの線形割当。
    FBZZ_GRAPHICS_API Descriptor AllocateDescriptor();
    /// @note CB アップロードリングへ 256B アライン格納し、root CBV 用の GPU VA を返す (0 なら失敗)。
    FBZZ_GRAPHICS_API D3D12_GPU_VIRTUAL_ADDRESS PushConstants(const void* data, size_t size);

    /// @note GPU リソース生成 (すべて committed / DEFAULT ヒープ)。
    FBZZ_GRAPHICS_API Resource CreateCubemap(uint32_t size, uint32_t mipCount);   ///< R16G16B16A16F, 6 面, UAV 可, 初期状態 UAV
    FBZZ_GRAPHICS_API Resource CreateLut(uint32_t size);                          ///< R16G16B16A16F, 2D, UAV 可, 初期状態 UAV

    /// @note ビュー作成 (割当済みスロットの CPU ハンドルへ) して table バインド用 GPU ハンドルを返す。
    FBZZ_GRAPHICS_API uint32_t CreateEquirectSrv(ID3D12Resource* equirect);
    FBZZ_GRAPHICS_API uint32_t CreateCubeSrv(ID3D12Resource* cube, uint32_t mipCount);
    FBZZ_GRAPHICS_API uint32_t CreateFaceUav(ID3D12Resource* cube, uint32_t face, uint32_t mip);
    FBZZ_GRAPHICS_API uint32_t CreateLutUav(ID3D12Resource* lut);

    /// @note subresources を一時 upload バッファ経由で dest へコピー記録する (footprint / row-pitch 対応)。
    /// @note uploadKeepAlive は GPU 完了 (ExecuteAndWait) まで生存させる必要がある。
    FBZZ_GRAPHICS_API bool RecordUpload(ID3D12Resource* dest, const D3D12_SUBRESOURCE_DATA* subs,
                      uint32_t count, Resource& uploadKeepAlive);
    /// @note equirect float* を R32G32B32A32F の 2D テクスチャへアップロードし NON_PIXEL_SHADER_RESOURCE へ遷移。
    FBZZ_GRAPHICS_API bool UploadEquirect(const float* pixels, uint32_t width, uint32_t height,
                        Resource& out, Resource& uploadKeepAlive);

    FBZZ_GRAPHICS_API void Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after);
    /// @brief CS を 1 回記録する。
    /// @param[in] srvIndex SRV の bindless 添字 (t0 相当)。SRV を読まない CS は INVALID_BINDLESS_INDEX。
    /// @param[in] uavIndex UAV の bindless 添字 (u0 相当)。
    /// @note 添字は «このベイカーが束縛している自前ヒープ» 内の位置。
    /// @note       ResourceDescriptorHeap[] は束縛中のヒープを引くので、共有ヒープへ複製する必要がない。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API void Dispatch(ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb,
                  uint32_t srvIndex, uint32_t uavIndex, uint32_t size);

    /// @note GPU テクスチャを CaptureTexture (DirectXTex DX12) で読み戻して DDS 保存する。
    FBZZ_GRAPHICS_API bool SaveDds(ID3D12Resource* resource, bool isCubeMap, const std::string& absPath);

    FBZZ_GRAPHICS_API static std::vector<uint8_t> LoadBinary(const std::string& path);

    /// @brief キューブの 1 面 (と 1 ミップ) へ書くコンピュートシェーダー 1 回ぶんの指定。
    struct FaceJob {
        ID3D12PipelineState* pso = nullptr;  ///< 実行するコンピュート PSO。
        uint32_t srv = INVALID_BINDLESS_INDEX;  ///< 入力 SRV の bindless 添字。
        ID3D12Resource* target = nullptr;  ///< 書き込み先のキューブマップ。
        uint32_t face = 0;  ///< 書き込む面 (0〜5)。
        uint32_t mip = 0;  ///< 書き込むミップ。
        uint32_t size = 0;  ///< 出力の 1 辺の画素数 (ディスパッチ範囲)。
    };

    /// @brief 定数を積み、面の UAV を作って、コンピュートを 1 回記録する。定数・UAV・SRV のどれかが無効なら false。
    bool DispatchFace(const FaceJob& job, const void* constants, size_t constantsSize);
    /// @brief 正距円筒画像をキューブマップの mip 0 へ変換し、GPU の完了まで待つ。失敗時は空のリソース。
    Resource RenderEnvMip0(const IblBakeInput& input);
    /// @brief mip 付きの環境キューブを GPU へ上げ、拡散光・鏡面プリフィルター・BRDF LUT を計算して、完了まで待つ。
    bool ConvolveEnvironment(const IblBakeInput& input, const std::vector<D3D12_SUBRESOURCE_DATA>& envSubresources,
        uint32_t envMipCount, Resource& irradianceCube, Resource& prefilterCube, Resource& brdfLut);

    Microsoft::WRL::ComPtr<ID3D12Device> m_device;  ///< 所有する D3D12 デバイスへの参照。
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;  ///< ベイク用のルートシグネチャ (呼び出し側から受け取る)。
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_queue;  ///< ベイクのコマンドを実行するキュー。

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    m_allocator;  ///< ベイク用のコマンドアロケーター。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_commandList;  ///< ベイク用のコマンドリスト。
    Microsoft::WRL::ComPtr<ID3D12Fence>               m_fence;  ///< ベイクの完了待ちに使うフェンス。
    uint64_t m_fenceValue = 0;  ///< 次に待つフェンス値。

    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_descriptorHeap;  ///< ベイク用のシェーダー可視ディスクリプタヒープ。
    uint32_t m_descriptorIncrement = 0;  ///< ディスクリプタ 1 個あたりのバイト数。
    uint32_t m_descriptorOffset    = 0;  ///< ヒープ内で次に確保する枠の添字。

    Microsoft::WRL::ComPtr<ID3D12Resource> m_constantUpload;  ///< 定数バッファ用のアップロード資源。
    uint8_t* m_constantMapped = nullptr;  ///< m_constantUpload を CPU からマップしたアドレス。
    size_t   m_constantOffset = 0;  ///< アップロード資源内で次に書き込むバイト位置。

    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoEquirect;  ///< 正距円筒図からキューブマップへの変換用 PSO。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoIrradiance;  ///< 放射照度の畳み込み用 PSO。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoPrefilter;  ///< 鏡面プリフィルター用 PSO。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoBrdf;  ///< BRDF LUT 生成用 PSO。
    std::string m_loadedCompiledDir;  ///< コンパイル済みシェーダーを読み込んだディレクトリ。
};

} // namespace fbzz::renderer
