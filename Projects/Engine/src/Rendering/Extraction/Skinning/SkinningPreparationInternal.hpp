/// @file    SkinningPreparationInternal.hpp
/// @brief   スキニング要求の準備を担う翻訳単位が共有する、入力・パス状態・段階関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SkinningRequestPreparation.cpp の匿名名前空間と ExecuteSkinningComputePass にあった定義を、役割ごとの翻訳単位から読めるよう移した。振る舞いは変えていない。
/// @note この翻訳単位群の外へは公開しない。公開する窓口は SceneGeometryPasses.hpp の ExecuteSkinningComputePass。
/// @note 段階関数の定義は役割ごとの翻訳単位に置く。収集は SkinningRendererCollection.cpp、署名の照合は SkinningSignature.cpp、
///       チケットと所有バッチは SkinningTicketSubmission.cpp、要求と出力の構築は SkinningRequestBuilding.cpp、入口は SkinningRequestPreparation.cpp。
/// @note 設計は Docs/design/graphics-library.md の Extraction/Skinning と Docs/design/gpu-skinning-demand.md を参照。
#pragma once
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include "../../../Scene/Systems/Animation/AnimationWorkTrace.hpp"
#include "BoneBakeSkinning.hpp"
#include "SkinningComputeCache.hpp"
#include "SkinningOutputDemand.hpp"
#include "SkinningPreparedOutput.hpp"
#include "SkinningSignatureScratch.hpp"
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/BufferReadScope.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::asset {
struct BakedBoneAnimation;
struct Model;
}

