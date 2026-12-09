/// @file    ResourceRegistry.hpp
/// @brief   Renderer 資源の登録簿: ハンドルから実体の解決・内容の更新・個別の返却・世代の照合。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体は ResourcePool が unique_ptr で単独所有し、上位システムは ResourceHandle だけを持つ。
/// @note 型ごとの違い (実体の型・プール・返却時の後始末) は `ResourceTraits<Tag>` の特殊化に置く。
/// @note       Get / Release / Update / IsLive はタグで引くテンプレート 1 組で、ResourceManager はこのクラスを public 継承する。
/// @note 実体を作ってプールへ入れる側 (Create / Load) は種類ごとの窓口 (TextureStore など 5 つ) が持ち、プールへは friend で触れる。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/RHI/Resources/IAccelerationStructure.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourcePool.hpp>
#include <Graphics/RHI/Shaders/ShaderCapabilities.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class IBuffer;
class IConstantBuffer;
class IPipelineState;
class IRenderTarget;
class IRenderContext;
class IRenderer;
class IShader;
class IStructuredBuffer;
class ITexture;
class BufferStore;
class PipelineStateStore;
class RenderTargetStore;
class ResourceDiagnostics;
class ResourceLifetime;
class ResourceRegistry;
class ShaderLibrary;
class TextureStore;

/// @brief GPU や描画スレッドを待たずに読めるバッファメタデータのスナップショット。
struct BufferResourceMetadata {
    uint32_t generation = 0; ///< 取得対象ハンドルと一致するスロット世代。
    size_t sizeBytes = 0; ///< バッファのデータ容量 [byte]。
    uint32_t stride = 0; ///< 頂点または要素間のバイト間隔。
    uint64_t contentVersion = 0; ///< ResourceRegistry の CPU 更新で進む内容版。GPU 書き込み用の出力バッファは対象外。
    bool cpuReadable = false; ///< CPU 側の保持データを読み取れるかどうか。
    bool gpuWritable = false; ///< GPU が書き込み先として使用できるかどうか。
    bool indexBuffer = false; ///< インデックスバッファとして登録された資源かどうか。
    bool live = false; ///< 世代を含めて有効なバッファスロットかどうか。
};

/// @brief RegisterBufferMetadata へ渡す、バッファの用途の指定。
struct BufferMetadataFlags {
    bool cpuReadable = false; ///< CPU 側の保持データを読み取れるかどうか。
    bool gpuWritable = false; ///< GPU が書き込み先として使用できるかどうか。
    bool indexBuffer = false; ///< インデックスバッファとして登録するかどうか。
};

/// @brief ハンドルのタグから、実体の型と解決・返却・更新の手順を引く表。タグごとに特殊化する。
/// @tparam Tag ResourceHandle のタグ型 (TextureTag など)。特殊化の無いタグは ResourceRegistry の関数で使えない。
/// @note 特殊化が持つもの: Object (実体の型)、Get (解決)、IsLive (生死の確認)、Release (返却と後始末)。
/// @note       バッファ・定数バッファ・構造化バッファはさらに Update (内容の更新) を持つ。
/// @note 関数の本体は ResourceRegistry.cpp にあり、DLL の境界は FBZZ_GRAPHICS_API の静的関数で越える。
template<class Tag>
struct ResourceTraits;

template<>
struct ResourceTraits<ShaderTag> {
    using Object = IShader; ///< ShaderTag のハンドルが指す実体の型。
    /// @brief ハンドルを実体へ解決する。失効・別の持ち主のハンドルは nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle);
    /// @brief ハンドルが今の登録簿で生きているか。待ちを伴わない。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<ShaderTag> handle);
    /// @brief 描画スレッドで実体を返す。パスキャッシュと能力表からも外す。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle);
};

