/// @file    DX12Texture.hpp
/// @brief   Default Heap テクスチャと永続CPU SRVを保持する DirectX 12 実装。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include "../DX12UploadQueue.hpp"
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/ITextureFactory.hpp>
#include <d3d12.h>
#include <wrl/client.h>
#include <string>

namespace fbzz::renderer {

class DX12Context;
class DX12StateTracker;
class IRenderer;

/// @brief 動的テクスチャの更新する矩形 (左上の x, y と大きさ、画素単位)。
struct DX12TextureRegion {
    uint32_t x = 0; ///< 矩形の左上の x。
    uint32_t y = 0; ///< 矩形の左上の y。
    uint32_t width = 0; ///< 矩形の幅。
    uint32_t height = 0; ///< 矩形の高さ。
};

/// @brief 矩形の転送元になる Upload バッファと、コピー用のメモリ配置。
struct DX12TextureRegionUpload {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{}; ///< Upload バッファ内の画素の配置 (行の間隔など)。
    Microsoft::WRL::ComPtr<ID3D12Resource> upload; ///< 転送元の Upload バッファ。
};

/// @brief 転送の投入だけを残した 2D テクスチャ。DX12Texture::Stage が作り、InitFromStaged が受け取る。
class DX12StagedTexture final : public IStagedTexture {
public:
    DX12UploadQueue::StagedTexture upload; ///< 投入を待つ転送。
    uint32_t width = 0; ///< 0 段目の幅 [px]。
    uint32_t height = 0; ///< 0 段目の高さ [px]。
    uint32_t mipLevels = 0; ///< ミップの段数。
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; ///< GPU のテクスチャの形式。
};

class DX12Texture final : public ITexture {
public:
    FBZZ_GRAPHICS_API ~DX12Texture() override;
    FBZZ_GRAPHICS_API bool Init(DX12Context* context, const std::string& path);
    FBZZ_GRAPHICS_API bool InitFromData(DX12Context* context, const uint8_t* rgba, uint32_t width, uint32_t height);
    /// @note CPU で焼いたミップ連鎖 (RGBA8 か BC7) をそのまま全段転送する。
    /// @param[in] mips 0 段目から順。隙間なく詰めた画素で、全段が同じ形式。
    FBZZ_GRAPHICS_API bool InitFromDataMips(DX12Context* context, const TextureMipData* mips, uint32_t mipCount);
    /// @brief InitFromDataMips の待たない版。転送を graphics queue へ投入して戻る。
    /// @param[out] outUploadFence 転送完了で通過するフェンス値。
    /// @note 同じキューの後続コマンドは転送の後に実行されるので、状態は生成直後から PIXEL_SHADER_RESOURCE として扱える。
    FBZZ_GRAPHICS_API bool InitFromDataMipsAsync(DX12Context* context, const TextureMipData* mips, uint32_t mipCount,
                               uint64_t& outUploadFence);
    /// @brief InitFromDataMipsAsync のうち、確保と画素のコピーだけを先に済ませる。どのスレッドから呼んでもよい。
    /// @return 投入を待つ実体。失敗したら nullptr。
    FBZZ_GRAPHICS_API static std::unique_ptr<DX12StagedTexture> Stage(const DX12Context& context,
                                                                      const TextureMipData* mips, uint32_t mipCount);
    /// @brief 準備を終えた転送を投入して、テクスチャにする。
    /// @param[in,out] staged Stage が作った実体。転送を引き取る。
    /// @param[out] outUploadFence InitFromDataMipsAsync と同じ、転送完了の判定に使う値。
    FBZZ_GRAPHICS_API bool InitFromStaged(DX12Context* context, DX12StagedTexture& staged, uint64_t& outUploadFence);
    /// @note 3D テクスチャ (R8G8B8A8_UNORM)。ボリューメトリック雲ノイズ / 3D カラー LUT 用 (DX11 の Init3DFromData 相当)。
    /// @note 未実装だと 3D テクスチャが null になり、シェーダーの Texture3D スロットへ null Texture2D SRV が
    /// @note       バインドされて次元不一致の検証エラーになる。
    FBZZ_GRAPHICS_API bool InitFromData3D(DX12Context* context, const uint8_t* rgba,
                        uint32_t width, uint32_t height, uint32_t depth);
    FBZZ_GRAPHICS_API bool InitFromResource(DX12Context* context, ID3D12Resource* resource, DXGI_FORMAT srvFormat,
                          uint32_t width, uint32_t height);
    FBZZ_GRAPHICS_API bool InitCubeFromResource(DX12Context* context, ID3D12Resource* resource, DXGI_FORMAT srvFormat,
                              uint32_t size, uint32_t mipCount);
    FBZZ_GRAPHICS_API bool InitForCompute(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height);
    /// @brief InitForCompute のヒープへ置く版。作った直後は未活性 (最初に使う前に DX12StateTracker::ActivateAliased が要る)。
    /// @param[in] heap 置き先のヒープ。
    /// @param[in] offset ヒープ先頭からの位置 [byte]。QueryComputeAllocation の alignment の倍数。
    FBZZ_GRAPHICS_API bool InitForComputePlaced(DX12Context* context, DX12StateTracker* tracker, uint32_t width,
                                                uint32_t height, ID3D12Heap* heap, uint64_t offset);
    /// @brief GPU が書く 2D テクスチャをヒープへ置くのに要る大きさと位置の単位を、デバイスへ問い合わせる。
    /// @param[out] sizeBytes 要る大きさ [byte]。
    /// @param[out] alignment 置く位置の単位 [byte]。
    /// @return 形式が決まり問い合わせられたら true。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-getresourceallocationinfo ID3D12Device::GetResourceAllocationInfo
    FBZZ_GRAPHICS_API static bool QueryComputeAllocation(const DX12Context* context, uint32_t width, uint32_t height,
                                                         uint64_t& sizeBytes, uint64_t& alignment);
    /// @note RGBA16F の 3D テクスチャを SRV + UAV 両用で作る (フロクセルボリューム用)。
    FBZZ_GRAPHICS_API bool InitForCompute3D(DX12Context* context, DX12StateTracker* tracker,
                          uint32_t width, uint32_t height, uint32_t depth);
    /// @note CPU から矩形単位で書き換えられるテクスチャ (フォントの動的アトラス用)。
    /// @note DEFAULT ヒープに作る。描画スレッドで作るときは、ここで 0 にして PIXEL_SHADER_RESOURCE 状態で待機する。
    /// @note 描画スレッドの外では命令を記録できない。その場合は中身が不定のままなので、登録した後に ClearDynamicContents を呼ぶ。
    FBZZ_GRAPHICS_API bool InitDynamic(DX12Context* context, DX12StateTracker* tracker,
                     uint32_t width, uint32_t height, DynamicTextureFormat format);
    FBZZ_GRAPHICS_API void RegisterState(DX12StateTracker* tracker, D3D12_RESOURCE_STATES state);
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetDepth() const override { return m_depth; }
    /// @note 4x4 画素で 16 バイトの BC7 だけが 1。ほかは RGBA8 換算の概算値 4 を返す。
    uint32_t GetBytesPerTexel() const override { return m_format == DXGI_FORMAT_BC7_UNORM ? 1u : 4u; }
    uint64_t GetContentVersion() const override { return m_contentVersion; }
    bool IsRayMaterialTexture() const override { return m_contentVersion != 0 && !m_isDynamic
        && !m_isCube && m_depth == 1
        && (m_format == DXGI_FORMAT_R8G8B8A8_UNORM || m_format == DXGI_FORMAT_BC7_UNORM); }
    void AdoptContentVersion(uint64_t previousVersion) override {
        if (m_contentVersion) {
            m_contentVersion = previousVersion == UINT64_MAX ? 0 : previousVersion + 1;
        }
    }
    bool IsRayEnvironmentTexture() const override { return m_contentVersion != 0 && m_isCube
        && (m_format == DXGI_FORMAT_R16G16B16A16_FLOAT || m_format == DXGI_FORMAT_R32G32B32A32_FLOAT
            || m_format == DXGI_FORMAT_R11G11B10_FLOAT || m_format == DXGI_FORMAT_BC6H_UF16
            || m_format == DXGI_FORMAT_BC6H_SF16); }