namespace fbzz::scene::skinning_preparation_detail {

/// @brief スキニング要求の準備が読み書きする入力。RenderViewInputs から必要な参照だけを切り出す。
/// @note 準備の内部関数はこの構造体を受け取り、RenderViewInputs を直接は受け取らない。
/// @note legacyContext は、引数に RenderViewInputs を要求する既存 API の呼び出し専用。直接のフィールド参照には使わない。
struct SkinningPreparationInputs {
    Scene& scene; ///< スキン付き Renderer と Animator を列挙する Scene の非所有参照。
    renderer::IRenderer& renderer; ///< GPU 計測の記録先・準備済みスキニングの backend 照合に使う描画デバイスの非所有参照。パス文脈ではなく ExecuteSkinningComputePass の引数から渡る。
    renderer::ResourceManager& resources; ///< 出力バッファの確保・照会を行う資源管理者の非所有参照。
    const renderer::SkinningComputeResources& skinning; ///< スキニング用シェーダーと定数バッファを持つ持ち主の非所有参照。
    std::vector<renderer::RenderSkinningInput>& requests; ///< Graphics が実行するスキニング要求の出力先。準備の開始時に空にする。
    std::vector<math::Matrix4>& matrices; ///< 要求の boneOffset から読むボーン行列列の出力先。準備の開始時に空にする。
    bool& executed; ///< このコンテキストでスキニングを実行済みかどうかの出力先。準備の開始時に false へ戻す。
    const renderer::RenderSkinningBatchReceipt& batchReceipt; ///< 所有バッチの実行結果。実行後の公開可否の確認だけに読む。
    uint64_t& statsDemandMode; ///< 計測用に選択された要求処理モードの出力先。
    uint64_t& statsDemandRequired; ///< 現在の出力が必要と判断した要求数の計測先。
    uint64_t& statsDemandCandidates; ///< 省略候補と判断した要求数の計測先。
    uint64_t& statsDemandPrepared; ///< 実行資源を準備できた要求数の計測先。
    uint64_t& statsDemandSkipped; ///< 元の dispatch を省略した要求数の計測先。
    uint32_t& statsPaletteUploads; ///< ボーンパレットを転送した回数の計測先。
    uint64_t& statsPaletteUploadBytes; ///< ボーンパレットの転送量 [byte] の計測先。
    uint64_t frameCount; ///< 現在のアプリケーションのフレーム番号。RenderViewInputs::frameCount の写しで、公開の同一フレーム判定に使う。
    RenderViewInputs& legacyContext; ///< 引数に文脈全体を要求する既存 API (需要観測・Graphics の実行入口など) への受け渡し専用。
    renderer::RenderPassOutputs& legacyOutputs; ///< 引数に出力全体を要求する既存 API (ベイク再生・Graphics の実行入口) への受け渡し専用。上の統計参照と同じ実体。
};

/// @brief 段階関数の結果。DONE は、その Renderer の準備をここで終えて次の Renderer へ進むことを示す。
enum class StageResult { NEXT, DONE };

/// @brief 直接照合した結果。公開済みの内容と現在の入力が一致するか、出力が使える状態かを示す。
enum class DirectSignatureResult { UNAVAILABLE, DIFFERENT, EQUAL_UNREADY, EQUAL_READY };

/// @brief 所有バッチの公開確認に使う、submesh ごとの受理時点の入力と出力の記録。
struct OwnedSlotWitness {
    size_t slot = 0; ///< SkinnedMeshRenderer のローカルスロット番号。
    size_t submesh = 0; ///< model->meshes と各バッファ配列を引く添字。
    const renderer::Mesh* mesh = nullptr; ///< 受理時点のメッシュ。公開確認で同じ実体かを照合する。
    renderer::ResourceHandle<renderer::BufferTag> source, output; ///< 受理時点の入力頂点バッファと出力バッファ。
    uint32_t vertices = 0; ///< 受理時点の頂点数。
    uint64_t acceptedSourceVersion = 0; ///< 要求を受理した時点の入力バッファの内容版。0 は取得に失敗したことを示す。
    size_t requestIndex = 0; ///< inputs.requests 内の対応する要求の添字。
};

/// @brief 所有バッチの公開確認に使う、ボーンベイク状態の受理時点の記録。
struct OwnedBakeWitness {
    int mode = 0; ///< 受理時点の Animator のボーンベイクモード。
    bool active = false; ///< 受理時点でベイク元が有効だったか。
    int generation = 0; ///< 受理時点のベイクの世代。
    std::shared_ptr<const asset::BakedBoneAnimation> source, target; ///< 受理時点のベイク元と遷移先。
    uint32_t first = 0, second = 0, alpha = 0; ///< 受理時点のフレーム番号 2 つと補間率のビット列。
    uint32_t targetFirst = 0, targetSecond = 0, targetAlpha = 0; ///< 遷移先側のフレーム番号 2 つと補間率のビット列。
    uint32_t blend = 0; ///< 受理時点のブレンド重みのビット列。
};

/// @brief 要求の受理から GPU 実行後の公開までの間、Renderer ごとに保持する公開待ちの記録。
struct PendingPublication {
    std::vector<std::pair<renderer::ResourceHandle<renderer::BufferTag>, uint64_t>> outputs; ///< 出力バッファと、要求前の内容版。
    EntityID owner = EntityID::INVALID; ///< 公開先の SkinnedMeshRenderer を持つエンティティ。
    EntityID animator = EntityID::INVALID; ///< 姿勢の元になった Animator を持つエンティティ。無ければ INVALID。
    uint64_t componentLifetime = 0; ///< owner の SkinnedMeshRenderer の寿命番号。
    uint64_t animatorLifetime = 0; ///< animator の AnimatorComponent の寿命番号。
    uint64_t sceneGeneration = 0; ///< 受理時点の Scene の描画世代。
    uint64_t resourceOwner = 0; ///< 受理時点の資源管理者の識別子。
    renderer::ResourceEpoch resourceEpoch; ///< 受理時点の資源の世代。
    uint64_t resourceFrame = 0; ///< 受理時点の資源管理者のフレーム番号。
    uint64_t frame = 0; ///< 受理時点のアプリケーションのフレーム番号。
    uint64_t vertices = 0; ///< この Renderer が要求した頂点の合計数。
    uint32_t dispatches = 0; ///< この Renderer が要求した dispatch の数。
    const asset::Model* model = nullptr; ///< 受理時点のモデル。
    size_t modelMeshCount = 0; ///< 受理時点の model->meshes の数。
    size_t slotCount = 0; ///< 受理時点のローカルスロット数。
    std::vector<math::Matrix4> pose; ///< 受理時点のボーン行列。公開確認で現在の姿勢と照合する。
    std::vector<uint32_t> content; ///< 受理時点の内容シグネチャ。
    std::vector<OwnedSlotWitness> slots; ///< submesh ごとの受理時点の記録。
    std::vector<renderer::CapturedSkinningRequest> capturedRequests; ///< 需要経路で遅延計算へ渡すために捕捉した要求。
    std::vector<size_t> capturedRequestIndices; ///< capturedRequests に対応する inputs.requests の添字。
    bool demandCandidate = false; ///< 需要経路で、元の dispatch を省略する候補か。
    bool deferred = false; ///< 準備済みチケットへ計算を移し、元の dispatch を取り除いたか。
    OwnedBakeWitness bake; ///< ボーンベイクの受理時点の記録。
};

/// @brief 1 回のスキニング準備パスの間だけ使う、Renderer 横断の可変状態。
/// @note 各メンバーは ExecuteSkinningComputePass の局所変数だった。参照メンバーの指す先は呼び出し元が所有する。
struct SkinningPassState {
    SkinningPreparationInputs& inputs; ///< 準備の入力。
    AnimationSkinningCpuFrame& skinCpu; ///< このパスの CPU 計測の時計。
    AnimationSkinningCpuRow* trace; ///< 計測行。計測が無効なら null。
    const skinning_demand_detail::SceneDemandSnapshot& demand; ///< 開始時の需要スナップショット。診断専用で、省略や公開の判定には使わない。
    renderer::buffer_state_detail::BufferStateReadScope& bufferReads; ///< このパスの GPU バッファ状態の読み取り範囲。
    skinning_demand_detail::GpuOutputDemandState* gpuDemand; ///< 需要経路の状態。無ければ null。
    bool ownedBatchRequested; ///< 所有バッチ経路が選択されているか。
    bool packed; ///< 1 本の行列バッファへ詰めるバッチシェーダーを使えるか。
    bool rayDemand; ///< レイトレース用にカメラ外の Renderer も変形する必要があるか。
    bool directReuseMarker = false; ///< 直接再利用の計測マーカーを登録済みか。
    bool fullPreparationMarker = false; ///< 完全な準備の計測マーカーを登録済みか。
    std::unordered_map<EntityID, uint32_t, skinning_cache_detail::EntityIDHash> packedOffsets; ///< パレット所有エンティティから、詰めた行列列内の先頭添字への対応。
    std::vector<PendingPublication> pendingPublications; ///< GPU 実行後に公開を確認する Renderer の記録。
    std::vector<BoneBakeSkinRequest> bakeRequests; ///< ボーンベイクの再生で解決する要求。
};

/// @brief 作業用の GPU 資源配列。入れ子のパスが互いの内容を壊さないよう、パスごとに借りる。
struct RendererWorklistStorage {
    std::vector<renderer::ResourceHandle<renderer::BufferTag>> bufferHandles; ///< 入力頂点バッファと出力バッファのハンドルを、スロットごとに 2 つずつ並べた配列。
    std::vector<renderer::BufferResourceState> bufferStates; ///< bufferHandles と同じ並びで読み取った状態。
};

/// @note 後から登録・削除したコンポーネントは、Scene の所有順と格納順が異なることがある。
/// @note 候補の公開版を保持し、入れ子のパスで候補が変わっても外側の列挙を維持する。
class RendererWorklistLease {
public:
    explicit RendererWorklistLease(Scene& scene);
    ~RendererWorklistLease();
    RendererWorklistLease(const RendererWorklistLease&) = delete;
    RendererWorklistLease& operator=(const RendererWorklistLease&) = delete;

