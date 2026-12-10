/// @file    RenderWaterResources.hpp
/// @brief   水面のメッシュ・地形テクスチャ・波紋を所有する抽出用キャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/Rendering/SceneReleaseNotifier.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <Engine/Scene/Water/Surface/WaterTerrainInfo.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <array>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::asset { struct MaterialAssetAuthoring; }
namespace fbzz::renderer {
class IRenderResourceOperations;
class ResourceManager;
}

namespace fbzz::scene::water_render_detail {

/// @note dirty フラグを経由しない設定変更でも、現在の描画入力と照合する。
struct WaterMeshGeometry {
    WaterSurfaceShape surfaceShape = WaterSurfaceShape::RECTANGLE; ///< 水面の有効な形状 (矩形・スプライン等)。
    uint64_t splineSignature = 0; ///< スプライン水面の形状署名。変わると作り直す。矩形では 0。
    float splineDepthCap = 0; ///< スプライン水面の押し出し深さ [m]。buoyancyDepth の 0 以上。
    float extentX = 0, extentZ = 0; ///< 矩形水面の X 方向の広さ [m]。
    uint32_t resolutionX = 0, resolutionZ = 0, chunkCount = 0, patchResolution = 0; ///< X/Z 方向の頂点分割数、チャンク数、共有グリッド時のパッチ分割数。使わない値は 0。
    bool sharedPatchGrid = false; ///< 正規化パッチのグリッドを複数の水面で共有するか (適応 LOD または遠景海洋)。
    bool operator==(const WaterMeshGeometry&) const = default;
};

/// @note 正規化パッチは同じ持ち主 (ResourceManager) の複数の水面で共有する。
/// @note 持ち主の ReleaseResources が全キャッシュを空にしてから ResourceManager が消えるので、参照は破棄まで有効。
struct WaterPatchGrid {
    /// @param[in] resources 資源の返却先。Release で使うため、このグリッドより長く生きること。
    explicit WaterPatchGrid(renderer::ResourceManager& resources);
    WaterPatchGrid(const WaterPatchGrid&) = delete;
    ~WaterPatchGrid();

    /// @brief 持っている GPU 資源を返し、空にする。何度呼んでもよい。
    void Release();