template<>
struct ResourceTraits<TextureTag> {
    using Object = ITexture; ///< TextureTag のハンドルが指す実体の型。
    /// @brief ハンドルを実体へ解決する。空の照明テクスチャ (SKY_LIGHTING_TEXTURE_BIT) は別のプールを引く。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<TextureTag> handle);
    /// @brief ハンドルが今の登録簿で生きているか。空の照明テクスチャは専用のプールで確かめる。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<TextureTag> handle);
    /// @brief 描画スレッドで実体を返す。空の照明テクスチャは退役だけをロック内で行う。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<TextureTag> handle);
};

template<>
struct ResourceTraits<BufferTag> {
    using Object = IBuffer; ///< BufferTag のハンドルが指す実体の型。
    /// @brief ハンドルを実体へ解決する。有効なハンドルでは、CPU の記録キューが処理されるまで待つ。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<BufferTag> handle);
    /// @brief ハンドルが今の登録簿で生きているか。Get と違い、CPU フレームを待たない。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<BufferTag> handle);
    /// @brief 描画スレッドで実体を返す。メッシュレットのキャッシュとメタデータも無効にする。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<BufferTag> handle);
    /// @brief CPU の内容を更新する。描画スレッド外では所有コピーを記録し、内容版を進める。
    FBZZ_GRAPHICS_API static void Update(ResourceRegistry& registry, ResourceHandle<BufferTag> handle,
                                         const void* data, size_t sizeBytes);
};

template<>
struct ResourceTraits<ConstantBufferTag> {
    using Object = IConstantBuffer; ///< ConstantBufferTag のハンドルが指す実体の型。
    /// @brief ハンドルが指す実体を返す。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。無効なハンドルなら nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle);
    /// @brief ハンドルが生きている (世代が一致する) かを返す。
    /// @param[in] registry 資源の登録簿。
    /// @param[in] handle 調べるハンドル。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle);
    /// @brief ハンドルが指す実体を解放する。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 解放するハンドル。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle);
    /// @brief 内容を更新する。描画スレッド外では所有コピーを記録して描画スレッドで書く。
    FBZZ_GRAPHICS_API static void Update(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle,
                                         const void* data, size_t sizeBytes);
};

template<>
struct ResourceTraits<PipelineStateTag> {
    using Object = IPipelineState; ///< PipelineStateTag のハンドルが指す実体の型。
    /// @brief ハンドルが指す実体を返す。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。無効なハンドルなら nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle);
    /// @brief ハンドルが生きている (世代が一致する) かを返す。
    /// @param[in] registry 資源の登録簿。
    /// @param[in] handle 調べるハンドル。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle);
    /// @brief ハンドルが指す実体を解放する。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 解放するハンドル。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle);
};

template<>
struct ResourceTraits<RenderTargetTag> {
    using Object = IRenderTarget; ///< RenderTargetTag のハンドルが指す実体の型。
    /// @brief ハンドルが指す実体を返す。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。無効なハンドルなら nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle);
    /// @brief ハンドルが生きている (世代が一致する) かを返す。
    /// @param[in] registry 資源の登録簿。
    /// @param[in] handle 調べるハンドル。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle);
    /// @brief 描画スレッドで実体を返す。ビューの出力・色と深度の SRV ラッパーも先に返す。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle);
};

template<>
struct ResourceTraits<StructuredBufferTag> {
    using Object = IStructuredBuffer; ///< StructuredBufferTag のハンドルが指す実体の型。
    /// @brief ハンドルが指す実体を返す。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。無効なハンドルなら nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle);
    /// @brief ハンドルが生きている (世代が一致する) かを返す。
    /// @param[in] registry 資源の登録簿。
    /// @param[in] handle 調べるハンドル。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle);
    /// @brief ハンドルが指す実体を解放する。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 解放するハンドル。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle);
    /// @brief 内容を更新する。描画スレッド外では所有コピーを記録して描画スレッドで書く。
    FBZZ_GRAPHICS_API static void Update(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle,
                                         const void* data, size_t sizeBytes);
};

