/// @file    BufferStore.hpp
/// @brief   バッファの窓口: 頂点・インデックス・定数・構造化バッファと加速構造の生成、メタデータ・状態の読み取り、定数バッファの一括更新。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が 1 つだけ持ち、`resources.Buffers()` で引く。実体は登録簿 (ResourceRegistry) のプールが単独所有する。
/// @note ハンドルの解決・返却・内容の更新 (Get / Release / Update) は登録簿にある。ここは生成・状態の読み取り・転送の窓口。
/// @note 加速構造 (BLAS / TLAS) もここで作る。実体は GPU のバッファ領域で、入力は BufferTag の頂点・インデックス、
/// @note       生成の入口 (IRayTracingDevice の非公開仮想関数) はバッファの生成と同じく窓口だけが呼べるため。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/RHI/Resources/IAccelerationStructure.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceRegistry.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fbzz::renderer {

class IRenderer;
class ResourceManager;
struct AccelerationStructureDesc;
struct Mesh;
namespace material_transfer_detail { class OwnedConstantBufferData; }
namespace buffer_state_detail { class BufferStateReadScope; }

/// @brief CPU 側の記録キューが処理された後に読み取るバッファ状態。資源へのポインターは保持しない。
struct BufferResourceState {
    size_t sizeBytes = 0; ///< ネイティブバッファのデータ容量 [byte]。
    uint32_t stride = 0; ///< ネイティブバッファでの頂点または要素間のバイト間隔。
    uint64_t contentVersion = 0; ///< 記録済みの GPU 書き込みも反映した内容版。
    uint32_t bindlessUavIndex = UINT32_MAX; ///< UAV の bindless 記述子添字。UINT32_MAX は UAV なし。
    bool live = false; ///< 照会時点でバッファのネイティブ実体が有効かどうか。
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

/// @brief バッファ類と加速構造を生成し、その状態を読む窓口。
class BufferStore {
public:
    /// @param[in] manager この窓口を持つ ResourceManager。構築中でもよい。世代と加速構造の生成入口に使う。
    FBZZ_GRAPHICS_API explicit BufferStore(ResourceManager& manager);
    BufferStore(const BufferStore&) = delete;
    BufferStore& operator=(const BufferStore&) = delete;

