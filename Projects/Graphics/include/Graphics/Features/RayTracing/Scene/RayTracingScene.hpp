/// @file    RayTracingScene.hpp
/// @brief   シーン単位の加速構造 (BLAS・TLAS) とヒット表・材質表の持ち主。フレーム × 対象集合ごとに 1 回だけ準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 構築は描画グラフのパス (RayBlasBuildPass・RayTlasBuildPass) が行う。準備は構築を予約するだけ。
/// @see Docs/design/RayTracing.md シーン単位の持ち主 (RayTracingScene)
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayScene.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/RHI/Platform/GraphicsCapabilities.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <deque>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class RenderPipeline;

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

/// @brief TLAS と表を使う側。同じフレームに共存する別の探索規則が、互いの TLAS・表を退役させないよう分ける。
enum class RaySceneUse : uint8_t {
    BUILT_IN, ///< エンジンの効果 (交差診断・反射・パストレース)。
    PROJECT   ///< プロジェクト (ゲーム側) のレイ照会。
};

/// @brief 対象集合を集める規則。BuildRayScene の収集の選択肢 (RaySceneBuildOptions) と 1 対 1 に対応する。
enum class RaySceneRule : uint8_t {
    OPAQUE_SURFACES,   ///< 中実誘電体を集めない (交差診断)。
    SOLID_DIELECTRICS, ///< 対応済みの中実誘電体も集める (反射・パストレース・プロジェクトの照会)。
    HYBRID_CANDIDATES, ///< 中実誘電体を集め、Hybrid の候補と裏面カリングの規則を使う (ガラスのある反射)。
};

/// @param[in] layerMask 収集する Engine レイヤーのビット集合。
/// @param[in] rule 集める規則。
/// @return BuildRayScene へ渡す収集の選択肢。
[[nodiscard]] FBZZ_GRAPHICS_API RaySceneBuildOptions MakeRaySceneBuildOptions(uint32_t layerMask, RaySceneRule rule);

/// @brief フレームの準備で 1 回だけ作る対象集合の鍵。同じ鍵の要求は、同じフレームの別のビュー・別の効果でも同じ結果を返す。
struct RaySceneRequest {
    uint32_t layerMask = UINT32_MAX; ///< 収集する Engine レイヤーのビット集合 (ビューの描画を許すレイヤー)。
    RaySceneRule rule = RaySceneRule::OPAQUE_SURFACES; ///< 集める規則。
    RaySceneUse use = RaySceneUse::BUILT_IN; ///< TLAS と表を使う側。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RaySceneRequest&) const = default;
};

/// @brief 形状 1 つの BLAS と、その構築が読む頂点・インデックスのバッファ。
struct RayBottomLevel {
    ResourceHandle<AccelerationStructureTag> handle; ///< 形状の BLAS (持ち主が退役を管理する非所有ハンドル)。
    ResourceHandle<BufferTag> vertices; ///< 構築が読む頂点バッファ。
    ResourceHandle<BufferTag> indices; ///< 構築が読むインデックスバッファ。インデックスの無い形状は空。
};

/// @note 非所有の公開結果。次のフレームの準備まで CPU で参照し、GPU 退役は ResourceManager が保護する。
struct RaySceneGpu {
    ResourceHandle<AccelerationStructureTag> topLevel; ///< 収集済みインスタンスを交差判定する TLAS の非所有ハンドル。
    ResourceHandle<StructuredBufferTag> hitRecords; ///< 密な InstanceID でヒット情報を参照する GPU 表。
    ResourceHandle<StructuredBufferTag> surfaceMaterials; ///< 密な InstanceID で表面材質を参照する GPU 表。
    std::vector<ResourceHandle<BufferTag>> readBuffers; ///< レイ交差の結果から参照する元の頂点・添字バッファ。
    std::vector<ResourceHandle<TextureTag>> readTextures; ///< レイの表面材質評価で参照するテクスチャの列。
    std::vector<RayBottomLevel> bottomLevels; ///< 形状ごとの BLAS と構築入力。添字は RayScene::geometries と同じ。TLAS の構築が読む。
    uint32_t instanceCount = 0; ///< 公開した TLAS とレコード表のインスタンス数。
    uint32_t builtBottomLevels = 0; ///< 今回の準備で新たに構築を予約した BLAS 数。
    bool builtTopLevel = false; ///< 今回の準備で新たに TLAS の構築を予約したか。
    bool ready = false; ///< この対象集合の TLAS と GPU 表を同じ版で参照できるか。構築は描画グラフのパスが TRACE_READ の前に行う。
    /// @note True only for the submitted Hybrid candidate/culling policy; a manually assembled scene defaults to conservative queries.
    bool hybridCandidatePolicy = false; ///< Hybrid 固有のレイ候補・裏面カリングの契約で公開したか。
};

