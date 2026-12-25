/// @file    World.hpp
/// @brief   物理シミュレーション世界の管理と Step 実行。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Physics/World/BodyHandle.hpp>
#include <Physics/Collision/BroadPhase/BroadPhaseDebugSnapshot.hpp>
#include <Physics/Solver/ContactPoint.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/Solver/ContactCache.hpp>
#include <Physics/Collision/NarrowPhase/CCDSolver.hpp>
#include <Physics/Volumes/Volume.hpp>
#include <Physics/Constraints/Constraint.hpp>
#include <Physics/Constraints/SpringConstraint.hpp>
#include <Physics/Constraints/RopeConstraint.hpp>
#include <Physics/Constraints/DistanceConstraint.hpp>
#include <Physics/Constraints/ChainConstraint.hpp>
#include <Physics/Constraints/HingeConstraint.hpp>
#include <Physics/Constraints/FixedConstraint.hpp>
#include <Physics/Constraints/SliderConstraint.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Physics/World/ColliderQueryIndex.hpp>
#include <Physics/World/SceneRegistry.hpp>
#include <Physics/World/WorldQuery.hpp>
#include <cstring>
#include <functional>
#include <vector>
#include <map>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <atomic>

namespace fbzz::physics 
{

    /// @brief Step() の最後に前フレームとの差分から生成するイベント。
    struct CollisionEvent
    {
        const Collider* colliderA; ///< ペアの 1 番目のコライダー。非所有。
        const Collider* colliderB; ///< ペアの 2 番目のコライダー。非所有。
        RigidBody* bodyA; ///< 1 番目のコライダーに紐づく剛体。非所有。
        RigidBody* bodyB; ///< 2 番目のコライダーに紐づく剛体。非所有。
        math::Vector3 point = math::Vector3::ZERO; ///< 接触点のワールド位置 [m]。
        math::Vector3 normal = math::Vector3::UP; ///< 接触面のワールド法線。B から A へ向く。
        float depth = 0.0f; ///< 接触面の貫通深さ [m]。
        bool isTrigger = false; ///< いずれかのコライダーがトリガーで、接触解決しないかどうか。

        /// @name 衝突の強さ
        /// @note このイベントは Step() の末尾で作られるが、その時点では Resolve が既に速度を
        /// @note 書き換えているため bodyA/bodyB から「ぶつかった勢い」を復元できない。ゲーム側
        /// @note (衝突ダメージ・ヒットストップ・SE) が必要とする解決前の値を、Resolve の前後で
        /// @note 拾ってここへ持ち越す。substep を増やすと 2 回目以降は既に減速しているため、
        /// @note フレーム内で観測した最大値を保持する (substep 数を変えても値がぶれない)。
        /// @{

        math::Vector3 relativeVelocity = math::Vector3::ZERO;  ///< @note 接触点での相対速度 (A から見た B との差、角速度の寄与を含む)。解決前の値。
        float approachSpeed = 0.0f; ///< 法線方向の接近速度。正 = 近づいている = 実際にぶつかった強さ。 「一定速度以上で衝突したときだけダメージ」の判定はこの値を使う。
        float normalImpulse = 0.0f; ///< 解決で実際に加わった法線インパルス (質量込みの強さ)。 軽い敵と重い敵で手応えを変えたい場合は approachSpeed ではなくこちらを使う。
        /// @}
    };

    /// @brief Physics モジュールの統合点。剛体・コライダー・制約を受け取り、1 フレーム分の物理を進める。
    class World
    {
    public:
        /// @brief Scene 同期の窓を開く。以降の申告 (Registry() の Sync*) が終わるまで、申告されなかった登録は残る。
        /// @note 外部所有の形状・剛体は寿命証明付きで借用する。破棄後は次の同期前も query 候補にしない。
        /// @pre 同期・個体の変更・破棄は所有スレッドのみ。並行 read query と重ねない。
        FBZZ_PHYSICS_API void BeginSceneSync();
        /// @brief Scene 同期の窓を閉じる。申告されなかった登録を解除し、問い合わせ索引を更新する。
        FBZZ_PHYSICS_API void EndSceneSync();

        /// @brief 剛体・コライダー・ボリューム・制約の登録と同期の申告先。
        /// @note SyncBody / SyncCollider / SyncVolume / SyncConstraint は BeginSceneSync と EndSceneSync の間に呼ぶ。
        /// @note AddConstraint は窓の外でも消えない直接登録。
        [[nodiscard]] SceneRegistry& Registry() { return m_scene; }
        [[nodiscard]] const SceneRegistry& Registry() const { return m_scene; }