    /// @brief 永続 bindless ディスクリプタの添字。初回呼び出しで確保して発行する。
    /// @return bindless 非対応、SRV 未生成、または枠が枯渇していれば INVALID_BINDLESS_INDEX。
    /// @note 遅延発行にしているのは、Init 経路が 8 本あり全てに発行を足すと «足し忘れたものだけ
    /// @note       黙って bindless から消える» 事故が起きるため。加えて、実際に bindless で参照された
    /// @note       テクスチャだけが枠を消費するので容量も節約できる。
    /// @note 書き込むのは «まだ誰も参照していない新しい枠» なので、GPU 実行中に
    /// @note       shader-visible ヒープへコピーしても競合しない。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API uint32_t GetBindlessIndex() const override;

    /// @brief UAV 側の永続 bindless 添字。
    /// @return UAV を持たないテクスチャ (InitForCompute* 以外) は INVALID_BINDLESS_INDEX。
    /// @note SRV と UAV はディスクリプタが別物なので枠も別に取る。
    FBZZ_GRAPHICS_API uint32_t GetBindlessUavIndex() const override;

    /// @brief 動的テクスチャの矩形を新しい画素で書き換える。
    /// @return 引数が正しく、転送を受け付けたら true。描画スレッドの外から呼んだときの転送の失敗は、ログで知らせる。
    /// @note 描画スレッドの外から呼ぶと、画素を写して命令列へ積み、転送を待たずに戻る。前後に記録した描画との順序は保たれる。
    /// @note 内容の版は受け付けた時点で進む。版を読むのも進めるのも、描画を記録するスレッドだけ。
    FBZZ_GRAPHICS_API bool UpdateRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      const void* pixels, uint32_t srcRowPitch) override;
    /// @note 描画スレッドの外から呼ぶと、命令列へ積んで戻る。既に 0 にした後は何もしない。
    FBZZ_GRAPHICS_API bool ClearDynamicContents() override;
    FBZZ_GRAPHICS_API void SetDebugName(std::string_view name) override;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetSrvCpu() const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetUavCpu() const;
    ID3D12Resource* GetResource() const { return m_resource.Get(); }
    FBZZ_GRAPHICS_API void TransitionForPixelRead(ID3D12GraphicsCommandList* commands);

private:
    /// @note ネイティブ形式、6 面、DDS の全 mip を保持する。同期アップロードは描画フェンスの完了まで転送用メモリを保持する。
    FBZZ_GRAPHICS_API bool InitDdsCube(DX12Context* context, const std::string& path);
    FBZZ_GRAPHICS_API bool CreateSrv(DX12Context* context, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM);
    /// @note 矩形ぶんのアップロードバッファを作って CopyTextureRegion する共通処理。
    /// @note currentState には呼び出し時点のリソース状態を渡す (生成直後は COPY_DEST、
    /// @note 通常運用時は PIXEL_SHADER_RESOURCE)。完了後は必ず PIXEL_SHADER_RESOURCE になる。
    FBZZ_GRAPHICS_API bool UploadRegionInternal(const DX12TextureRegion& region,
                              const void* pixels, uint32_t srcRowPitch,
                              D3D12_RESOURCE_STATES currentState);
    /// @brief 描画スレッドで、作ったばかりの動的テクスチャの全面へ 0 を送る。
    bool ClearOnRenderThread();
    /// @brief 矩形の画素を写し、描画スレッドの命令列へ転送を積む。
    /// @param[in,out] executor 命令を積む描画スレッドの窓口。
    /// @param[in] region 更新する矩形。テクスチャの中に収まっていること。
    /// @param[in] pixels 元の画素。戻った後は参照しない。
    /// @param[in] srcRowPitch 元の画素の行の間隔 (バイト)。
    /// @return 積めたら true。
    bool QueueRegionUpload(IRenderer& executor, const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch);
    /// @brief 描画スレッドで、矩形の画素を GPU へ送る。
    /// @param[in] region 更新する矩形。
    /// @param[in] pixels 元の画素。
    /// @param[in] srcRowPitch 元の画素の行の間隔 (バイト)。
    /// @return 送れたら true。
    bool UploadRegionOnRenderThread(const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch);
    /// @brief 矩形ぶんの Upload バッファを作り、画素を D3D12 の行の間隔へ詰め替えて書き込む。
    /// @param[in] region 更新する矩形。
    /// @param[in] pixels 元の画素。
    /// @param[in] srcRowPitch 元の画素の行の間隔 (バイト)。
    /// @param[out] result 作った Upload バッファと、コピー用のメモリ配置。
    /// @return 作成と書き込みに成功したら true。
    bool CreateRegionUpload(const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch, DX12TextureRegionUpload& result);
    /// @brief フレーム記録中のコマンドリストへ、矩形のコピーを記録する。
    /// @return コマンドリストが得られなければ false。
    bool RecordRegionCopyInFrame(const DX12TextureRegion& region, DX12TextureRegionUpload& upload);
    /// @brief この転送専用のコマンドリストを作り、矩形のコピーを描画キューへ送る。
    /// @param[in] currentState 呼び出し時点のリソース状態。
    /// @return 作成・送信に成功したら true。
    bool SubmitRegionCopyStandalone(const DX12TextureRegion& region, DX12TextureRegionUpload& upload, D3D12_RESOURCE_STATES currentState);
    /// @brief InitForCompute と InitForComputePlaced の共通部分。heap が nullptr なら通常の確保。
    bool InitComputeCommon(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                           ID3D12Heap* heap, uint64_t offset);
    Microsoft::WRL::ComPtr<ID3D12Resource> m_resource;  ///< GPU 側のテクスチャ資源。
    Microsoft::WRL::ComPtr<ID3D12Heap> m_heapRef;  ///< ヒープへ置いたときの置き先への参照。資源より先にヒープの実体が消えないよう、解放も同じフェンスまで遅らせる。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;  ///< SRV 用ディスクリプタヒープ。
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    uint32_t m_descriptorIncrement = 0;  ///< 記述子 1 個あたりのバイト数。
    bool m_hasUav = false;  ///< UAV を持つか。
    /// @note InitDynamic で作られたときだけ true。UpdateRegion はこれを見て可否を判断する。
    bool m_isDynamic = false;
    bool m_isCleared = false;  ///< 動的テクスチャの中身を 0 にしたか、その命令を積んだか。
    bool m_isCube = false;  ///< キューブマップか。
    bool m_wrapsResource = false;  ///< ほかの持ち主が作った資源を包んだだけか。真なら、資源の名前は持ち主が付ける。
    uint32_t m_bytesPerPixel = 0;  ///< 1 ピクセルのバイト数。
    DXGI_FORMAT m_format = DXGI_FORMAT_R8G8B8A8_UNORM;  ///< テクスチャのフォーマット。
    uint32_t m_width = 0;  ///< 幅 [px]。
    /// @note SRV が見せるミップ段数。ファイルから読んだ DDS だけが 1 を超える。
    uint32_t m_mipLevels = 1;
    uint32_t m_height = 0;  ///< 高さ [px]。
    /// @note 3D テクスチャの奥行き。2D では 1 のまま。
    uint32_t m_depth = 1;
    uint64_t m_contentVersion = 0;  ///< 内容を更新するたびに増えるバージョン。
    /// @note 下の 2 つの mutable は、bindless 添字を初回参照まで確保しない遅延初期化のキャッシュ。
    /// @note       確保後の添字は資源の寿命の間変わらないので、const の GetBindless*Index が返す値は呼び出しごとに変わらない。
    /// @note       描画スレッド専用 (スロットの確保元 DX12DescriptorHeaps がスレッド安全でないため)。
    mutable uint32_t m_bindlessIndex = INVALID_BINDLESS_INDEX; ///< 永続 bindless 枠 (SRV)。初回参照で確保する。
    mutable uint32_t m_bindlessUavIndex = INVALID_BINDLESS_INDEX;  ///< 永続 bindless 枠 (UAV)。初回参照で確保する。
};

} // namespace fbzz::renderer
