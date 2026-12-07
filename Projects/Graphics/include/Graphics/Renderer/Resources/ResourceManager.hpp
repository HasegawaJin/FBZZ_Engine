/// @file    ResourceManager.hpp
/// @brief   Renderer リソースの窓口: 登録簿 (ResourceRegistry) を継承し、寿命・診断の部品と、種類ごとの生成・読み込みを持つ。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note IRenderer の非公開生成 API を呼べる唯一の窓口。
/// @note 実体は ResourcePool が unique_ptr で単独所有し、上位システムは ResourceHandle だけを持つ。
/// @note ハンドルの解決・返却・更新 (Get / Release / Update) は ResourceRegistry、持ち主・世代・フレームは Lifetime()、
/// @note       生存資源の集計は Diagnostics() にある。ここには生成と読み込み (種類ごと) だけが残る。
#pragma once
#include <Graphics/Renderer/Resources/Textures/UploadStatus.hpp>
#include <Graphics/Api.hpp>
#include <Core/Memory/Diagnostics/AllocationInfo.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/IAccelerationStructure.hpp>
#include <Graphics/Renderer/Resources/ResourceDiagnostics.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceRegistry.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Shaders/ShaderCapabilities.hpp>
#include <Graphics/Renderer/Resources/ResourcePool.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <Graphics/Renderer/Geometry/MeshletGeometry.hpp>
/// @note DynamicTextureFormat を CreateDynamicTexture の引数に取るため、ITexture の前方宣言
/// @note       だけでは足りず実体が要る (ヘッダ自体は cstdint のみに依存する軽量なもの)。
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {

class IBuffer;
class IConstantBuffer;
class IPipelineState;
class IRenderTarget;
class IRenderer;
class IShader;
class IStructuredBuffer;
class ITexture;
struct Mesh;
class Material;
struct AccelerationStructureDesc;
namespace material_transfer_detail { class OwnedConstantBufferData; class MaterialTransferPayloadScope; }
namespace buffer_state_detail { class BufferStateReadScope; }
namespace prepared_skinning_detail { struct TicketFactory; }

class RenderResources;

/// @brief CPU 側の記録キューが処理された後に読み取るバッファ状態。資源へのポインターは保持しない。
struct BufferResourceState {
    size_t sizeBytes = 0; ///< ネイティブバッファのデータ容量 [byte]。
    uint32_t stride = 0; ///< ネイティブバッファでの頂点または要素間のバイト間隔。
    uint64_t contentVersion = 0; ///< 記録済みの GPU 書き込みも反映した内容版。
    uint32_t bindlessUavIndex = UINT32_MAX; ///< UAV の bindless 記述子添字。UINT32_MAX は UAV なし。
    bool live = false; ///< 照会時点でバッファのネイティブ実体が有効かどうか。
};

/// @brief ResourceManager を通る同期テクスチャ読み込みの累積時間と直近の対象。
struct SynchronousTextureLoadStats {
    uint64_t attempts = 0; ///< 同期読み込みの試行数。
    uint64_t successes = 0; ///< 同期読み込みで有効なテクスチャを得た回数。
    uint64_t failures = 0; ///< 有効なテクスチャを得られなかった試行数。
    double totalMilliseconds = 0.0; ///< 同期読み込みで呼び出し元を待たせた合計時間 [ms]。
    double lastMilliseconds = 0.0; ///< 最後の読み込み試行にかかった時間 [ms]。
    double maxMilliseconds = 0.0; ///< 1 回の読み込み試行にかかった最長時間 [ms]。
    std::string lastPath; ///< 最後の読み込み試行で指定されたテクスチャパス。
};

struct ConstantBufferUpdateEntry {
    ResourceHandle<ConstantBufferTag> handle; ///< 更新先となる非所有の定数バッファハンドル。
    size_t offset = 0; ///< ConstantBufferUpdateBatch::bytes 内の読み取り開始位置 [byte]。
    size_t size = 0; ///< 転送元から定数バッファの先頭へ書き込む容量 [byte]。
};

/// @note 描画スレッドのキューがバッチを所有している間は内容を変更しない。
struct ConstantBufferUpdateBatch {
    std::vector<uint8_t> bytes; ///< 複数の定数バッファ更新の転送元をまとめた所有領域。
    std::vector<ConstantBufferUpdateEntry> entries; ///< 更新先と bytes 内の読み取り区間を対応付ける一覧。
};

/// @brief Renderer リソースの組み立て役。登録簿を継承し、寿命と診断の部品を持つ。
/// @note `resources.Get(handle)` / `Release(handle)` / `Update(handle, ...)` は継承した ResourceRegistry の関数。
/// @note 寿命 (持ち主・Reset・CurrentEpoch・FrameStamp) は `Lifetime()`、診断 (一覧・バイト数・リーク見張り) は `Diagnostics()`。
/// @note 生成と読み込みは種類ごとに並べてある。種類ごとの窓口 (D15-RM の RM2) への移行はこの並びのまま移す。
class ResourceManager : public ResourceRegistry {
public:
    FBZZ_GRAPHICS_API explicit ResourceManager(IRenderer& renderer);
    FBZZ_GRAPHICS_API ~ResourceManager();

    /// @name 部品の窓口
    /// @{
    /// @brief 持ち主・Reset・世代・フレーム番号を扱う寿命の部品。
    [[nodiscard]] ResourceLifetime& Lifetime() { return m_lifetime; }
    [[nodiscard]] const ResourceLifetime& Lifetime() const { return m_lifetime; }
    /// @brief 生存資源の集計とリーク見張りを行う診断の部品。
    [[nodiscard]] ResourceDiagnostics& Diagnostics() { return m_diagnostics; }
    [[nodiscard]] const ResourceDiagnostics& Diagnostics() const { return m_diagnostics; }
    /// @note 描画状態は Manager ごとに独立し、Reset で GPU 実体とともに破棄する。
    FBZZ_GRAPHICS_API RenderResources& Rendering();
    FBZZ_GRAPHICS_API void ReleaseRenderView(uint32_t key);
    /// @}

    /// @note Application が初期化時に登録する唯一のインスタンス。
    /// @note System から ResourceManager& を受け取れない場面で使うフォールバック。
    FBZZ_GRAPHICS_API static ResourceManager* Active();

    /// @name シェーダー (RM2: ShaderLibrary へ移す)
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> LoadShader(std::string_view path);
    /// @return Manager が所有するマゼンタ材質。バックエンドが診断シェーダーを生成できなければ nullptr。
    /// @note 外部アセットを読まない。Reset 後も次回取得で再生成する。呼び手は内容を変更しない。
    FBZZ_GRAPHICS_API Material* GetErrorMaterial(bool skinned);
    /// @note 成功した shader load / reload と同じ版の能力を返す。失敗した reload は旧能力を保持する。
    [[nodiscard]] FBZZ_GRAPHICS_API ShaderCapabilities GetShaderCapabilities(ResourceHandle<ShaderTag> handle) const;

    /// @note レンダースレッドのフレーム外で呼ぶ。失敗時は旧実体とハンドルを保持する。
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> ReloadShader(std::string_view path);

    /// @note 全候補を生成してから一括で差し替える。失敗時は旧状態を保持して false。
    /// @note レンダースレッドのフレーム外で呼ぶ。
    FBZZ_GRAPHICS_API bool ReloadAllShaders();
    [[nodiscard]] uint64_t GetShaderVersion() const { return m_shaderVersion; }
    /// @}

    /// @name テクスチャ (RM2: TextureStore へ移す)
    /// @{
    /// @brief flipGreen は法線画像の G を GPU 転送前に反転し、生画像とは別にキャッシュする。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> LoadTexture(std::string_view path, bool flipGreen = false);
    /// @note 同名ファイルを上書きした際、既存ハンドルを維持したまま GPU テクスチャを差し替える。
    /// @note IBL ベイク後もパスキャッシュが古い DDS を返し続けるため、明示的な再ロードが必要。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> ReloadTexture(std::string_view path, bool flipGreen = false);

    /// @note path (またはそのフォルダ配下) のテクスチャをキャッシュから外し、GPU 実体を解放する。
    /// @note LoadTexture はパスキャッシュに当たった時点で即返すため、ファイルを消しても
    /// @note       エディタを再起動するまで古い絵が出続ける。消したつもりのアセットが配布物へ
    /// @note       持ち込まれるのを防ぐために必要。
    /// @note 既に配られたハンドルは無効になる。参照側は次のフレームで解決し直す前提
    /// @note       (UIImage / MaterialComponent は loadedTexturePath を見て再解決する)。
    /// @param[in] path Assets/ 起点の相対パス。フォルダを渡すと配下をまとめて外す。
    /// @return 外したエントリ数。
    FBZZ_GRAPHICS_API std::size_t EvictTexture(std::string_view path);
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateTexture(const uint8_t* rgba, uint32_t width, uint32_t height,
                                             Where where = Where::current());
    /// @note CPU で焼いたミップ連鎖 (RGBA8) からテクスチャを作る。
    /// @param[in] mips 0 段目から順。空、または未対応バックエンドでは無効ハンドルを返す。
    /// @note 縮小を CPU 側で決めたいテクスチャ (水面のさざ波勾配タイルなど) 用。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateTextureWithMips(const TextureMipData* mips, uint32_t mipCount,
                                                     Where where = Where::current());

    /// @name 非同期テクスチャ転送
    /// @see Docs/design/asset-streaming.md «GPU 転送と公開»
    /// @{
    /// @brief CreateTextureWithMips の待たない版。返したハンドルはパスキャッシュに載らない。
    /// @param[out] outUploadToken IsUploadComplete に渡す値。0 は完了済み。
    /// @note 完了前のハンドルを描画へ渡さない。公開は完了確認後に PublishTexture で行う。
    /// @note 完了前に Release してよい。GPU 実体の返却はバックエンドのフェンス管理が遅らせる。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> BeginTextureUpload(const TextureMipData* mips, uint32_t mipCount,
                                                  uint64_t& outUploadToken,
                                                  Where where = Where::current());
    /// @brief BeginTextureUpload の転送が GPU 上で終わったか。CPU は待たない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsUploadComplete(uint64_t uploadToken) const;
    /// @brief 転送中・正常完了・失敗を待機せずに調べる。
    [[nodiscard]] FBZZ_GRAPHICS_API UploadStatus GetUploadStatus(uint64_t uploadToken) const;
    /// @brief パスキャッシュに載っているテクスチャを引く。読み込みはしない。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> FindCachedTexture(std::string_view path,
                                                                bool flipGreen = false) const;
    /// @brief 転送を終えたテクスチャを path のキャッシュへ載せ、以後の LoadTexture が同じ実体を返すようにする。
    /// @return キャッシュに載ったハンドル。既に同じ path が載っていれば既存を返し、uploaded は返却する。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> PublishTexture(std::string_view path,
                                              ResourceHandle<TextureTag> uploaded,
                                              bool flipGreen = false);
    /// @brief uploaded の実体を target のスロットへ移し、target の旧実体を返す (品質変更の差し替え)。
    /// @note target のハンドルは有効なまま中身だけが変わる。旧実体の GPU 返却と bindless 枠の回収は
    /// @note       バックエンドのフェンス管理が遅らせるので、記録済みの描画が読み終えるまで生きる。
    /// @return 移せなければ false (uploaded はそのまま)。
    FBZZ_GRAPHICS_API bool ReplaceTextureContents(ResourceHandle<TextureTag> target, ResourceHandle<TextureTag> uploaded);
    /// @brief LoadTexture と同じ読み込みとキャッシュだが、«外部に配った» 印を付けない。
    /// @note 非同期経路 (TextureAsset) だけが使う。印の無い実体は EvictStreamedTexture で外せる。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> LoadTextureUnpinned(std::string_view path, bool flipGreen = false);
    /// @brief 非同期経路が載せたテクスチャをキャッシュから外して返す。
    /// @return LoadTexture で配られたことがある (誰かがハンドルを持っているかもしれない) なら false で何もしない。
    FBZZ_GRAPHICS_API bool EvictStreamedTexture(std::string_view path, bool flipGreen = false);
    /// @brief テクスチャ 1 枚の概算バイト数 (RGBA8 換算)。無効なハンドルは 0。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t GetTextureBytes(ResourceHandle<TextureTag> handle) const;
    /// @}
    /// @note テクスチャ未設定のフォールバックが共有する 1x1 白テクスチャ。
    /// @note 呼ぶたびに CreateTexture すると «誰も返さない 1 枚» が実体ごとに増える。
    /// @note       パーティクル / トレイルは寿命が短く数も多いので、そのぶんだけ漏れ続ける。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetWhiteTexture();
    /// @brief 同期テクスチャ読み込みの計測値を返す。
    /// @note LoadTexture 系のキャッシュミスを計測する。ResourceManager のレンダースレッドから読む。
    [[nodiscard]] const SynchronousTextureLoadStats& GetSynchronousTextureLoadStats() const
    {
        return m_textureCache.LoadStats();
    }
    /// @note CPU生成したRGBA8ボリュームから3D Textureを作る。Color LUTなどに使用する。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateTexture3D(
        const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth,
        Where where = Where::current());
    /// @note CPU から矩形単位で書き換えられるテクスチャ (ゼロクリア済み) を作る。
    /// @note 更新は Get(handle)->UpdateRegion(...) で行う。フォントの動的アトラスが使う。
    /// @note 未対応バックエンドでは Null ハンドルが返る。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateDynamicTexture(
        uint32_t width, uint32_t height, DynamicTextureFormat format,
        Where where = Where::current());
    /// @note 外部 (IRenderer) が生成済みの ITexture を ResourcePool に引き取り TextureTag を返す。
    /// @note 空連動 IBL の BakeSkyLight が畳み込んだキューブ SRV ラッパーを Lit パスへ束縛可能にする。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> RegisterTexture(std::unique_ptr<ITexture> texture,
                                               Where where = Where::current());
    /// @brief 描画スレッドが完成させた空の照明を、描画中の通常テクスチャ表に触れず登録する。
    /// @param[in] texture 畳み込み済みの不変テクスチャ。管理器が所有権を引き取る。
    /// @return 照明テクスチャの世代付きハンドル。空の入力は無効ハンドル。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> RegisterSkyLightingTexture(std::unique_ptr<ITexture> texture,
        Where where = Where::current());
    /// @}

    /// @name バッファ・加速構造 (RM2: BufferStore へ移す)
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateVertexBuffer(const void* data, size_t bytes, uint32_t stride,
                                                 Where where = Where::current());
    /// @note CS が書き込み、IA が頂点として読むバッファ (コンピュートスキニングの出力先)。
    /// @note 未対応バックエンドでは無効ハンドルが返る。呼び出し側は VS スキニングへフォールバックすること。
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateGpuWritableVertexBuffer(size_t bytes, uint32_t stride,
                                                            Where where = Where::current());
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateIndexBuffer(const void* data, uint32_t count,
                                                Where where = Where::current());
    FBZZ_GRAPHICS_API ResourceHandle<ConstantBufferTag> CreateConstantBuffer(size_t sizeBytes,
                                                           Where where = Where::current());
    /// @note GPU Instancing 用 StructuredBuffer。elementCount 個・stride バイトの DYNAMIC バッファを作成する。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride,
                                                               Where where = Where::current());
    /// @note 初期データを一度だけ転送し、GPU ローカルな読み取り専用 SRV として保持する。
    /// @note 毎フレーム不変なスキニング入力を UPLOAD Heap から読むと PCIe/UMA 経路が律速になるため。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateGpuLocalStructuredBuffer(
        const void* data, uint32_t elementCount, uint32_t stride,
        Where where = Where::current());
    /// @note CS が RWStructuredBuffer として書き込む DEFAULT バッファ (SRV + UAV)。GPU パーティクルプール等に使う。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateRWStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride,
                                                                 Where where = Where::current());

    /// @brief Resolves adjacent native buffer reads after a single CPU-frame drain.
    /// @pre Both spans have the same size and remain valid during wait-pump callbacks.
    /// @note Invalid/stale handles receive empty states; an entirely invalid input does not wait.
    /// @note Values belong to this read only; resource mutation or creation requires another read before reuse.
    FBZZ_GRAPHICS_API void GetBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                         std::span<BufferResourceState> out);

    /// @brief Returns the manager-owned static meshlet geometry cache.
    [[nodiscard]] FBZZ_GRAPHICS_API MeshletGeometryCache& Meshlets();

    /// @return Null on unsupported hardware or invalid geometry; creation does not record GPU work.
    FBZZ_GRAPHICS_API ResourceHandle<AccelerationStructureTag> CreateAccelerationStructure(
        const AccelerationStructureDesc& desc, Where where = Where::current());

    /// @note The existing executor owns immutable bytes; no byte copy or new RHI operation is introduced.
    FBZZ_GRAPHICS_API void UpdateConstantBuffers(std::shared_ptr<const ConstantBufferUpdateBatch> batch);
    FBZZ_GRAPHICS_API bool DefersResourceUpdates() const;

    /// @note Mesh の頂点 / インデックスバッファを返し、ハンドルを空にする。
    /// @return 返した本数。
    /// @note Mesh は «形» を持つだけの構造体で ResourceManager を知らない。持たせると、
    /// @note       マネージャーより長生きする静的キャッシュ上の Mesh が終了後に返しにいく。
    /// @note       所有者 (Model / ProceduralMesh などの Component) が畳まれる場所で明示的に呼ぶ。
    FBZZ_GRAPHICS_API std::size_t ReleaseMeshBuffers(Mesh& mesh);
    /// @}

    /// @name パイプライン状態 (RM2: PipelineStateStore へ移す)
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<PipelineStateTag> CreatePipelineState(const PipelineStateDesc& desc,
                                                          Where where = Where::current());
    /// @}

    /// @name 描画先・計算テクスチャ (RM2: RenderTargetStore へ移す)
    /// @{
    /// @note 形式と深度の有無を明示して生成する。
    /// @note colorCount = 0 は深度専用。withDepth = false かつ colorCount = 0 は作れない。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> CreateRenderTarget(uint32_t width, uint32_t height,
                                                       const RenderTargetDesc& desc,
                                                       Where where = Where::current());
    /// @note 従来どおり RGBA16F + 深度付きで生成する短縮形。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> CreateRenderTarget(uint32_t width, uint32_t height, uint32_t colorCount = 1,
                                                       Where where = Where::current());
    /// @note 6 面キューブマップ描画先を生成する (空連動 IBL の SkyCapture 用)。
    /// @note 面の描画は IRenderer::SetRenderTargetFace、サンプリングは GetCubemapTexture() で取得した
    /// @note TextureTag を DrawCall.textures[] へ束縛して行う。未対応バックエンドでは Null を返す。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> CreateCubemapRenderTarget(uint32_t size, uint32_t mipCount = 1,
                                                              Where where = Where::current());
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateComputeTexture(uint32_t width, uint32_t height,
                                                    Where where = Where::current());
    /// @note CS が RWTexture3D として書き、後段が Texture3D として読むボリューム (フロクセル霧)。
    /// @note 未対応バックエンドでは Null ハンドルが返る。呼び出し側は機能ごと落とすこと。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateComputeTexture3D(
        uint32_t width, uint32_t height, uint32_t depth,
        Where where = Where::current());

    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetColorTexture(ResourceHandle<RenderTargetTag> rt, uint32_t index = 0);
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetDepthTexture(ResourceHandle<RenderTargetTag> rt);
    /// @note キューブマップ RT の TextureCube SRV ハンドル (CreateCubemapRenderTarget で作った RT 用)。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetCubemapTexture(ResourceHandle<RenderTargetTag> rt);
    /// @}