    renderer::ResourceManager& resources; ///< 返却先。非所有。
    renderer::ResourceHandle<renderer::BufferTag> vertexBuffer; ///< 共有パッチの頂点バッファ。
    std::array<renderer::ResourceHandle<renderer::BufferTag>, 16> indexBuffers{}; ///< 分割段階ごとのインデックスバッファ。
    std::array<uint32_t, 16> indexCounts{}; ///< indexBuffers の各インデックス数。
    std::array<renderer::WaterStripIndices, 16> strips{}; ///< 分割段階ごとの境界ストリップのインデックス範囲。
    bool stripsReady = false; ///< strips と indexBuffers を作り終えたか。
};

/// @note 2・4・8・16・32・64 分割。最後の水面が手放すまでグリッドは有効。
using WaterPatchGridSlots = std::array<std::weak_ptr<WaterPatchGrid>, 6>;

struct WaterMesh {
    std::vector<renderer::RenderWaterPatch> chunks; ///< 波の変位を含める前のローカル AABB を持つ。
    std::shared_ptr<WaterPatchGrid> patchGrid; ///< この水面が参照する共有パッチグリッド。共有しない場合は null。
    std::shared_ptr<const std::vector<renderer::WaterSurfaceCluster>> surfaceClusters; ///< 表面クラスターの CPU 側配列。共有読み取り専用。
    renderer::ResourceHandle<renderer::BufferTag> surfaceClusterIndices; ///< 表面クラスターのインデックスバッファ。
    renderer::ResourceHandle<renderer::BufferTag> surfaceClusterVertices; ///< 表面クラスターの頂点バッファ。
    bool surfaceClustersAttempted = false; ///< 表面クラスターの生成を要求して構築したか。要求が後から増えたときだけ作り直すために使う。
    bool stripsReady = false; ///< 共有グリッドのストリップを参照できる状態か。
    math::Vector3 aabbMin; ///< メッシュ全体のローカル AABB の最小点 [m]。
    math::Vector3 aabbMax; ///< メッシュ全体のローカル AABB の最大点 [m]。
    WaterMeshGeometry geometry; ///< このメッシュを作った時点の形状条件。現在の設定と比べて作り直しを判断する。
};

/// @brief GPU へ上げる深度テクスチャの CPU 側の元データ。
struct WaterDepthTextureSource {
    uint32_t width = 0, height = 0; ///< 画素の幅と高さ。
    std::shared_ptr<const std::vector<uint8_t>> rgba; ///< RGBA8 の画素列。共有読み取り専用。
};

/// @brief 水面ごとの地形情報・深度テクスチャとその署名。
struct WaterTextures {
    renderer::ResourceHandle<renderer::TextureTag> terrainInfoTexture; ///< 地形情報 (深度・泡) を持つテクスチャ。
    math::Vector4 terrainInfoParams{}; ///< 地形情報テクスチャの有効フラグ・深度範囲・幅・高さ。無効なら 0。
    math::Vector4 terrainDomain{}; ///< 地形情報が覆うワールド領域。無効なら 0。
    uint64_t signature = 0; ///< 入力が変わったかを判定する署名。
    bool depthIsUniform = false; ///< 物理的な深度が一様か (HasUniformPhysicalDepth の結果)。
    bool dynamicDepth = false; ///< 深度テクスチャを書き込み可能な形で作っているか。
    bool dynamicDepthUnavailable = false; ///< 書き込み可能な深度テクスチャを作れなかったか。true なら再試行しない。
    WaterDepthTextureSource uploadedDepth; ///< 最後に GPU へ上げた深度フィールドの元データ。同一なら再アップロードしない。
    WaterTerrainInfoAtlasCache terrainAtlas; ///< 地形から焼いた情報アトラスのキャッシュ。
};

/// @brief 水面テクスチャ更新の要求。ベイク設定と変更判定用の署名を持つ。
struct WaterTextureRequest {
    WaterTerrainBakeSettings bakeSettings; ///< 地形ベイクの解像度と泡の閾値。
    uint64_t signature = 0; ///< 地形ベイクまたは深度フィールドの入力署名。WaterTextures::signature と比べて更新を判断する。
    bool canBakeTerrain = false; ///< 有効な地形入力があり、署名の計算も成功してベイクできるか。
};

/// @brief 地形情報テクスチャの元になる地形入力と、更新の要求。
struct WaterTerrainTextureSource {
    const WaterTerrainInfoInputs& terrainInputs; ///< CollectTerrainInputs が集めた地形入力。
    const WaterTextureRequest& request; ///< ResolveWaterTextureRequest の結果。
};

/// @brief テクスチャの作成先。
struct WaterTextureTarget {
    renderer::IRenderResourceOperations& factory; ///< 資源操作の直列化に使う窓口 (ExecuteResourceOperation)。
    renderer::ResourceManager& resources; ///< GPU 資源の確保先。
};

/// @note 輪の寿命と位置は WaterComponent が持つ。描画ビュー間で共有するのは焼いたテクスチャだけ。
struct WaterRippleState {
    std::vector<uint8_t> bakedPixels; ///< 波紋を焼いた画素列。
    uint32_t width = kWaterRippleTextureSize; ///< 波紋テクスチャの幅 [画素]。
    uint32_t height = kWaterRippleTextureSize; ///< 波紋テクスチャの高さ [画素]。
    renderer::ResourceHandle<renderer::TextureTag> texture; ///< 波紋を焼いた GPU テクスチャ。
    bool dirty = true; ///< 次の更新で焼き直す必要があるか。
    bool previousBakeHadRipples = false; ///< 前回の焼きに波紋が含まれていたか。最後の波紋が消えたフレームに中立値で焼き直すための印。
    uint64_t inputSignature = 0; ///< 前回焼いた入力の署名。同じなら再ベイクを省く。
    bool signatureValid = false; ///< inputSignature が有効か。
};

/// @brief 水面キャッシュの索引。Scene 世代と Entity で一意に決まる。
struct WaterCacheKey {
    uint64_t sceneGeneration = 0; ///< Scene の描画世代。
    uint32_t entityIndex = 0; ///< Entity のスロット添字。
    uint32_t entityGeneration = 0; ///< Entity の世代。再利用されたスロットと区別する。
    bool operator==(const WaterCacheKey&) const = default;
};

/// @brief WaterCacheKey を unordered 系コンテナへ入れるためのハッシュ。
struct WaterCacheKeyHash {
    size_t operator()(const WaterCacheKey& key) const
    {
        return std::hash<uint64_t>{}(key.sceneGeneration)
            ^ std::hash<uint64_t>{}((static_cast<uint64_t>(key.entityGeneration) << 32u) | key.entityIndex);
    }
};

/// @brief Scene 世代 × ResourceManager ごとの水面キャッシュ。持ち主 (実装側の WaterRenderOwner) が寿命を持つ。
/// @note Scene の解放・Entity の解放は SceneReleaseNotifier の通知、リセットは持ち主の ReleaseResources で返す。
class WaterRenderCache {
public:
    WaterRenderCache() = default;
    WaterRenderCache(const WaterRenderCache&) = delete;
    WaterRenderCache& operator=(const WaterRenderCache&) = delete;