template<>
struct ResourceTraits<AccelerationStructureTag> {
    using Object = IAccelerationStructure; ///< AccelerationStructureTag のハンドルが指す実体の型。
    /// @brief ハンドルが指す実体を返す。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。無効なハンドルなら nullptr。
    FBZZ_GRAPHICS_API static Object* Get(ResourceRegistry& registry, ResourceHandle<AccelerationStructureTag> handle);
    /// @brief ハンドルが生きている (世代が一致する) かを返す。
    /// @param[in] registry 資源の登録簿。
    /// @param[in] handle 調べるハンドル。
    FBZZ_GRAPHICS_API static bool IsLive(const ResourceRegistry& registry, ResourceHandle<AccelerationStructureTag> handle);
    /// @brief ハンドルが指す実体を解放する。
    /// @param[in,out] registry 資源の登録簿。
    /// @param[in] handle 解放するハンドル。
    FBZZ_GRAPHICS_API static void Release(ResourceRegistry& registry, ResourceHandle<AccelerationStructureTag> handle);
};

/// @brief 全種類の GPU 資源のプールと、ハンドルに付随するメタデータを持つ登録簿。
/// @note ResourceManager が public 継承するので、`resources.Get(handle)` はそのまま書ける。転送の窓口ではなく、継承した本体。
/// @note 実体を作る関数 (Create* / Load*) はここに無い。種類ごとの窓口 (TextureStore など) が作ってプールへ Insert する。
/// @note 寿命 (持ち主・Reset・世代) は ResourceLifetime、診断は ResourceDiagnostics が担う。
/// @note ResourceManager への参照は持たない。描画スレッドでの返却に要る判断 (描画先の切り離し・スレッド) はこのクラスが持つ。
class ResourceRegistry {
public:
    /// @param[in] renderer GPU 操作を委ねる非所有の描画先。終了通知 (PrepareRendererShutdown) 以降は使わない。
    FBZZ_GRAPHICS_API explicit ResourceRegistry(IRenderer& renderer);
    /// @brief 登録簿が持つ全資源を解放する。
    FBZZ_GRAPHICS_API ~ResourceRegistry();
    ResourceRegistry(const ResourceRegistry&) = delete;
    ResourceRegistry& operator=(const ResourceRegistry&) = delete;

    /// @brief ハンドルを実体へ解決する。
    /// @tparam Tag ResourceTraits が特殊化されたタグ。
    /// @param[in] handle 解決するハンドル。
    /// @return 実体。失効したハンドル・別の登録簿のハンドル・空のハンドルは nullptr。所有は登録簿が持つ。
    /// @note BufferTag は有効なハンドルで CPU の記録キューを待つ。待たずに生死だけ知りたいときは IsLive を使う。
    template<class Tag>
    typename ResourceTraits<Tag>::Object* Get(ResourceHandle<Tag> handle)
    {
        return ResourceTraits<Tag>::Get(*this, handle);
    }

    /// @brief ハンドルの実体を描画スレッドで返し、ハンドルを失効させる。別の登録簿のハンドルと返却済みのハンドルは何もしない。
    /// @param[in] handle 返すハンドル。
    template<class Tag>
    void Release(ResourceHandle<Tag> handle)
    {
        ResourceTraits<Tag>::Release(*this, handle);
    }

    /// @brief バッファ・定数バッファ・構造化バッファの内容を更新する。
    /// @param[in] handle 更新先。失効していれば何もしない。
    /// @param[in] data 転送元。描画スレッド外では呼び出し中にコピーするので、戻り後は書き換えてよい。
    /// @param[in] sizeBytes 転送する容量 [byte]。
    template<class Tag>
    void Update(ResourceHandle<Tag> handle, const void* data, size_t sizeBytes)
    {
        ResourceTraits<Tag>::Update(*this, handle, data, sizeBytes);
    }

    /// @brief ハンドルが今この登録簿で生きているか。待ちを伴わず、BufferTag でも CPU フレームを待たない。
    /// @param[in] handle 調べるハンドル。
    template<class Tag>
    [[nodiscard]] bool IsLive(ResourceHandle<Tag> handle) const
    {
        return ResourceTraits<Tag>::IsLive(*this, handle);
    }