private:
    friend class ResourceLifetime; ///< 破棄と Reset でテクスチャのパスキャッシュを畳む。
    friend struct prepared_skinning_detail::TicketFactory;
    friend class InstanceBatcher;
    friend class Material;
    friend class material_transfer_detail::MaterialTransferPayloadScope;
    friend class buffer_state_detail::BufferStateReadScope;
    FBZZ_GRAPHICS_API void ReadBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                          std::span<BufferResourceState> out,
                          buffer_state_detail::BufferStateReadScope* scope);
    /// @note Re-resolves each generation between native getters because custom RHI getters can call back into resource mutation.
    FBZZ_GRAPHICS_API void ReadNativeBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                                std::span<BufferResourceState> out);
    /// @note Called only after exact registered-facade proof; recheck the facade and producer for each Material upload.
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsMaterialTransferProducer(const IRenderer* expectedFacade) const;
    /// @note Each destination keeps its ordered update; the shared owner contains no GPU or manager reference.
    FBZZ_GRAPHICS_API void UpdateOwnedMaterialBytes(ResourceHandle<ConstantBufferTag> handle,
        std::shared_ptr<const material_transfer_detail::OwnedConstantBufferData> payload);
    static std::size_t EstimateTextureBytes(const ITexture& texture, std::size_t bytesPerTexel = 4);

    class TextureCache {
    public:
        explicit TextureCache(ResourceManager& owner) : m_owner(owner) {}
        ResourceHandle<TextureTag> Load(std::string_view path, bool pin, bool flipGreen);
        ResourceHandle<TextureTag> Reload(std::string_view path, bool flipGreen);
        ResourceHandle<TextureTag> Find(std::string_view path, bool flipGreen) const;
        ResourceHandle<TextureTag> Publish(std::string_view path, ResourceHandle<TextureTag> uploaded, bool flipGreen);
        std::size_t Evict(std::string_view path);
        bool EvictStreamed(std::string_view path, bool flipGreen);
        void Clear();
        const SynchronousTextureLoadStats& LoadStats() const { return m_loadStats; }

    private:
        std::unique_ptr<ITexture> CreateTextureForPath(const std::string& sourcePath, bool flipGreen);
        ResourceManager& m_owner;
        std::unordered_map<std::string, ResourceHandle<TextureTag>> m_entries;
        /// @note 同期ロードで配ったキーは、強制破棄後も次のリセットまでストリーミング回収から保護する。
        std::unordered_set<std::string> m_pinnedKeys;
        SynchronousTextureLoadStats m_loadStats;
    };
    TextureCache m_textureCache{*this};
    ResourceHandle<TextureTag> m_whiteTexture; ///< 1x1 白テクスチャ。Reset で世代が進むので、生死を見て作り直す。
    std::unique_ptr<Material> m_surfaceErrorMaterial; ///< 通常メッシュ用のエラー材質。必要になったとき作る。
    std::unique_ptr<Material> m_skinnedErrorMaterial; ///< スキニングメッシュ用のエラー材質。必要になったとき作る。
    /// @note 再読み込みの成功を利用側へ伝える版。シェーダーに依存する描画状態を更新する判断に使う。
    uint64_t m_shaderVersion = 1;
    ResourceLifetime m_lifetime{*this}; ///< 持ち主・Reset・世代・フレーム番号。生成物より先に破棄する (宣言順の最後)。
    ResourceDiagnostics m_diagnostics{*this}; ///< 生存資源の集計とリーク見張り。
};

} // namespace fbzz::renderer