    /// @brief Scene 世代と ResourceManager に対応するキャッシュを取得する。
    /// @param[in] scene 対象の Scene。
    /// @param[in] resources キャッシュの持ち主となる ResourceManager。
    /// @return 持ち主が寿命を持つキャッシュへの参照。
    static WaterRenderCache& Acquire(Scene& scene, renderer::ResourceManager& resources);
    /// @brief シーンを描く全 ResourceManager のキャッシュへ変更を伝える。
    static void Invalidate(const WaterCacheKey& key, bool meshDirty, bool textureDirty);

    /// @brief 持っている GPU 資源を全て返し、空にする。
    /// @param[in] resources 返却先。
    void ReleaseGpu(renderer::ResourceManager& resources);
    /// @brief Entity の水面資源を返す。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    /// @param[in] entity 解放する Entity。
    /// @param[in] kind WATER 以外は無視する。
    /// @param[in] resources 返却先。
    void OnEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind,
        renderer::ResourceManager& resources);

    /// @brief 水域が削除されたか、ゾーンに属する水面の専用 GPU 資源を返す。
    /// @param[in] scene 水面コンポーネントの有無を調べる Scene。
    /// @param[in] resources 返却先。
    void ReleaseUnavailableBodies(Scene& scene, renderer::ResourceManager& resources);
    /// @brief 地形ベイクの入力を集める。抽出中だけ Terrain を借用する。
    /// @param[in] scene 地形を持つ Scene。
    /// @param[out] terrainInputs 集めた入力。
    /// @return 有効な入力を集められたら true。
    [[nodiscard]] bool CollectTerrainInputs(Scene& scene, WaterTerrainInfoInputs& terrainInputs);
    /// @brief 水面メッシュが未作成・dirty・形状変更のとき作り直す。
    /// @param[in] key 水面の索引。
    /// @param[in,out] water 作り直したら meshDirty を下ろし foamDirty を立てる。
    /// @param[in] resources GPU 資源の確保先。
    /// @param[in] buildSurfaceClusters 表面クラスターも作るか。
    void PrepareMesh(const WaterCacheKey& key, WaterComponent& water, renderer::ResourceManager& resources,
        bool buildSurfaceClusters);
    /// @brief 署名が変わった・dirty・未作成のとき地形情報テクスチャを更新する。
    /// @param[in] key 水面の索引。
    /// @param[in,out] water 更新したら texDirty と foamDirty を下ろす。
    /// @param[in] transform 水面のワールド姿勢。
    /// @param[in] source 地形入力と ResolveWaterTextureRequest の結果。
    /// @param[in] target テクスチャの作成先。
    void PrepareTerrainTextures(const WaterCacheKey& key, WaterComponent& water, const Transform& transform,
        const WaterTerrainTextureSource& source, const WaterTextureTarget& target);
    /// @brief 波紋テクスチャを必要なときだけ焼き直し、状態を返す。
    /// @param[in] key 水面の索引。
    /// @param[in] water 波紋の元データを持つ水面。
    /// @param[in] transform 水面のワールド姿勢。
    /// @param[in] resources GPU 資源の確保先。
    /// @return キャッシュ内の状態への参照。次のキャッシュ更新まで有効。
    const WaterRippleState& PrepareRipples(const WaterCacheKey& key, const WaterComponent& water,
        const Transform& transform, renderer::ResourceManager& resources);