        /// @brief レイキャスト・球スイープ・球オーバーラップの窓口。Step() の前後どちらでも使える。
        /// @note 返す値は World の登録を借りるだけなので、同期・移動・破棄をまたいで保持しない。
        [[nodiscard]] WorldQuery Query() const
        { return WorldQuery(m_scene.Colliders(), m_scene.ColliderLifetimes(), m_queryIndex); }

        /// @brief サブステップ、Volume、制約、衝突検出、衝突解決、イベント分類をこの順で実行する。
        /// @param[in] dt 進める時間 [s]。サブステップ数で等分して処理する。
        /// @param[in] layerFilter 渡すとその 1 回だけ使い、渡さなければ SetCollisionMatrix の値が効く。
        FBZZ_PHYSICS_API void Step(float dt, std::function<bool(int, int)> layerFilter = nullptr);

        /// @brief 次の広域判定で採取する診断データを指定する。
        /// @param[in] request 採取範囲と上限の設定。
        /// @pre 所有スレッドで Step の外から呼ぶ。UI からは所有システムを通す。
        FBZZ_PHYSICS_API void SetBroadPhaseDebugRequest(const BroadPhaseDebugRequest& request);
        [[nodiscard]] uint64_t GetBroadPhaseDebugWorldEpoch() const { return m_debugEpoch.value; }
        /// @brief 所有スレッドで取得する。取得した値は不変で、削除・リセット・World の破棄後も共有参照で保持できる。
        [[nodiscard]] std::shared_ptr<const BroadPhaseDebugSnapshot> GetBroadPhaseDebugSnapshot() const
        { return m_broadPhaseDebugSnapshot; }

        /// @brief この 2 レイヤーがぶつかるレイヤー行列を設定する。設定しなければ全部ぶつかる。
        /// @note Step の引数と別に持つ理由: 衝突行列はプロジェクト設定でフレームごとに変わらない。
        /// @note 毎フレーム組み立てて渡す形だと、渡し忘れた経路 (エディタのプレビュー等) だけ
        /// @note 黙ってフィルタが外れる。設定の適用は毎フレーム走る (ProjectRuntime::Update) ので、
        /// @note 行列 (1KB) を都度 std::function に包むヒープ確保を避けるため、中身が同じなら
        /// @note 何もしない。
        void SetCollisionMatrix(const LayerCollisionMatrix& matrix)
        {
            if (m_hasCollisionMatrix &&
                std::memcmp(&m_collisionMatrix, &matrix, sizeof(matrix)) == 0) {
                return;
            }
            m_collisionMatrix    = matrix;
            m_hasCollisionMatrix = true;
            // 値で captures する。this を掴むと World の代入 (ProjectRuntime::ResetPhysics が
            // `world = World{}` で作り直す) で消えたオブジェクトを指し続ける。
            const LayerCollisionMatrix copy = matrix;
            m_defaultLayerFilter = [copy](int a, int b) { return copy.CanCollide(a, b); };
        }

        /// @brief この 2 つのレイヤーがぶつかるか。行列を設定していなければ常に true。
        /// @note «自分の当たりを自分の剛体へ当てない» ような形は行列が正しく組まれて初めて
        /// @note 成立する。設定が外れると «押され続けて勝手に動く» という原因の見えない
        /// @note 壊れ方をするため、組み立てる側が前提を確かめられるよう公開する。
        [[nodiscard]] bool LayersCollide(int a, int b) const
        {
            return !m_hasCollisionMatrix || m_collisionMatrix.CanCollide(a, b);
        }

        /// @brief 重力加速度を設定する。
        /// @param[in] gravity 重力加速度 [m/s²]。
        FBZZ_PHYSICS_API void          SetGravity(const math::Vector3& gravity);
        /// @return 現在の重力加速度 [m/s²]。
        math::Vector3 GetGravity() const { return m_gravity; }
        /// @brief Step を分割するサブステップ数を設定する。
        /// @param[in] substeps サブステップ数。1 から 32 の範囲へ丸める。
        FBZZ_PHYSICS_API void SetSubsteps(int substeps);
        /// @return 現在のサブステップ数。
        int  GetSubsteps() const { return m_substeps; }

        /// @name Step() 後に参照する衝突イベント
        /// @note 返す配列は World が所有し、次の Step または登録のクリアで内容が更新される。
        /// @{
        /// @brief 今回の更新で接触を開始した組のイベント。
        FBZZ_PHYSICS_API const std::vector<CollisionEvent>& GetEnterEvents() const;
        /// @brief 前回から今回まで接触が続いた組のイベント。
        FBZZ_PHYSICS_API const std::vector<CollisionEvent>& GetStayEvents()  const;
        /// @brief 今回の更新で接触を終了した組のイベント。
        FBZZ_PHYSICS_API const std::vector<CollisionEvent>& GetExitEvents()  const;
        /// @}