    /// @name 生成
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateVertex(const void* data, size_t bytes, uint32_t stride,
                                                             Where where = Where::current());
    /// @note CS が書き込み、IA が頂点として読むバッファ (コンピュートスキニングの出力先)。
    /// @note 未対応バックエンドでは無効ハンドルが返る。呼び出し側は VS スキニングへフォールバックすること。
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateGpuWritableVertex(size_t bytes, uint32_t stride,
                                                                        Where where = Where::current());
    FBZZ_GRAPHICS_API ResourceHandle<BufferTag> CreateIndex(const void* data, uint32_t count,
                                                            Where where = Where::current());
    /// @brief mesh の頂点・添字バッファに、読み返し用のコピーを持たせず、mesh と同じ配列を読ませる。
    /// @param[in] mesh 今の CPU 側の配列から、両方のバッファを作ったばかりのメッシュ。
    /// @note 後で mesh の配列を書き換えても、バッファが読む内容は変わらない (SharedArray::Edit が写しへ移る)。
    FBZZ_GRAPHICS_API void ShareMeshContent(const Mesh& mesh);
    FBZZ_GRAPHICS_API ResourceHandle<ConstantBufferTag> CreateConstant(size_t sizeBytes,
                                                                       Where where = Where::current());
    /// @note GPU Instancing 用 StructuredBuffer。elementCount 個・stride バイトの DYNAMIC バッファを作成する。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateStructured(const void* data, uint32_t elementCount,
                                                                           uint32_t stride,
                                                                           Where where = Where::current());
    /// @note 初期データを一度だけ転送し、GPU ローカルな読み取り専用 SRV として保持する。
    /// @note 毎フレーム不変なスキニング入力を UPLOAD Heap から読むと PCIe/UMA 経路が律速になるため。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateGpuLocalStructured(const void* data, uint32_t elementCount,
                                                                                   uint32_t stride,
                                                                                   Where where = Where::current());
    /// @note CS が RWStructuredBuffer として書き込む DEFAULT バッファ (SRV + UAV)。GPU パーティクルプール等に使う。
    FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> CreateRWStructured(const void* data, uint32_t elementCount,
                                                                             uint32_t stride,
                                                                             Where where = Where::current());
    /// @return 未対応ハードウェアまたは不正なジオメトリなら null。作成では GPU 作業を記録しない。
    FBZZ_GRAPHICS_API ResourceHandle<AccelerationStructureTag> CreateAccelerationStructure(
        const AccelerationStructureDesc& desc, Where where = Where::current());
    /// @}

    /// @name 状態とメタデータの読み取り
    /// @{
    /// @brief CPU フレームを 1 回排出したあとに、隣り合うネイティブバッファの読み取りをまとめて解決する。
    /// @pre 2 つの span は同じ大きさで、待機中のポンプのコールバックの間も有効であること。
    /// @note 不正または古いハンドルには空の状態を返す。入力がすべて不正なら待機しない。
    /// @note 値はこの読み取りだけのもの。資源の変更や作成のあとに再利用するには、もう一度読み取ること。
    FBZZ_GRAPHICS_API void GetStates(std::span<const ResourceHandle<BufferTag>> handles,
                                     std::span<BufferResourceState> out);
    /// @brief GPU や描画スレッドを待たずにバッファのメタデータを読む。
    /// @param[in] handle 世代を照合するバッファハンドル。
    /// @param[out] out ハンドルの有効性を確認できたときだけ、バッファのメタデータを書き込む。
    /// @return 失効または未知のハンドルは false で、out は変わらない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool GetMetadata(ResourceHandle<BufferTag> handle, BufferResourceMetadata& out) const;
    /// @brief 頂点・インデックスの内容の版をまとめて読む。CPU から書くバッファだけなら、描画スレッドを待たない。
    /// @param[in] handles 版を調べるバッファ。
    /// @param[out] out handles と同じ添字に入れる版。失効・未知・内容が未設定のバッファは 0。
    /// @pre 2 つの span は同じ大きさであること。
    /// @note 版は更新を記録した時点で進むので、記録済みでまだ書かれていない更新も含む。この後に記録する描画が読む内容と一致する。
    /// @note GPU が書くバッファの版は実体だけが知っている。1 つでも含むときだけ GetStates と同じ待ちが起きる。
    FBZZ_GRAPHICS_API void GetContentVersions(std::span<const ResourceHandle<BufferTag>> handles,
                                              std::span<uint64_t> out);
    /// @note 添付した facade 上で、ネイティブのデータを読む前、または読みを置き換える証明の前に待つ。
    /// @param[in] nativeRead ネイティブのバッファを読む待ちか (計測の分類に使う)。
    FBZZ_GRAPHICS_API void SynchronizeAccess(bool nativeRead);
    /// @brief Manager が所有する静的 meshlet ジオメトリのキャッシュを返す。
    [[nodiscard]] FBZZ_GRAPHICS_API MeshletGeometryCache& Meshlets();
    /// @}

    /// @name 更新と返却
    /// @{
    /// @note 既存の実行側が不変のバイト列を所有する。バイトのコピーも新しい RHI 操作も増やさない。
    FBZZ_GRAPHICS_API void UpdateConstantBuffers(std::shared_ptr<const ConstantBufferUpdateBatch> batch);
    /// @brief 今のスレッドの更新が描画スレッドへ記録される (すぐは書かれない) か。描画スレッド外で true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool DefersResourceUpdates() const;
    /// @note Mesh の頂点 / インデックスバッファを返し、ハンドルを空にする。
    /// @return 返した本数。
    /// @note Mesh は «形» を持つだけの構造体で ResourceManager を知らない。持たせると、
    /// @note       マネージャーより長生きする静的キャッシュ上の Mesh が終了後に返しにいく。
    /// @note       所有者 (Model / ProceduralMesh などの Component) が畳まれる場所で明示的に呼ぶ。
    FBZZ_GRAPHICS_API std::size_t ReleaseMeshBuffers(Mesh& mesh);
    /// @}

    /// @name Material の転送
    /// @{
    /// @return 材質の転送の照合に使う、この Manager の renderer。転送の可否はこの参照で IsMaterialTransferProducer に問う。
    [[nodiscard]] FBZZ_GRAPHICS_API IRenderer& MaterialTransferRenderer() const noexcept;
    /// @return expectedFacade がこの Manager の renderer そのもので、かつ描画スレッド外なら true。
    /// @note 登録済みファサードの厳密な確認のあとにだけ呼ぶ。Material のアップロードごとに、ファサードと生産側を再確認すること。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsMaterialTransferProducer(const IRenderer* expectedFacade) const;
    /// @note 各転送先は順序つきの更新を保つ。共有する所有者は GPU も Manager も参照しない。
    /// @param[in] handle 書き込み先の定数バッファ。
    /// @param[in] payload 転送元のバイト列を共有で持つ不変データ。material_transfer_detail の内部型で、Material だけが作る。
    FBZZ_GRAPHICS_API void UpdateOwnedMaterialBytes(ResourceHandle<ConstantBufferTag> handle,
        std::shared_ptr<const material_transfer_detail::OwnedConstantBufferData> payload);
    /// @}

private:
    /// @note 読み取りの境界の証明を持つのはこのスコープだけで、証明なしに同期を省く読み取り (ReadNativeStates など) を呼べる。
    friend class buffer_state_detail::BufferStateReadScope;

    FBZZ_GRAPHICS_API void ReadStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out,
                                      buffer_state_detail::BufferStateReadScope* scope);
    /// @note カスタム RHI のゲッターが資源の変更を呼び返しうるので、ネイティブのゲッターの間で世代ごとに引き直す。
    FBZZ_GRAPHICS_API void ReadNativeStates(std::span<const ResourceHandle<BufferTag>> handles,
                                            std::span<BufferResourceState> out);
    /// @brief 同期を挟まずにバッファの実体を引く。読み取りの境界を証明したスコープだけが呼ぶ。
    [[nodiscard]] IBuffer* GetAtReadBoundary(ResourceHandle<BufferTag> handle);

    ResourceRegistry& m_registry; ///< バッファ類のプール・メタデータ・メッシュレットのキャッシュと renderer を持つ登録簿。
    ResourceManager& m_manager; ///< この窓口を持つ Manager。読み取りの世代 (Lifetime) と加速構造の生成入口に使う。
};

} // namespace fbzz::renderer