    /// @brief ハンドルがこの登録簿から発行されたものか (owner の照合だけ。世代は見ない)。
    /// @param[in] handle 調べるハンドル。
    template<class Tag>
    [[nodiscard]] bool OwnsHandle(ResourceHandle<Tag> handle) const
    {
        return handle.owner == m_instanceId;
    }

    /// @brief 構造化バッファの一部を書き換える。描画スレッドで実行し、範囲が収まらなければ false。
    /// @note Update の 1 種類だけが範囲を取るので、ResourceTraits には載せない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool UpdateRegion(ResourceHandle<StructuredBufferTag> handle, const void* data,
                                                      size_t sizeBytes, size_t offsetBytes);

    /// @brief 資源の返却を描画スレッドで実行する。返却先が終了済み・別の登録簿のハンドルなら何もしない。
    /// @param[in] handle 返す資源のハンドル。owner がこの登録簿でなければ何もしない。
    /// @param[in] releaseResource 描画スレッド上で呼ぶ返却処理。呼び出しの間だけ参照する。
    /// @note 終了後の所有者のデストラクタから、切り離し済みの renderer を参照しない。
    /// @note ResourceTraits の Release が使う。テンプレートはヘッダーにあるので、他の DLL からも使える。
    template<class Tag, class ReleaseResource>
    void ReleaseOnRenderThread(ResourceHandle<Tag> handle, const ReleaseResource& releaseResource)
    {
        if (!CanReleaseHandleOwnedBy(handle.owner)) {
            return;
        }
        if (IsOnRenderThread()) {
            releaseResource();
            return;
        }
        RunOnRenderThread([&] { ReleaseOnRenderThread(handle, releaseResource); });
    }

    /// @brief 描画先 (renderer) がこの登録簿のものか。facade との同一性の照合に使う (切り離しの有無は見ない)。
    /// @param[in] renderer 照合する描画先の記録の窓口 (IRenderer を渡せば、その IRenderContext の窓口として照合する)。
    [[nodiscard]] FBZZ_GRAPHICS_API bool UsesRenderer(const IRenderContext& renderer) const;

    /// @note プロセス内で単調に割り当てる所有者 ID。アドレス再利用と Reset 世代を区別する。
    [[nodiscard]] uint64_t GetInstanceId() const { return m_instanceId; }