        /// @brief 直前の Step で、最後に解決した接触点。診断の表示に使う。
        /// @return World が持つ配列の参照。次の Step か、登録の解除で中身が変わる。
        /// @note 衝突イベントは組ごとに 1 点だけだが、ここには組が持つ接触点が全て入る。
        /// @note 休止中の物と動かない物の組は判定しないので、ここにも入らない。
        [[nodiscard]] const std::vector<ContactPoint>& GetContacts() const { return m_contacts; }

    private:
        /// @brief 寿命が尽きた登録を外し、外れた場合は接触・イベント・問い合わせ索引を破棄する。
        /// @note アドレスを再利用した別個体へ前回の状態を持ち越さないための処理。
        FBZZ_PHYSICS_API void RetireExpiredRegistrations();
        /// @return 新しい診断用 World 識別値。
        FBZZ_PHYSICS_API static uint64_t NextDebugWorldEpoch();
        struct DebugEpoch
        {
            uint64_t value = NextDebugWorldEpoch(); ///< 診断に使う World の識別値。World を移動したときは移動先が引き継ぐ。
            DebugEpoch() = default;
            DebugEpoch(DebugEpoch&& other) noexcept : value(other.value) { other.value = NextDebugWorldEpoch(); }
            DebugEpoch& operator=(DebugEpoch&& other) noexcept
            {
                if (this != &other) {
                    value = other.value;
                    other.value = NextDebugWorldEpoch();
                }
                return *this;
            }
        };
        /// @brief 現在の広域判定結果から診断スナップショットを作り、公開待ちとして保持する。
        FBZZ_PHYSICS_API void CaptureBroadPhaseDebugSnapshot();
        DebugEpoch m_debugEpoch; ///< この World の診断値を別の World と区別する識別子。
        uint64_t m_broadPhaseDebugSequence = 0; ///< この World でスナップショットを発行するたびに進める連番。
        BroadPhaseDebugRequest m_broadPhaseDebugRequest; ///< 次の概略判定のスナップショットに使う要求。
        std::shared_ptr<const BroadPhaseDebugSnapshot> m_broadPhaseDebugSnapshot; ///< 利用側へ公開済みの読み取り専用スナップショット。
        std::shared_ptr<const BroadPhaseDebugSnapshot> m_pendingBroadPhaseDebugSnapshot; ///< 最後のサブステップで構築し、Step 終了時に公開するスナップショット。
        ColliderQueryIndex m_queryIndex; ///< 空間クエリ用に登録済みコライダーの境界を束ねる BVH。

        /// @brief 破棄済みまたは期限切れの Volume を一覧から外す。
        FBZZ_PHYSICS_API void RemoveExpiredVolumes();
        /// @brief 時間スケール、Volume の作用、重力を剛体ごとに適用する。
        /// @param[in] dt サブステップの時間刻み [s]。
        /// @param[out] effectiveDts 剛体ごとの実効時間刻み。剛体ビューと同じ添字で並ぶ。
        FBZZ_PHYSICS_API void ApplyForcesAndVolumes(float dt, std::vector<float>& effectiveDts);
        /// @brief 登録済みの拘束へ力ベースの処理を呼ぶ。
        /// @param[in] dt サブステップの時間刻み [s]。
        FBZZ_PHYSICS_API void ApplyConstraintForces(float dt);
        /// @brief 万有引力の発生源に指定された剛体どうしへ引力を加える。
        FBZZ_PHYSICS_API void ApplyGravitationalAttraction();
        /// @brief 加わった力から全剛体の速度と位置を進める。
        /// @param[in] effectiveDts 剛体ごとの実効時間刻み。ApplyForcesAndVolumes が埋めた値。
        FBZZ_PHYSICS_API void IntegrateBodies(const std::vector<float>& effectiveDts);
        /// @brief 登録済みの拘束へ位置ベースの補正を呼ぶ。
        /// @param[in] dt サブステップの時間刻み [s]。
        FBZZ_PHYSICS_API void SolveConstraintPositions(float dt);
        /// @brief 剛体の位置と姿勢をコライダーのワールド形状へ反映する。
        FBZZ_PHYSICS_API void UpdateColliders();
        /// @brief 広域判定で衝突候補のペアを作り直す。
        FBZZ_PHYSICS_API void BroadPhase();
        /// @brief 候補ペアから接触点を求め直す。
        /// @param[in] doWarmStart true なら前フレームのインパルスを接触点へ引き継ぐ。
        FBZZ_PHYSICS_API void NarrowPhase(bool doWarmStart = false);
        /// @brief 現在の接触点に対して衝突解決を実行する。
        FBZZ_PHYSICS_API void Resolve();
        /// @brief 動いている剛体と接触した休止中の剛体を起こす。トリガーは対象外。
        FBZZ_PHYSICS_API void WakeSleepingContacts();
        /// @brief 各剛体の休止判定を進める。
        /// @param[in] dt サブステップの時間刻み [s]。
        FBZZ_PHYSICS_API void UpdateSleepStates(float dt);
        /// @brief 今回の接触を前回のペア集合と比べ、Enter・Stay・Exit のイベントへ振り分ける。
        FBZZ_PHYSICS_API void ClassifyCollisions();
        /// @brief 高速な剛体のトンネリングを防ぐ連続衝突判定を行う。
        /// @param[in] dt サブステップの時間刻み [s]。0 以下なら何もしない。
        FBZZ_PHYSICS_API void CCDPhase(float dt);    ///< @note 高速物体のトンネリング防止 (IntegrateBodies の前)
        /// @return 静的でも休止中でもない剛体が 1 つでもあれば true。
        FBZZ_PHYSICS_API bool HasActiveSimulationBodies() const;
        /// @brief Resolve の直前に呼ぶ。接触点の相対速度 (= 衝突直前の勢い) を記録する。
        FBZZ_PHYSICS_API void RecordApproachVelocities();
        /// @brief Resolve の直後に呼ぶ。実際に加わった法線インパルスを記録する。
        FBZZ_PHYSICS_API void RecordContactImpulses();