    /// @brief 作成済みのメッシュを返す。未作成の key は std::out_of_range。
    WaterMesh& MeshFor(const WaterCacheKey& key) { return m_meshes.at(key); }
    /// @brief 作成済みの地形テクスチャを返す。未作成の key は std::out_of_range。
    const WaterTextures& TerrainTexturesFor(const WaterCacheKey& key) const { return m_textures.at(key); }
    /// @brief 見た目マテリアルを返す。無ければ既定値で作る。
    renderer::Material& AppearanceFor(const WaterCacheKey& key) { return m_appearances[key]; }

private:
    template<class Erase>
    void ReleaseEntries(renderer::ResourceManager& resources, Erase erase);

    std::unordered_map<WaterCacheKey, WaterMesh, WaterCacheKeyHash> m_meshes; ///< 水面ごとのメッシュ。
    WaterPatchGridSlots m_patchGrids; ///< 正規化パッチのグリッド。弱参照で、最後の水面が手放すと破棄される。
    std::unordered_map<WaterCacheKey, WaterTextures, WaterCacheKeyHash> m_textures; ///< 水面ごとの地形情報・深度テクスチャ。
    std::unordered_map<WaterCacheKey, renderer::Material, WaterCacheKeyHash> m_appearances; ///< 水面ごとの見た目マテリアル。
    std::unordered_map<WaterCacheKey, WaterRippleState, WaterCacheKeyHash> m_ripples; ///< 水面ごとの波紋テクスチャ状態。
    std::unordered_map<uint64_t, WaterTerrainInfoCache> m_terrainInfo; ///< Scene 世代ごとの地形情報の収集キャッシュ。
    std::unordered_set<WaterCacheKey, WaterCacheKeyHash> m_dirtyMeshes; ///< メッシュの作り直しが必要な水面。
    std::unordered_set<WaterCacheKey, WaterCacheKeyHash> m_dirtyTextures; ///< テクスチャの作り直しが必要な水面。
};

