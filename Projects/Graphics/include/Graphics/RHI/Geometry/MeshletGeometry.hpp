/// @file    MeshletGeometry.hpp
/// @brief   静的ジオメトリの meshlet 詰め込みと、ResourceManager が所有するキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;
class ResourceRegistry;
struct Vertex;
struct SkinnedVertex;

struct MeshletStreamPage {
    uint32_t depth = 0; ///< このページに属するクラスターの階層深度。
    uint32_t wordCount = 0; ///< GPU へ送る中身 (32 ビット列) の長さ。
    std::vector<uint32_t> meshlets; ///< このページに入れるメッシュレットの番号。中身もこの順に並ぶ。
};

inline constexpr uint32_t CLUSTER_MIN_TRIANGLES = 1024u;

/// @note インポート側が所有する詰め込み済みジオメトリ。GPU blob はクラスター LOD を使うビューがあるときだけ作る。
struct MeshletClusterData {
    std::vector<uint8_t> bytes; ///< メッシュレットとクラスター階層のパック済みデータ。ページの中身もここから集める。
    uint32_t meshletCount = 0; ///< 階層内のメッシュレット記述子の総数。
    uint32_t nodeOffsetBytes = 0; ///< bytes 内のクラスター節点テーブル開始位置 [byte]。
    std::vector<uint8_t> streamMetadata; ///< ページ分割経路で常駐させる記述子と節点テーブルのパック済みデータ。
    std::vector<uint32_t> streamTable; ///< メッシュレット記述子の添字から、そのデータを含む streamPages の添字を引く表。
    std::vector<MeshletStreamPage> streamPages; ///< 深度ごとに分けたストリーミング用の形状ページ。
    uint32_t streamNodeOffsetBytes = 0; ///< streamMetadata 内のクラスター節点テーブル開始位置 [byte]。
    /// @note バインド座標系での最大のルート誤差。見えるようになる前に細部を要求するために使う。
    float streamRootError = 0.0f; ///< 可視になる前に詳細ページを要求するために保持するルートの最大誤差 [バインド姿勢のローカル単位]。
    math::Vector3 streamBoundsCenter{}; ///< ストリーミング対象を囲うローカル境界球の中心。
    float streamBoundsRadius = 0.0f; ///< ストリーミング対象を囲うローカル境界球の半径。
    float maximumSkinWeightError = 0.0f; ///< 頂点のスキン重み合計と 1 の差の絶対値の最大値。

    /// @brief ページの中身 (頂点添字とプリミティブの 32 ビット列) を bytes から集めて、GPU へ送る形に並べる。
    /// @param[in] page streamPages の添字。
    /// @return 長さが wordCount の 32 ビット列。並びは streamTable に書いた位置と一致する。
    /// @note 送るときだけ作る。先に作って持っておくと、同じ形状を bytes と二重に抱えることになる。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<uint32_t> PackStreamPage(size_t page) const;
};

/// @brief MeshletGeometry.hlsli と共有する GPU 側の meshlet 記述子。
struct MeshletDescriptor {
    float boundsMin[4]{}; ///< xyz はローカル AABB の最小点。w は経路に応じて法線コーンまたは階層節点の情報を格納。
    float boundsMax[4]{}; ///< xyz はローカル AABB の最大点。w は経路に応じて法線コーンまたはメッシュレットの情報を格納。
    uint32_t vertexOffsetBytes = 0; ///< メッシュレットの頂点添字列の開始位置 [byte]。
    uint32_t primitiveOffsetBytes = 0; ///< メッシュレットの三角形列の開始位置 [byte]。
    uint32_t vertexCount = 0; ///< メッシュレットが参照する頂点の数。
    uint32_t primitiveCount = 0; ///< メッシュレットが描くプリミティブの数。
};
static_assert(sizeof(MeshletDescriptor) == 48);

/// @brief アップロード済みのジオメトリ blob と、元の描画パラメーター、ローカル空間の境界の集計。
struct MeshletGeometry {
    ResourceHandle<BufferTag> blob{}; ///< ResourceManager が所有するパック済み GPU データの非所有ハンドル。
    uint32_t meshletCount = 0; ///< blob に含まれるメッシュレット記述子の件数。
    uint32_t vertexCount = 0; ///< 元メッシュの頂点数。
    uint32_t vertexStride = 0; ///< 元頂点バッファでの頂点レコード間隔 [byte]。
    uint32_t indexCount = 0; ///< 元メッシュのインデックス数。
    /// @note 位置の境界の集計は、ワールド変換の前の元メッシュのローカル空間で持つ。
    std::array<float, 3> boundsMin{}; ///< 元メッシュのワールド変換前に求めたローカル AABB の最小点。
    std::array<float, 3> boundsMax{}; ///< 元メッシュのワールド変換前に求めたローカル AABB の最大点。
    uint32_t clusterNodeOffsetBytes = 0; ///< blob 内のクラスター節点テーブル開始位置 [byte]。
};