/// @brief シーン単位の準備 (BLAS・TLAS・ヒット表・材質表) が読む、ビューに依存しない値の束。
/// @note ビューの寸法・カメラ・設定を持たない。同じフレームのどのビューから作っても同じ値になる。
struct RaySceneDevice {
    /// @param[in] core ビューの共通部分。資源の管理器・能力・フレーム番号・実験機能の許可だけを写す。
    explicit RaySceneDevice(const ViewCore& core)
        : resources(core.Resources()), capabilities(core.Info().GetCapabilities()),
          frameStamp(core.PassInputs().frameStamp), experimentalFeaturesEnabled(core.PassInputs().experimentalFeaturesEnabled) {}

    ResourceManager& resources; ///< GPU 資源を作成・解決する管理器。呼び出し元所有。
    GraphicsCapabilities capabilities; ///< RayQuery と bindless が使えるか。作ったときのデバイスの能力。
    uint64_t frameStamp = 0; ///< 今回の資源フレーム番号。フレームの準備の区切りと、古い BLAS・TLAS の退役の判定に使う。
    bool experimentalFeaturesEnabled = false; ///< ホストがこのセッションで実験機能を許可したか。許可が無ければ何も作らない。
};

/// @brief シーン単位の加速構造と表の持ち主。ResourceManager ごとに 1 つ (AcquireOwnedSystem)。
/// @note フレームの準備 (FrameScene・FrameGpu) は、フレーム × 要求 (レイヤー集合・規則・使う側) ごとに 1 回だけ BuildRayScene と準備を行う。
/// @note 新しい AS は構築を予約するだけ。最初にその TLAS を取り込むビューのグラフへ構築のパスを足す (AddPendingBuilds)。
/// @note 異なる Manager / device へ持ち越さない。静的な形状は RayGeometryKey の等値で BLAS を共有する。
class RayTracingScene final : public IGpuResourceOwner {
public:
    /// @brief 作るものは無い。AS と表はフレームの準備が必要な分だけ作る。
    void CreateResources([[maybe_unused]] ResourceManager& resources) override {}

    /// @brief すべての BLAS・TLAS・表を返し、フレームの準備結果と構築の予約を捨てる。何度呼んでも安全。
    /// @param[in,out] resources 資源の管理器。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;

    /// @brief フレームの準備の段。フレーム番号が変わったら前フレームの準備結果を捨て、しばらく使われていない AS と表を退役させる。
    /// @param[in] device 資源の管理器とフレーム番号。
    /// @note 同じフレームで何度呼んでも 2 回目からは何もしない。FrameScene・FrameGpu も最初に呼ぶ。
    FBZZ_GRAPHICS_API void BeginFrame(const RaySceneDevice& device);

    /// @brief このフレームの対象集合 (CPU) を返す。フレーム × 要求ごとに 1 回だけ BuildRayScene を走らせる。
    /// @param[in] device 資源の管理器とフレーム番号。
    /// @param[in] inputs 抽出済みの描画入力。同じフレーム・同じシーン世代なら、どのビューの入力でも同じ集合になる前提。
    /// @param[in] request レイヤー集合・規則・使う側。
    /// @return 準備結果の対象集合。次のフレームの BeginFrame (または ReleaseResources) まで有効。
    [[nodiscard]] FBZZ_GRAPHICS_API const RayScene& FrameScene(const RaySceneDevice& device, const RenderInputs& inputs,
        const RaySceneRequest& request);

