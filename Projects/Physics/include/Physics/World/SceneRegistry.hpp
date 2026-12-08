/// @file    SceneRegistry.hpp
/// @brief   Scene 同期で申告された剛体・コライダー・ボリューム・制約の世代付き登録と、シミュレーション用の非所有ビュー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Constraints/Constraint.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Physics/Volumes/Volume.hpp>
#include <Physics/World/BodyHandle.hpp>
#include <Physics/World/ColliderLifetime.hpp>
#include <Physics/World/ConstraintRegistry.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::physics {

/// @brief 外部所有の個体を寿命証明付きで借用し、Scene 同期の窓の中で申告されたものだけを生かす登録簿。
/// @note 同期・個体の変更・破棄は所有スレッドのみ。並行 read query と重ねない。
/// @note 同期窓の開閉 (BeginSceneSync / EndSceneSync) は World が行う。World は窓の開閉で、
/// @note この登録簿の寿命切れ処理と、それを参照し得るシミュレーション状態の破棄を一緒に行う。
class SceneRegistry {
public:
    /// @brief RigidBody の所有権は RigidBodyComponent (unique_ptr) が持つ。
    /// @param[in] previousHandle 前回の同期で受け取ったハンドル。
    /// @param[in] body 登録する剛体。非所有。
    /// @return 今回の同期で有効なハンドル。
    /// @note 登録簿はフレーム中の参照を非所有ポインタとして受け取るだけ。
    FBZZ_PHYSICS_API BodyHandle SyncBody(BodyHandle previousHandle, RigidBody* body);
    /// @brief コライダーを今回の同期で申告する。
    /// @param[in] previousHandle 前回の同期で受け取ったハンドル。
    /// @param[in] collider 登録するコライダーと、その剛体への紐づけ。
    /// @return 今回の同期で有効なハンドル。
    FBZZ_PHYSICS_API ColliderHandle SyncCollider(ColliderHandle previousHandle, ColliderInstance collider);
    /// @brief Volume は PhysicsSystem が毎フレーム生成する使い捨てオブジェクト。
    /// @param[in] previousHandle 前回の同期で受け取ったハンドル。
    /// @param[in] volume 登録する Volume。所有権を受け取る。
    /// @return 今回の同期で有効なハンドル。
    /// @note 登録簿が unique_ptr で所有し、同期の確定で未参照のものを自動破棄する。
    FBZZ_PHYSICS_API VolumeHandle SyncVolume(VolumeHandle previousHandle, std::unique_ptr<Volume> volume);
    /// @brief Constraint は AddConstraint 呼び出し側が生成して登録簿へ移譲する。
    /// @param[in] constraint 登録する制約。所有権を受け取る。
    /// @note 登録簿が唯一の所有者となり、World 破棄時に一括解放される。
    FBZZ_PHYSICS_API void AddConstraint(std::unique_ptr<Constraint> constraint);

    /// @name シーン同期で張る制約
    /// @note BeginSceneSync / EndSceneSync の窓の中で申告する。申告が途切れた制約は
    /// @note 同期の確定が破棄するので、Scene 側は «外す» 処理を書かなくてよい。
    /// @note AddConstraint (置いたら消えない・Physics 単体利用の入口) とは別枠にしないと、
    /// @note BeginSceneSync を呼んだ瞬間にそれらも消えてしまう。HingeConstraint /
    /// @note FixedConstraint は構築時の相対姿勢を基準に抱えるため、Volume と違い
    /// @note 毎フレーム作り直させると基準が «今の姿勢» へ書き換わり続けてしまう。
    /// @{
    FBZZ_PHYSICS_API ConstraintHandle SyncConstraint(ConstraintHandle handle, std::unique_ptr<Constraint> constraint);
    /// @brief 既存の制約をそのまま今フレームも生かす申告。作り直しが要らないときに使う。
    /// @param[in] handle 維持する制約のハンドル。
    /// @return false ならそのハンドルは既に無効 (作り直しが必要)。
    FBZZ_PHYSICS_API bool KeepConstraint(ConstraintHandle handle);
    /// @brief 同期で張った制約への非所有参照。パラメーターだけを書き換えるために使う。
    /// @param[in] handle 探す制約のハンドル。
    /// @return 制約。ハンドルが無効なら nullptr。
    [[nodiscard]] FBZZ_PHYSICS_API Constraint* FindConstraint(ConstraintHandle handle) const;
    /// @brief 同期で張った制約を外す。
    /// @param[in] handle 外す制約のハンドル。無効なら何もしない。
    FBZZ_PHYSICS_API void RemoveConstraint(ConstraintHandle handle);
    /// @}

    /// @brief 今フレーム有効な制約すべて (AddConstraint 分 + 同期分)。
    FBZZ_PHYSICS_API const std::vector<Constraint*>& GetConstraints() const;