protected:
    /// @note 登録簿のプールと付随表は、型ごとの手順 (ResourceTraits)・寿命 (ResourceLifetime)・診断 (ResourceDiagnostics)、
    /// @note       それに種類ごとの窓口だけが書く。窓口は同じ集合体の部品で、公開の Insert / Remove を作ると誰でも資源を消せるため friend にする。
    template<class Tag>
    friend struct ResourceTraits;
    friend class ResourceLifetime;
    friend class ResourceDiagnostics;
    friend class TextureStore;
    friend class ShaderLibrary;
    friend class BufferStore;
    friend class RenderTargetStore;
    friend class PipelineStateStore;

    /// @brief 描画先ハンドルを色・深度の SRV 表の添字へ畳む。
    FBZZ_GRAPHICS_API static uint64_t Key(ResourceHandle<RenderTargetTag> handle);
    /// @note 添付した facade 上で、ネイティブのデータを読む前、または読みを置き換える証明の前に待つ。
    void SynchronizeBufferAccess(bool nativeRead);
    /// @brief CPU シャドウ転送として記録する。記録できなければ false で、呼び出し側が同期実行する。
    [[nodiscard]] bool RecordCpuShadowTransfer(std::function<void()>&& transfer);
    FBZZ_GRAPHICS_API void RegisterBufferMetadata(ResourceHandle<BufferTag> handle, size_t sizeBytes,
                                                  uint32_t stride, const BufferMetadataFlags& flags);
    [[nodiscard]] FBZZ_GRAPHICS_API bool AdvanceBufferContentVersion(ResourceHandle<BufferTag> handle,
                                                                     size_t updateSizeBytes);
    FBZZ_GRAPHICS_API void RemoveBufferMetadata(ResourceHandle<BufferTag> handle);
    /// @brief owner を持つハンドルをこの登録簿が返してよいか。別の登録簿のハンドルと、切り離し後は false。
    [[nodiscard]] FBZZ_GRAPHICS_API bool CanReleaseHandleOwnedBy(uint64_t owner) const;
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsOnRenderThread() const;
    FBZZ_GRAPHICS_API void RunOnRenderThread(const std::function<void()>& operation);
    /// @brief 色・深度・メタデータなどの付随表を畳む。プールより先に呼ぶ。終了と Reset の共通部分。
    void ReleaseSideTablesForShutdown();
    /// @brief 全プールを空にして世代を進める。付随表を畳んだ後に呼ぶ。
    void ReleasePoolsForShutdown();

    IRenderer& m_renderer; ///< GPU 操作を委ねる非所有の描画先。終了通知以降はこの参照を使ってはならない。
    bool m_rendererDetached = false; ///< 描画先を切り離した状態。破棄順の都合で Manager だけが残っても GPU を呼び出さない。ResourceLifetime が立てる。
    uint64_t m_instanceId = 0; ///< この登録簿の寿命を特定する ID。同じメモリアドレスに別の Manager が作られても区別できる。

    ResourcePool<IShader, ShaderTag> m_shaders; ///< シェーダーの実体。以下の型別プールが GPU 資源を単独所有し、呼び出し側はハンドルで参照する。
    ResourcePool<ITexture, TextureTag> m_textures; ///< テクスチャの実体。
    ResourcePool<ITexture, TextureTag> m_skyLightingTextures; ///< 描画スレッドで登録・退役する空の不変照明。
    mutable std::mutex m_skyLightingMutex; ///< 空の照明の索引を producer の照会と描画スレッドの更新から守る。
    ResourcePool<IBuffer, BufferTag> m_buffers; ///< 頂点・添字バッファの実体。
    ResourcePool<IConstantBuffer, ConstantBufferTag> m_constantBuffers; ///< 定数バッファの実体。
    ResourcePool<IPipelineState, PipelineStateTag> m_pipelineStates; ///< パイプライン状態の実体。
    ResourcePool<IRenderTarget, RenderTargetTag> m_renderTargets; ///< レンダーターゲットの実体。
    ResourcePool<IStructuredBuffer, StructuredBufferTag> m_structuredBuffers; ///< 構造化バッファの実体。
    ResourcePool<IAccelerationStructure, AccelerationStructureTag> m_accelerationStructures; ///< 加速構造の実体。

    mutable std::mutex m_bufferMetadataMutex; ///< 描画要求側と資源管理側がバッファのサイズや版を同時に読み書きする際に使う。
    std::vector<BufferResourceMetadata> m_bufferMetadata = std::vector<BufferResourceMetadata>(1); ///< バッファの id で引くメタデータ。id 0 は無効ハンドル用。
    std::unique_ptr<MeshletGeometryCache> m_meshletGeometryCache; ///< 静的ジオメトリのメッシュレットのキャッシュ。バッファの返却で無効にする。
    ResourceLifetime* m_lifetime = nullptr; ///< 同じ Manager の寿命の部品。レンダーターゲットの返却を持ち主へ知らせる。ResourceLifetime が結び付け、破棄時に外す。非所有。

    std::unordered_map<std::string, ResourceHandle<ShaderTag>> m_shaderCache; ///< 正規化したパスからシェーダーのハンドルを引く表。
    std::unordered_map<uint64_t, ShaderCapabilities> m_shaderCapabilities; ///< 世代と番号を組にして能力を保持する。番号が再利用されても旧シェーダーと混同しない。
    std::unordered_map<uint64_t, std::vector<ResourceHandle<TextureTag>>> m_renderTargetColors; ///< Key(描画先) で引く、色面の SRV ラッパー。
    std::unordered_map<uint64_t, ResourceHandle<TextureTag>> m_renderTargetDepths; ///< Key(描画先) で引く、深度の SRV ラッパー。
};

} // namespace fbzz::renderer