    /// @brief このフレームの TLAS と表を返す。フレーム × 要求ごとに 1 回だけ準備 (Prepare) する。
    /// @param[in] device 資源の管理器・能力・フレーム番号・実験機能の許可。
    /// @param[in] inputs 抽出済みの描画入力。
    /// @param[in] request レイヤー集合・規則・使う側。
    /// @return 準備結果。次のフレームの BeginFrame (または ReleaseResources) まで有効。失敗したフレームは ready=false を返し続ける。
    [[nodiscard]] FBZZ_GRAPHICS_API const RaySceneGpu& FrameGpu(const RaySceneDevice& device, const RenderInputs& inputs,
        const RaySceneRequest& request);

    /// @brief 対象集合 1 つの BLAS・TLAS・表を版つきのキャッシュから用意する (フレームの準備の中身)。
    /// @note 新しい AS は構築を予約するだけで、まだ構築しない。表と TLAS の入力はそれぞれ独立に照合し、失敗した準備は以前のハンドルを今の結果として公開しない。
    /// @param[in] scene 抽出済みの対象集合。
    /// @param[in] device 資源の管理器・能力・フレーム番号・実験機能の許可。
    /// @param[in] use 同じフレームに共存する別の探索規則が TLAS・表を退役させないようにする用途。
    /// @return 実験機能の許可・RayQuery の能力・シーンの世代のどれかが欠ければ空 (ready=false)。
    [[nodiscard]] FBZZ_GRAPHICS_API RaySceneGpu Prepare(const RayScene& scene, const RaySceneDevice& device,
        RaySceneUse use = RaySceneUse::BUILT_IN);

    /// @brief 予約された BLAS・TLAS の構築を、TLAS を取り込むビューのグラフへパスとして足す。予約が無ければ何もしない。
    /// @param[in,out] pipeline 取り込むビューのグラフ。TLAS は呼び出し側が topLevelId で宣言しておくこと。
    /// @param[in] resources 構築入力のバッファの大きさを引く管理器。
    /// @param[in] gpu 取り込む準備結果。
    /// @param[in] topLevelId ビューが TRACE_READ で読む TLAS の ID。構築のパスはこの ID を AS_WRITE で書く。
    /// @note 足したパスはグラフが実行されれば構築する。予約は足した時点で消すので、同じフレームの後のビューは構築済みの TLAS を読むだけになる。
    FBZZ_GRAPHICS_API void AddPendingBuilds(RenderPipeline& pipeline, ResourceManager& resources, const RaySceneGpu& gpu,
        GraphAccelId topLevelId);

    /// @brief しばらく (2 フレームより長く) 使われていない TLAS・表・BLAS を退役させる。
    /// @param[in,out] resources 資源の管理器。
    /// @param[in] frameStamp 今回の資源フレーム番号。
    FBZZ_GRAPHICS_API void Trim(ResourceManager& resources, uint64_t frameStamp);