/// @brief MeshletGeometryBuilder::Build へ渡す、頂点とインデックスのバイト列。
struct MeshletBuildInput {
    const uint8_t* vertexData = nullptr; ///< 頂点のバイト列。各頂点の先頭に位置の xyz 成分が並ぶ。
    size_t vertexDataBytes = 0; ///< 頂点のバイト列の長さ [byte]。
    uint32_t vertexCount = 0; ///< 頂点の数。
    uint32_t vertexStride = 0; ///< 頂点間のバイト数。12 以上かつ 4 の倍数。
    const uint8_t* indexData = nullptr; ///< リトルエンディアンの uint32 三角形インデックス列。
    size_t indexDataBytes = 0; ///< インデックス列の長さ [byte]。
    uint32_t indexCount = 0; ///< インデックス数。0 より大きい 3 の倍数。
};

/// @brief インデックス付き三角形ジオメトリを決定的な貪欲法で分割する。
class MeshletGeometryBuilder {
public:
    /// @return 安全に簡略化できないメッシュ、または詰め込み上限を超えるメッシュなら false。
    [[nodiscard]] FBZZ_GRAPHICS_API static bool BuildClusters(std::span<const Vertex> vertices,
        std::span<const uint32_t> indices, MeshletClusterData& output);
    [[nodiscard]] FBZZ_GRAPHICS_API static bool BuildClusters(std::span<const SkinnedVertex> vertices,
        std::span<const uint32_t> indices, MeshletClusterData& output);

    /// @brief 頂点 64 個・三角形 126 個以下の連続した meshlet を作る。
    /// @param[in] input 頂点とインデックスのバイト列。
    /// @param[out] outBlob 作った meshlet のブロブ。
    /// @param[out] outMeshletCount ブロブに含まれる meshlet の数。
    /// @return 不正・非有限・オーバーフロー・容量超過の入力なら false。出力は変更しない。
    /// @see https://github.com/microsoft/DirectXMesh/wiki/ComputeMeshlets «meshlet generation inputs and output streams»
    [[nodiscard]] FBZZ_GRAPHICS_API static bool Build(const MeshletBuildInput& input,
                                    std::vector<uint8_t>& outBlob,
                                    uint32_t& outMeshletCount);
};

/// @brief MeshletGeometryCache が blob を用意するときの構築元の指定。
struct MeshletPrepareRequest {
    ResourceHandle<BufferTag> vertexBuffer{}; ///< 元形状の頂点バッファ。
    ResourceHandle<BufferTag> indexBuffer{}; ///< 元形状のインデックスバッファ。
    uint32_t vertexCount = 0; ///< 元頂点の数。地形ではバッファの大きさから逆算するので 0 でよい。
    uint32_t vertexStride = 0; ///< 元頂点のレコード間隔 [byte]。
    uint32_t indexCount = 0; ///< 元インデックスの数。
    bool terrainCones = false; ///< 地形の法線コーンを格納するデータ形式で作るか。
    const MeshletClusterData* clusters = nullptr; ///< 取り込み時に作ったクラスター階層。使わないなら nullptr。
    bool paged = false; ///< ストリーミング用のページ形式を使うか。clusters が要る。
};

/// @brief 静的 meshlet blob の、ResourceManager 単位のキャッシュ。
/// @note ResourceManager が所有し、Reset では Release の後に作り直される。世代の比較は持たない。
class MeshletGeometryCache {
public:
    /// @brief 元ハンドルの世代と内容バージョンが一致する間は blob を再利用する。
    /// @param[in,out] resources 入力バッファと生成したメッシュレットデータを所有する資源管理器。キャッシュミス時に読み込みや資源の確保に使う。
    /// @param[in] request 元の頂点バッファ (Raw SRV として読み取れ、各頂点の先頭に位置の xyz 成分が並ぶ)・インデックスバッファ (CPU から読める uint32)・個数・ストライド。terrainCones は false にする (地形は PrepareTerrain を使う)。
    /// @return 入力のメタデータ・CPU シャドウ・ジオメトリ・GPU 容量のいずれかが不正なら false。出力は変更しない。
    /// @pre 呼び出し側は、GPU 変形を伴わない静的ジオメトリを選ぶこと。
    /// @note キャッシュに当たったときはミラー済みのメタデータを使い、外れたときは CPU シャドウを読む前に ResourceManager と同期する。
    /// @note キャッシュする blob は件数とバイト数の予算で制限し、最も長く使われていないものから退避する。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Prepare(ResourceManager& resources,
                               const MeshletPrepareRequest& request, MeshletGeometry& outGeometry);

    /// @brief 選択した地形トポロジーを、保守的な幾何法線コーンとともにキャッシュする。
    /// @note 元の地形頂点バッファは、位置・法線・接線・UV の 44 バイトのレイアウトを使う。
    [[nodiscard]] FBZZ_GRAPHICS_API bool PrepareTerrain(ResourceManager& resources,
                               ResourceHandle<BufferTag> vertexBuffer,
                               ResourceHandle<BufferTag> indexBuffer,
                               uint32_t indexCount, MeshletGeometry& outGeometry);

    /// @brief 解放された元ハンドルまたは blob ハンドルを使うエントリーを無効にする。
    FBZZ_GRAPHICS_API void Invalidate(ResourceRegistry& resources, ResourceHandle<BufferTag> buffer);

    /// @brief キャッシュしたすべての blob を、所有する ResourceRegistry 経由で解放する。
    FBZZ_GRAPHICS_API void Release(ResourceRegistry& resources);