    std::span<const EntityID> Entities() const { return *m_candidates; }
    RendererWorklistStorage& Storage() const { return *m_storage; }

private:
    std::shared_ptr<const std::vector<EntityID>> m_candidates; ///< パス中に読む不変のスキン付き候補。
    RendererWorklistStorage* m_storage = nullptr; ///< このパスが借りる GPU 資源の作業用配列。
};

/// @brief 1 つの Renderer の準備の間だけ持ち回る局所状態。段階関数どうしの受け渡しに使う。
/// @note 各メンバーは、Renderer 1 つ分のループ本体の局所変数だった。
struct RendererStep {
    RendererStep(EntityID id, RendererWorklistStorage& storage)
        : entity(id), bufferHandles(storage.bufferHandles), bufferStates(storage.bufferStates) {}

    EntityID entity; ///< 処理中の Renderer を持つエンティティ。
    GameObject* object = nullptr; ///< entity の GameObject。待機後の再取得結果と照合する。
    SkinnedMeshRenderer* smr = nullptr; ///< 処理中の SkinnedMeshRenderer。待機後に取り直す。
    AnimatorComponent* anim = nullptr; ///< 姿勢の元になる Animator。祖先を辿って解決し、無ければ null。
    EntityID animatorEntity = EntityID::INVALID; ///< anim を持つエンティティ。
    const std::vector<math::Matrix4>* matrices = nullptr; ///< 現在のボーン行列。Animator の姿勢か、無ければモデルの参照姿勢。
    size_t meshCount = 0; ///< model->meshes の数。出力バッファ配列はこの添字で確保する。
    std::vector<renderer::ResourceHandle<renderer::BufferTag>>& bufferHandles; ///< 作業用の入力・出力バッファのハンドル配列。
    std::vector<renderer::BufferResourceState>& bufferStates; ///< 作業用の入力・出力バッファの状態配列。
    uint64_t readSceneGeneration = 0; ///< 読み取り開始時の Scene の描画世代。
    uint64_t readComponentLifetime = 0; ///< 読み取り開始時の SkinnedMeshRenderer の寿命番号。
    uint64_t readResourceOwner = 0; ///< 読み取り開始時の資源管理者の識別子。
    renderer::ResourceEpoch readResourceEpoch; ///< 読み取り開始時の資源の世代。
    uint64_t readResourceFrame = 0; ///< 読み取り開始時の資源管理者のフレーム番号。
    const asset::Model* readModel = nullptr; ///< 読み取り開始時のモデル。
    size_t readSlotCount = 0; ///< 読み取り開始時のローカルスロット数。
    bool useBufferStates = false; ///< bufferStates を、待機後も有効な読み取り結果として使えるか。
    std::span<const renderer::BufferResourceState> currentStates; ///< 使える読み取り結果。使えない場合は空。
    DirectSignatureResult directSignature = DirectSignatureResult::UNAVAILABLE; ///< 公開済みの内容と現在の入力の照合結果。
    uint64_t frameStamp = 0; ///< この準備を行うアプリケーションのフレーム番号。
    bool demandRequired = false; ///< 現在の出力が必要か。省略候補なら false。
    std::vector<uint32_t>* content = nullptr; ///< 現在の入力から作る内容シグネチャ。スレッド所有の作業領域を借りる。
    bool outputsReady = false; ///< 出力バッファが全 submesh で書き込める状態か。
};


/// @brief スキニング用のプログラムが無いとき、候補の Renderer の公開状態を失効させる。
/// @param[in,out] inputs 準備の入力。
/// @param[in,out] trace 計測行。無効なら null。
void InvalidateCollectedRenderers(SkinningPreparationInputs& inputs, AnimationSkinningCpuRow* trace);
/// @brief 描画対象の判定、姿勢の解決、出力配列の用意、読み取り対象のバッファ列挙を行う。
[[nodiscard]] StageResult BeginRenderer(SkinningPassState& pass, RendererStep& step);
/// @brief バッファ状態の読み取りで待機した後、Scene と資源が変わっていないか検証して姿勢を取り直す。
[[nodiscard]] StageResult ResumeAfterBufferRead(SkinningPassState& pass, RendererStep& step);


/// @brief 公開済みの内容と現在の入力を、GPU 資源を追加で照会せずに照合する。
[[nodiscard]] DirectSignatureResult CompareSkinningInputs(SkinningPassState& pass, RendererStep& step, bool allowPending);
/// @brief 現在の出力をそのまま再利用し、入力を次フレームの回収対象から外す。
void ReuseCurrentOutput(SkinningPassState& pass, RendererStep& step,
    std::span<const renderer::BufferResourceState> states, uint64_t frameStamp);
/// @brief 直接再利用の計測マーカーを、パス内で 1 度だけ登録する。
void ReportDirectReuse(SkinningPassState& pass);
/// @brief 記録済みの出力が使えるなら、バッファ待機なしで再利用する。
[[nodiscard]] StageResult TryReuseRecordedOutput(SkinningPassState& pass, RendererStep& step);
/// @brief 内容シグネチャを作って公開済みの内容と照合し、一致して出力が使えるなら再利用する。
[[nodiscard]] StageResult MatchFullSignature(SkinningPassState& pass, RendererStep& step);


/// @brief 準備済みチケットの提出・再利用と、直接照合による再利用を判定する。
[[nodiscard]] StageResult ResolveTicketReuse(SkinningPassState& pass, RendererStep& step);
/// @brief 需要経路で省略候補になった要求を捕捉して準備済みチケットへ移し、元の要求列から取り除く。
void SubmitDemandCapturedTicket(SkinningPassState& pass);
/// @brief 所有バッチの実行結果を確認し、現在の所有者と一致した Renderer だけを公開する。
void ConfirmOwnedBatchPublications(SkinningPassState& pass);


/// @brief Renderer の GPU スキニングの公開状態を失効させる。
void InvalidatePublication(SkinnedMeshRenderer& smr);
/// @brief パレットの確保、出力バッファの用意、スキニング要求の追加、内容シグネチャの公開を行う。
void BuildSkinningRequests(SkinningPassState& pass, RendererStep& step);
/// @brief 所有バッチを使わない経路で、GPU の書き込みを確認してから公開状態を確定する。
void PublishComputedOutputs(SkinningPassState& pass);

} // namespace fbzz::scene::skinning_preparation_detail