    /// @name World が同期窓の開閉で使う操作
    /// @{
    /// @brief 前フレームの申告印を外す。
    void BeginSync();
    /// @brief 申告されなかった登録を解除し、非所有ビューを作り直す。
    void EndSync();
    /// @brief 寿命の切れた登録を解除する。借用した個体が消えていた場合は PopRetirement が true を返す。
    void RetireExpired();
    /// @brief RetireExpired が借用個体の解除を見つけたかを返して印を下ろす。
    /// @return true なら、アドレスを再利用した別個体へ接触やイベントを持ち越さないよう呼び出し側が破棄する。
    [[nodiscard]] bool PopRetirement();
    /// @}

    /// @brief 接触集合が変わり得る同期変更 (追加・削除など) が前回の BeginSync 以降にあったか。
    [[nodiscard]] bool HasSceneChanged() const { return m_sceneChanged; }

    /// @name 現フレームの Step() に渡す非所有ビュー (EndSync で再構築)
    /// @{
    [[nodiscard]] const std::vector<RigidBody*>& Bodies() const { return m_bodies; }
    [[nodiscard]] std::vector<RigidBody*>& Bodies() { return m_bodies; }
    [[nodiscard]] const std::vector<ColliderInstance>& Colliders() const { return m_colliders; }
    [[nodiscard]] std::vector<ColliderInstance>& Colliders() { return m_colliders; }
    /// @brief Colliders() と同じ添字で形状と剛体の寿命を検証する並び。
    [[nodiscard]] const std::vector<ColliderLifetime>& ColliderLifetimes() const { return m_colliderLifetimes; }
    [[nodiscard]] std::vector<Volume*>& Volumes() { return m_volumes; }
    [[nodiscard]] const std::vector<Volume*>& Volumes() const { return m_volumes; }
    [[nodiscard]] bool IsLiveCollider(size_t index) const
    { return m_colliderLifetimes[index].IsAlive(m_colliders[index]); }
    /// @}

    struct ColliderSlot {
        ColliderInstance collider; ///< このスロットが保持するコライダー登録。
        ColliderLifetime lifetime; ///< 登録の形状と剛体の寿命を検証する弱参照。
        uint32_t generation = 1; ///< このスロットの再利用を区別する世代番号。
        bool touched = false; ///< 今回の Scene 同期で既存の登録を維持したかどうか。
        bool occupied = false; ///< このスロットが有効なコライダー登録を保持しているかどうか。
    };
    /// @brief ハンドルで引くコライダー登録のスロット配列。診断がハンドルを引くために読む。
    [[nodiscard]] const std::vector<ColliderSlot>& ColliderSlots() const { return m_colliderPool; }

private:
    struct BodySlot {
        RigidBody* body = nullptr;  ///< @note 所有権は RigidBodyComponent が持つ。登録簿は非所有参照のみ保持する。
        std::weak_ptr<const void> lifetime; ///< 非所有の剛体が破棄されたかを調べる寿命トークン。
        uint32_t generation = 1; ///< このスロットの再利用を区別する世代番号。
        bool touched = false; ///< 今回の Scene 同期で既存の登録を維持したかどうか。
    };
    struct VolumeSlot {
        std::unique_ptr<Volume> volume;  ///< @note Volume は PhysicsSystem が毎フレーム生成する使い捨て。登録簿が所有する。
        uint32_t generation = 1; ///< このスロットの再利用を区別する世代番号。
        bool touched = false; ///< 今回の Scene 同期で既存の登録を維持したかどうか。
    };

    void RebuildViews();

    std::vector<RigidBody*>       m_bodies; ///< シミュレーションに参加する剛体の非所有ビュー。
    std::vector<ColliderInstance> m_colliders; ///< シミュレーションと問い合わせで走査するコライダー登録のビュー。
    std::vector<ColliderLifetime> m_colliderLifetimes; ///< m_colliders と同じ添字で形状と剛体の寿命を検証する保管表。
    std::vector<Volume*>          m_volumes; ///< シミュレーションに作用するボリュームの非所有ビュー。
    std::vector<BodySlot> m_bodyPool; ///< ハンドルで引く剛体登録のスロット配列。
    std::vector<ColliderSlot> m_colliderPool; ///< ハンドルで引くコライダー登録のスロット配列。
    std::vector<VolumeSlot> m_volumePool; ///< ハンドルで引くボリューム登録の所有スロット配列。
    ConstraintRegistry m_constraints; ///< 同期と物理解決に使う拘束の登録簿。
    bool m_sceneChanged = false; ///< @note 追加・削除など接触集合が変わり得る同期変更があったか
    bool m_retirementPending = false; ///< 借用した個体の登録を解除したが、依存する状態の破棄を World が未処理かどうか。
};

} // namespace fbzz::physics
