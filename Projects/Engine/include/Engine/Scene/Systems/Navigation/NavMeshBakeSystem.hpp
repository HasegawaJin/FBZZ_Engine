/// @file    NavMeshBakeSystem.hpp
/// @brief   非同期の NavMesh ベイクを投入し、取得した入力を検証する。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

class GameObject;
class Scene;

/// @brief バックグラウンドの NavMesh ベイク開始前に確定した数値リンク入力。
struct NavMeshBakeOffMeshLinkInput {
    EntityID entity = EntityID::INVALID; ///< リンクの個体。
    std::uint64_t inputSignature = 0; ///< リンクの入力から求めた識別用ハッシュ。
    math::Vector3 startPoint = math::Vector3::ZERO; ///< リンクの始点 (ワールド空間 [m])。
    math::Vector3 endPoint = math::Vector3::ZERO; ///< リンクの終点 (ワールド空間 [m])。
    bool bidirectional = true; ///< 双方向に通れるか。
    float traversalTime = 0.3f; ///< 通過に掛かる時間 [s]。
    int agentTypeMask = -1; ///< 通れるエージェント種別のビットマスク。-1 は全種別。
};

/// @brief 現在のサーフェス、地形、モディファイアー、Off-Mesh Link 入力をハッシュする。
/// @param[in] scene ワールド変換を同期済みの Scene。
/// @param[in] surfaceId サーフェスコンポーネントを持つ Entity。
/// @return 非ゼロの署名。サーフェスまたは GameObject がなければ 0。
/// @note 地形の高さデータを走査するため、毎フレームの呼び出しは避ける。
[[nodiscard]] FBZZ_ENGINE_API std::uint64_t HashNavMeshBakeSources(Scene& scene, EntityID surfaceId);

/// @brief NavMesh ベイクジョブの登録、検証、公開を担う。
class NavMeshBakeSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "NavMeshBakeSystem"; }
    /// @brief ベイク要求を収集するフェーズを返す。
    Phase GetPhase() const override { return Phase::PreScript; }
    /// @brief エディターとシミュレーションの両方のシーンで実行する。
    RunMode GetRunMode() const override { return RunMode::Always; }
    /// @brief NavMesh、変換、マーカー、地形、モディファイアーのアクセスを宣言する。
    FBZZ_ENGINE_API ComponentAccess GetAccess() const override;
    /// @brief 準備ができたジョブを完了し、要求されたベイクを投入する。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;

private:
    /// @brief 進行中のベイク 1 件。
    struct BakeJob {
        EntityID surfaceEntity = EntityID::INVALID; ///< ベイク対象の NavMeshSurface を持つ個体。
        std::uint64_t sceneGeneration = 0; ///< ベイク開始時の Scene の世代。変わったら結果を捨てる。
        std::uint64_t surfaceComponentLifetime = 0; ///< ベイク開始時のコンポーネントの寿命識別値。ID の再利用を検出する。
        std::uint64_t sourceSignature = 0; ///< ベイク開始時の入力から求めた識別用ハッシュ。
        std::vector<NavMeshBakeOffMeshLinkInput> offMeshLinks; ///< ベイク開始前に確定したオフメッシュリンクの入力。
        std::future<NavMeshBakeResult> future; ///< 非同期ベイクの結果。ワーカーが書き、メインスレッドが ready を確認して 1 回だけ get() で受け取る。move のみ可能。
        std::shared_ptr<std::atomic<float>> progress; ///< ベイクの進捗 (0..1)。ワーカーが relaxed で書き、メインスレッドが読む。shared_ptr なのは、ジョブが先に破棄されてもワーカーが書き終えるまで実体を生かすため。
    };

    /// @brief 所有する Scene / コンポーネントが作り直されたジョブのうち、完了済みのものを捨てる。
    void DiscardStaleJobs(Scene& scene);
    /// @brief 完了したジョブの結果を Surface へ適用し、未完了なら進捗だけ反映する。
    void ApplyFinishedJobs(Scene& scene);
    /// @brief 要求のあった Surface 1 件を非同期ベイクとして投入する。
    void SubmitBake(Scene& scene, EntityID eid, NavMeshSurfaceComponent& surface, const GameObject& go);

    std::unordered_map<std::uint32_t, BakeJob> m_jobs; ///< 進行中のベイク。キーはサーフェスの個体の添字。Update を実行するスレッドだけが触り (ワーカーは触らない)、ロックは無い。
};

}