    /// @return キャッシュしている BLAS の数。
    [[nodiscard]] uint32_t BottomLevelCount() const { return static_cast<uint32_t>(m_geometry.size()); }

private:
    struct GeometryEntry {
        ResourceHandle<AccelerationStructureTag> handle; ///< このキャッシュが退役を管理する BLAS のハンドル。
        uint64_t lastUse = 0; ///< この BLAS を最後に使用した描画フレーム番号。
    };
    struct SceneEntry {
        uint64_t sceneGeneration = 0; ///< この TLAS を構築したシーンの世代。
        uint32_t layerMask = 0; ///< この TLAS に収集した Engine レイヤーのビット集合。
        RaySceneUse use = RaySceneUse::BUILT_IN; ///< TLAS と照会表を利用するパスの用途。
        bool allowSolidDielectrics = false; ///< 中実誘電体も集めた集合か (規則の一部)。
        bool hybridCandidatePolicy = false; ///< Hybrid の候補規則で集めた集合か (規則の一部)。
        std::vector<RayInstance> instances; ///< TLAS の再利用可否を照合するインスタンス入力。
        std::vector<RayHitRecord> records; ///< ヒット表の内容更新を判定する CPU 側レコード。
        std::vector<RaySurfaceRecord> surfaces; ///< 材質表の内容更新を判定する CPU 側レコード。
        RaySceneGpu gpu; ///< このキャッシュが保持する TLAS と表の GPU 公開結果。
        uint64_t lastUse = 0; ///< この TLAS と表を最後に使用した描画フレーム番号。
    };
    struct FrameEntry {
        RaySceneRequest request; ///< 準備の鍵 (レイヤー集合・規則・使う側)。
        uint64_t sceneGeneration = 0; ///< 集合を集めたシーンの世代。別のシーンは別の準備にする。
        RayScene scene; ///< このフレームに集めた対象集合。
        bool gpuPrepared = false; ///< このフレームに TLAS と表の準備を済ませたか (失敗も含む)。
        RaySceneGpu gpu; ///< このフレームの TLAS と表。gpuPrepared のときだけ意味を持つ。
    };
    struct PrepareState; ///< Prepare 1 回分の作業状態。定義は .cpp にある。

    /// @brief 要求に合うこのフレームの準備結果を探し、無ければ対象集合を集めて作る。
    /// @param[in] device 資源の管理器とフレーム番号。
    /// @param[in] inputs 抽出済みの描画入力。
    /// @param[in] request レイヤー集合・規則・使う側。
    /// @return このフレームの準備結果。
    FrameEntry& FindOrCollect(const RaySceneDevice& device, const RenderInputs& inputs, const RaySceneRequest& request);
    /// @param[in] resources 資源の管理器。
    /// @param[in] handle 確かめる AS。
    /// @return 生きていて、構築済みか構築を予約中なら true。構築に失敗した AS は false (作り直す)。
    [[nodiscard]] bool IsUsable(ResourceManager& resources, ResourceHandle<AccelerationStructureTag> handle) const;
    /// @param[in] handle 確かめる AS。
    /// @return 構築を予約中で、まだどのグラフにも足していなければ true。
    [[nodiscard]] bool IsPending(ResourceHandle<AccelerationStructureTag> handle) const;
    /// @brief 構築の予約を 1 つ消す。
    /// @param[in] handle 予約を消す AS。
    /// @return 予約があって消したら true。
    bool TakePending(ResourceHandle<AccelerationStructureTag> handle);
    /// @brief 失敗した準備の今回確保分だけを退役し、空の結果を返す。
    /// @param[in,out] state 準備の作業状態。
    RaySceneGpu AbandonPrepare(PrepareState& state);
    /// @brief 形状ごとに入力を検証し、BLAS を再利用または新規作成して構築を予約する。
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
    /// @brief TLAS を再利用または新規作成して構築を予約する。
    /// @param[in,out] state 準備の作業状態。
    /// @return 失敗したら false。
    bool PrepareTopLevel(PrepareState& state);
    /// @brief 成功した準備の結果をシーンのキャッシュへ公開し、置き換えた古い資源を退役する。
    /// @param[in,out] state 準備の作業状態。
    void PublishScene(PrepareState& state);

    std::unordered_map<RayGeometryKey, GeometryEntry, RayGeometryKeyHash> m_geometry; ///< 形状キーごとに再利用・退役する BLAS。
    std::vector<SceneEntry> m_scenes; ///< 対象シーン・レイヤー集合・規則・用途ごとに保持する TLAS・表のキャッシュ。
    std::vector<ResourceHandle<AccelerationStructureTag>> m_pendingBuilds; ///< 構築を予約し、まだどのグラフにも足していない AS。
    std::deque<FrameEntry> m_frame; ///< このフレームの準備結果。deque なので要素への参照は追加で動かない。
    uint64_t m_frameStamp = 0; ///< m_frame を作ったフレーム番号。
    bool m_frameStarted = false; ///< BeginFrame を一度でも呼んだか (フレーム番号 0 も区切りとして扱うため)。
};

} // namespace fbzz::renderer
