/// @file    RayGeometryCache.hpp
/// @brief   静的 BLAS と対象集合別 TLAS・ヒット表を同じ版で公開する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayScene.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/RHI/IRayTracingDevice.hpp>
#include <Graphics/RHI/Platform/GraphicsCapabilities.hpp>
#include <functional>

namespace fbzz::renderer {

/// @note LAYOUT: RayDebug.cs.hlsl の RayHitRecord と一致させる。
struct RayHitRecord {
    uint32_t vertexSrv = UINT32_MAX; ///< 元の頂点列を読む bindless SRV 添字。未割り当ては `UINT32_MAX`。
    uint32_t indexSrv = UINT32_MAX; ///< 元のインデックス列を読む bindless SRV 添字。非インデックス形状は `UINT32_MAX`。
    uint32_t vertexStride = 0; ///< 元頂点レコードの間隔 [byte]。
    uint32_t positionOffset = 0; ///< 頂点レコード内のローカル位置までのオフセット [byte]。
    uint32_t firstVertex = 0; ///< 元頂点列でこの形状が始まる頂点添字。
    uint32_t firstIndex = 0; ///< 元インデックス列でこの形状が始まる添字。
    uint32_t indexCount = 0; ///< この形状のインデックス数。
    uint32_t vertexCount = 0; ///< この形状が参照できる頂点の数。
    uint32_t objectIndex = 0; ///< ヒットしたオブジェクトの Entity ID の添字部。
    uint32_t objectGeneration = 0; ///< ヒットしたオブジェクトの Entity ID の世代部。
    uint32_t sceneGenerationLow = 0; ///< ヒット元シーンを識別する世代番号の下位 32 bit。
    uint32_t sceneGenerationHigh = 0; ///< ヒット元シーンを識別する世代番号の上位 32 bit。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RayHitRecord&) const = default;
};
static_assert(sizeof(RayHitRecord) == 48);

enum class RaySceneUse : uint8_t {
    BUILT_IN,
    PROJECT
};

/// @note 非所有の公開結果。次の Prepare / Release まで CPU で参照し、GPU 退役は ResourceManager が保護する。
struct RaySceneGpu {
    ResourceHandle<AccelerationStructureTag> topLevel; ///< 収集済みインスタンスを交差判定する構築済み TLAS の非所有ハンドル。
    ResourceHandle<StructuredBufferTag> hitRecords; ///< 密な InstanceID でヒット情報を参照する GPU 表。
    ResourceHandle<StructuredBufferTag> surfaceMaterials; ///< 密な InstanceID で表面材質を参照する GPU 表。
    std::vector<ResourceHandle<BufferTag>> readBuffers; ///< レイ交差の結果から参照する元の頂点・添字バッファ。
    std::vector<ResourceHandle<TextureTag>> readTextures; ///< レイの表面材質評価で参照するテクスチャの列。
    uint32_t instanceCount = 0; ///< 公開した TLAS とレコード表のインスタンス数。
    uint32_t builtBottomLevels = 0; ///< 今回の準備で新たに構築を記録した BLAS 数。
    bool builtTopLevel = false; ///< 今回の準備で新たに TLAS 構築を記録したか。
    bool ready = false; ///< この対象集合の TLAS と GPU 表を同じ版で参照できるか。
    /// @note True only for the submitted Hybrid candidate/culling policy; a manually assembled scene defaults to conservative queries.
    bool hybridCandidatePolicy = false; ///< Hybrid 固有のレイ候補・裏面カリングの契約で公開したか。
};

/// @brief 加速構造の構築を記録したグラフを、このフレームの DIRECT キューで今すぐ実行する窓口。
/// @note 引数は構築のグラフと、ビューの GPU 計測の区間で囲むか。戻り値は実行に成功したか。
/// @note 構築はまだビューの準備の途中で走るので、実行に要るビューの入力は窓口を作る側 (拡張のフック) だけが持つ。RT-1 で構築を描画グラフのパスへ移したら消す。
using RayBuildGraphRunner = std::function<bool(RenderPipeline& graph, bool measureGpu)>;

/// @brief シーン単位の準備 (BLAS・TLAS・ヒット表・材質表・共有シェーダー) が使う、ビューに依存しない窓口と値の束。
/// @note ビューの寸法・カメラ・設定を持たない。同じフレームのどのビューから作っても同じ値になる。
/// @note 今はビューの準備の中で作る。RT-1 でフレーム単位の段から作る形へ移す。
struct RaySceneDevice {
    /// @param[in] core ビューの共通部分。資源の管理器・加速構造の窓口・能力・フレーム番号・実験機能の許可だけを写す。
    /// @param[in] runBuildGraph 構築のグラフを実行する窓口。
    RaySceneDevice(const ViewCore& core, RayBuildGraphRunner runBuildGraph)
        : resources(core.Resources()), rayTracing(core.RayTracing()), capabilities(core.Info().GetCapabilities()),
          frameStamp(core.PassInputs().frameStamp), experimentalFeaturesEnabled(core.PassInputs().experimentalFeaturesEnabled),
          runBuildGraph(std::move(runBuildGraph)) {}