private:
    [[nodiscard]] bool PrepareImpl(ResourceManager& resources, const MeshletPrepareRequest& request,
                                  MeshletGeometry& outGeometry);

    struct InputKey {
        ResourceHandle<BufferTag> vertexBuffer{}; ///< 元形状の頂点バッファを世代込みで識別する非所有ハンドル。
        ResourceHandle<BufferTag> indexBuffer{}; ///< 元形状のインデックスバッファを世代込みで識別する非所有ハンドル。
        uint32_t vertexCount = 0; ///< キャッシュ候補を構築した元頂点の数。
        uint32_t vertexStride = 0; ///< キャッシュ候補を構築した元頂点のレコード間隔 [byte]。
        uint32_t indexCount = 0; ///< キャッシュ候補を構築した元インデックスの数。
        bool terrainCones = false; ///< 地形の法線コーンを格納するデータ形式を使うかどうか。
        bool clustered = false; ///< クラスター階層を含む経路かどうか。
        bool paged = false; ///< ストリーミング用のページ形式を使うかどうか。

        /// @brief 全項目が等しいかを比較する。
        bool operator==(const InputKey&) const = default;
    };

    struct InputKeyHash {
        [[nodiscard]] FBZZ_GRAPHICS_API size_t operator()(const InputKey& key) const;
    };

    struct Entry {
        uint64_t vertexVersion = 0; ///< 項目の構築時に使った頂点バッファの内容版。
        uint64_t indexVersion = 0; ///< 項目の構築時に使ったインデックスバッファの内容版。
        uint64_t lastUseStamp = 0; ///< キャッシュの退役順に使う最終参照番号。
        size_t blobBytes = 0; ///< キャッシュ予算に計上する GPU データ容量 [byte]。
        MeshletGeometry geometry{}; ///< 頂点・インデックスの内容版が一致するときに再利用するメッシュレット情報。
        bool rejected = false; ///< 無効な入力を同じ内容版で再構築しないための拒否結果。
    };

    /// @brief 構築を始めたときの頂点・インデックスバッファの内容版。
    struct InputVersions {
        uint64_t vertex = 0; ///< 頂点バッファの内容版。
        uint64_t index = 0; ///< インデックスバッファの内容版。
    };

    /// @brief キャッシュへ登録しようとした結果。
    enum class StoreOutcome {
        Skipped, ///< 登録できなかった (解放中・別の ResourceManager・予算超過)。
        Reused, ///< すでに同じ版の結果があったので、それを使った。
        Stored, ///< 新しく登録した。
    };

    using EntryIterator = std::unordered_map<InputKey, Entry, InputKeyHash>::iterator;

    /// @name キャッシュの操作 (ロックの扱いは各関数の説明を参照)
    /// @{
    Entry* TouchMatchingEntry(const InputKey& key, const InputVersions& versions, std::vector<ResourceHandle<BufferTag>>& evicted);
    void DropEntry(EntryIterator entry, std::vector<ResourceHandle<BufferTag>>& evicted);
    bool EvictOldest(std::vector<ResourceHandle<BufferTag>>& evicted);
    [[nodiscard]] std::optional<bool> LookupCached(ResourceManager& resources, const InputKey& key,
        const InputVersions& versions, MeshletGeometry& outGeometry);
    StoreOutcome RememberRejected(ResourceManager& resources, const InputKey& key, const InputVersions& versions,
        MeshletGeometry& outGeometry);
    StoreOutcome StoreGeometry(ResourceManager& resources, const InputKey& key, const InputVersions& versions,
        const MeshletGeometry& geometry, size_t blobBytes, MeshletGeometry& outGeometry);
    /// @}

    std::unordered_map<InputKey, Entry, InputKeyHash> m_entries; ///< 入力ハンドルと形式の組でメッシュレット情報を引くキャッシュ。
    mutable std::mutex m_mutex; ///< キャッシュの検索、更新、退役処理を同期するロック。
    uint64_t m_ownerInstanceId = 0; ///< キャッシュの GPU データを所有する ResourceManager の識別番号。
    uint64_t m_useStamp = 0; ///< キャッシュ項目の参照順を示す内部の単調増加番号。
    size_t m_cachedBytes = 0; ///< キャッシュに保持中の GPU データの容量合計 [byte]。
    bool m_releasing = false; ///< 資源の一括解放中に再入する無効化処理を抑止するフラグ。
};

} // namespace fbzz::renderer