        math::Vector3 m_gravity = { 0.0f, -9.81f, 0.0f }; ///< このワールドが剛体へ加える重力加速度 [m/s²]。
        int m_substeps = 1; ///< Step を分割する固定サブステップ数。
        std::function<bool(int, int)> m_layerFilter;         ///< @note BroadPhase 中に使う一時フィルタ。Scene の LayerCollisionMatrix から渡される。
        std::function<bool(int, int)> m_defaultLayerFilter;  ///< @note Step に何も渡されなかったときに使う既定。プロジェクト設定の衝突行列が入る。
        LayerCollisionMatrix          m_collisionMatrix; ///< プロジェクトから設定された既定のレイヤー衝突表。
        bool                          m_hasCollisionMatrix = false; ///< 既定のレイヤー衝突表が設定されているかどうか。

        SceneRegistry m_scene; ///< 同期で申告された登録と、現フレームの Step() に渡す非所有ビュー。
        std::vector<CollisionPair>              m_collisionPairs; ///< 今の概略判定で残ったコライダーの候補ペア。
        std::vector<ContactPoint>               m_contacts; ///< 今のサブステップで詳細判定・解決する接触点。
        std::vector<float>                      m_effectiveDts;  ///< @note Step() 内で毎サブステップ使う有効 dt。ローカル vector だと物理更新ごとに確保が走るため再利用する。
        PhysicsSolver                           m_solver; ///< 概略判定、詳細判定と接触解決を実行するソルバー。
        ContactCache                            m_contactCache; ///< 前フレームの最終サブステップから持ち越す接触の力積。

        using ColliderPair = std::pair<const Collider*, const Collider*>;
        std::map<ColliderPair, CollisionEvent> m_prevEvents; ///< 前フレームの接触をコライダーペアごとに保持する分類用の表。
        std::vector<CollisionEvent> m_enterEvents; ///< 今のステップで初めて重なったコライダーペアの通知。
        std::vector<CollisionEvent> m_stayEvents; ///< 前ステップから重なり続けているコライダーペアの通知。
        std::vector<CollisionEvent> m_exitEvents; ///< 今のステップで離れたコライダーペアの通知。

        /// @brief このフレームで観測した衝突の強さ。Step() の先頭で clear し、各サブステップの
        /// @note Resolve 前後で最大値を更新して ClassifyCollisions が読む。
        /// @note 1 フレームに複数サブステップがあると 2 回目以降は既に減速しているため、
        /// @note substep 数を変えてもダメージ量が変わらないよう最初の (最大の) 勢いで代表させる。
        struct ContactImpact {
            math::Vector3 relativeVelocity = math::Vector3::ZERO; ///< 最も強く接近した時点の、接触点での相対速度 [m/s]。
            float approachSpeed = 0.0f; ///< このフレームの接触点で観測した最大の接近速度 [m/s]。
            float normalImpulse = 0.0f; ///< 接触解決後の累積法線力積の最大値 [N·s]。
        };
        std::map<ColliderPair, ContactImpact> m_frameImpacts; ///< 今のステップで観測したコライダーペアごとの衝突の強さ。
    };

} // namespace fbzz::physics