    ResourceManager& resources; ///< GPU 資源を作成・解決する管理器。呼び出し元所有。
    IRayTracingDevice& rayTracing; ///< BLAS・TLAS の構築を記録する窓口。呼び出し元所有。
    GraphicsCapabilities capabilities; ///< RayQuery と bindless が使えるか。作ったときのデバイスの能力。
    uint64_t frameStamp = 0; ///< 今回の資源フレーム番号。しばらく使われていない BLAS・TLAS を退役させる判定に使う。
    bool experimentalFeaturesEnabled = false; ///< ホストがこのセッションで実験機能を許可したか。許可が無ければ何も作らない。
    RayBuildGraphRunner runBuildGraph; ///< 構築のグラフを DIRECT キューで実行する窓口。
};

/// @note ResourceManager::Rendering の共有状態に置く。異なる Manager / device へ持ち越さない。
/// @note 版の不一致は旧 TLAS へ復帰せず失敗する。静的 geometry は full key の等値で共有する。
class RayGeometryCache {
public:
    /// @pre フレーム内の DIRECT queue で、compute batch / 非同期区間の外から呼ぶ。
    /// @note 需要のあるビューだけが呼ぶ。新規 AS は共有準備 graph を実行してから公開する。
    /// @note TLAS inputs and each immutable table are compared independently; failed preparation never publishes prior handles as current.
    /// @param[in] scene 抽出済みの対象集合。
    /// @param[in] device 資源の管理器・加速構造の窓口・能力・フレーム番号と、構築のグラフを実行する窓口。
    /// @param[in] use 同じグラフに共存する別の探索規則が TLAS・表を退役させないようにする用途。
    /// @return 実験機能の許可・RayQuery の能力・シーンの世代のどれかが欠ければ空 (ready=false)。
    [[nodiscard]] FBZZ_GRAPHICS_API RaySceneGpu Prepare(const RayScene& scene, const RaySceneDevice& device,
        RaySceneUse use = RaySceneUse::BUILT_IN);
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);
    void Trim(ResourceManager& resources, uint64_t frameStamp) { Prune(resources, frameStamp); }
    [[nodiscard]] uint32_t BottomLevelCount() const { return static_cast<uint32_t>(m_geometry.size()); }
private:
    struct GeometryEntry {
        RayGeometryKey key; ///< 既存 BLAS を再利用できる頂点・添字・被覆入力を照合するキー。
        ResourceHandle<AccelerationStructureTag> handle; ///< このキャッシュが退役を管理する BLAS のハンドル。
        uint64_t lastUse = 0; ///< この BLAS を最後に使用した描画フレーム番号。
    };
    struct SceneEntry {
        uint64_t sceneGeneration = 0; ///< この TLAS を構築したシーンの世代。
        uint32_t layerMask = 0; ///< この TLAS に収集した Engine レイヤーのビット集合。
        RaySceneUse use = RaySceneUse::BUILT_IN; ///< TLAS と照会表を利用するパスの用途。
        std::vector<RayInstance> instances; ///< TLAS の再利用可否を照合するインスタンス入力。
        std::vector<RayHitRecord> records; ///< ヒット表の内容更新を判定する CPU 側レコード。
        std::vector<RaySurfaceRecord> surfaces; ///< 材質表の内容更新を判定する CPU 側レコード。
        RaySceneGpu gpu; ///< このキャッシュが保持する TLAS と表の GPU 公開結果。
        uint64_t lastUse = 0; ///< この TLAS と表を最後に使用した描画フレーム番号。
    };
    struct PrepareState; ///< Prepare 1 回分の作業状態。定義は .cpp にある。
    /// @brief 失敗した準備の今回確保分だけを退役し、空の結果を返す。
    /// @param[in,out] state 準備の作業状態。
    RaySceneGpu AbandonPrepare(PrepareState& state);
    /// @brief 形状ごとに入力を検証し、BLAS を再利用または新規作成して構築を記録する。
    /// @param[in,out] state 準備の作業状態。
    /// @return 失敗したら false。
    bool PrepareBottomLevels(PrepareState& state);
    /// @brief インスタンスごとに TLAS 入力・ヒット表・材質表の CPU レコードを組み立てる。
    /// @param[in,out] state 準備の作業状態。
    /// @return 失敗したら false。
    bool BuildInstanceRecords(PrepareState& state);
    /// @brief 既存エントリと照合し、ヒット表と材質表を再利用または新規作成する。
    /// @param[in,out] state 準備の作業状態。
    /// @return 表が使えなければ false。
    bool PrepareTables(PrepareState& state);
    /// @brief TLAS を再利用または新規作成し、必要なら準備グラフを実行して構築する。
    /// @param[in,out] state 準備の作業状態。
    /// @return 失敗したら false。
    bool BuildTopLevel(PrepareState& state);
    /// @brief 成功した準備の結果をシーンのキャッシュへ公開し、置き換えた古い資源を退役する。
    /// @param[in,out] state 準備の作業状態。
    void PublishScene(PrepareState& state);
    FBZZ_GRAPHICS_API void Prune(ResourceManager& resources, uint64_t frameStamp);
    std::vector<GeometryEntry> m_geometry; ///< 形状キーごとに再利用・退役する BLAS のキャッシュ。
    std::vector<SceneEntry> m_scenes; ///< 対象シーンとレイヤー集合ごとに保持する TLAS・表のキャッシュ。
    RenderPipeline m_preparation; ///< BLAS と TLAS の構築を直接キューへ記録する準備パイプライン。
};

} // namespace fbzz::renderer