/// @brief 分割数・チャンク数・広さ・LOD パッチ分割を許容範囲へ丸める。
/// @param[in,out] water 丸める対象。
/// @param[in] splineSurface true なら広さは丸めない (スプラインが決める)。
void NormalizeWaterMeshSettings(WaterComponent& water, bool splineSurface);
/// @brief 現在の設定からメッシュ形状の条件を求める。キャッシュ済みの条件との比較に使う。
/// @param[in] water 対象の水面。
[[nodiscard]] WaterMeshGeometry ResolveWaterMeshGeometry(const WaterComponent& water);
/// @brief 波の変位が AABB からはみ出す量を求める。
/// @param[in] water 波の設定を持つ水面。
/// @param[in] horizonSurface 地平線まで広がる水面か。
[[nodiscard]] renderer::WaterWaveMargin ComputeWaveMargin(const WaterComponent& water, bool horizonSurface);
/// @brief メッシュが持つ GPU 資源を返す。
/// @param[in,out] mesh 返却後は空になる。
/// @param[in] resources 返却先。
void ReleaseWaterMesh(WaterMesh& mesh, renderer::ResourceManager& resources);
/// @brief 水面メッシュを作る。共有グリッドを使う場合は patchGridSlots から取得または作成する。
/// @param[in] water 形状の元になる水面。
/// @param[in,out] mesh 作り直す対象。
/// @param[in,out] patchGridSlots 共有パッチグリッドの置き場。
/// @param[in] resources GPU 資源の確保先。
/// @param[in] buildSurfaceClusters 表面クラスターも作るか。
void BuildWaterMesh(const WaterComponent& water, WaterMesh& mesh, WaterPatchGridSlots& patchGridSlots,
    renderer::ResourceManager& resources, bool buildSurfaceClusters);
/// @brief メッシュ情報を描画入力へ写す。
/// @param[out] input 書き込む描画入力。
/// @param[in] water 元の水面。
/// @param[in] mesh 写すメッシュ。
/// @param[in] splineSurface スプライン水面か。
/// @param[in] horizonSurface 地平線まで広がる水面か。
/// @param[in] buildSurfaceClusters 表面クラスターを描画入力へ含めるか。
void PopulateWaterGeometry(renderer::RenderWaterInput& input, const WaterComponent& water,
    const WaterMesh& mesh, bool splineSurface, bool horizonSurface, bool buildSurfaceClusters);
/// @brief 共有グリッドの境界ストリップ用バッファを用意する。
/// @param[in] water 対象の水面。
/// @param[in,out] mesh 更新するメッシュ。
/// @param[in] resources GPU 資源の確保先。
void PrepareWaterStripBuffers(const WaterComponent& water, WaterMesh& mesh, renderer::ResourceManager& resources);

/// @brief テクスチャ更新の要求と署名を求める。署名が前回と同じなら更新を省ける。
/// @param[in] water 対象の水面。
/// @param[in] transform 水面のワールド姿勢。
/// @param[in] terrainInputs 地形入力。
/// @param[in] validTerrainInputs terrainInputs が有効か。
/// @param[in] material 泡の閾値などを読むマテリアル。null なら既定値。
[[nodiscard]] WaterTextureRequest ResolveWaterTextureRequest(const WaterComponent& water, const Transform& transform,
    const WaterTerrainInfoInputs& terrainInputs, bool validTerrainInputs, const asset::MaterialAssetAuthoring* material);
/// @brief 深度フィールドまたは地形ベイクから地形情報テクスチャを更新する。
/// @param[in,out] textures 更新する対象。
/// @param[in] water 対象の水面。
/// @param[in] transform 水面のワールド姿勢。
/// @param[in] source 地形入力と ResolveWaterTextureRequest の結果。
/// @param[in] replaceTexture true なら既存テクスチャを作り直す。
/// @param[in] target テクスチャの作成先。
void UpdateWaterTextures(WaterTextures& textures, const WaterComponent& water, const Transform& transform,
    const WaterTerrainTextureSource& source, bool replaceTexture, const WaterTextureTarget& target);
/// @brief 波紋を焼き直す。入力署名が前回と同じで有効なテクスチャがあれば何もしない。
/// @param[in,out] state 更新する状態。
/// @param[in] water 波紋の元データを持つ水面。
/// @param[in] transform 水面のワールド姿勢。
/// @param[in] resources GPU 資源の確保先。
void UpdateRippleState(WaterRippleState& state, const WaterComponent& water,
    const Transform& transform, renderer::ResourceManager& resources);

} // namespace fbzz::scene::water_render_detail
