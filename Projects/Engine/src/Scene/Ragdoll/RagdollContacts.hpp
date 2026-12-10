/// @file    RagdollContacts.hpp
/// @brief   ラグドールの接触探索・XPBD 接触の生成と、World の相手へ返す反作用。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include "RagdollBoxCollider.hpp"
#include <Engine/Scene/Ragdoll/RagdollProfile.hpp>
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Solver/ContactPoint.hpp>
#include <Physics/Solver/XPBD/XPBDContact.hpp>

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace fbzz::scene {

/// @note 解いた接触が «平らな静的支持面» かどうか。Passive の支持判定と立位制限の補正率が使う。
[[nodiscard]] bool IsFlatSupportContact(const physics::XPBDContact& contact, const physics::Collider* surface,
                                        const math::Vector3& up);

/// @brief 低速でも硬い支持を保つのに要る substep 数の上限。これ以下を «粗い» substep とみなす。
inline constexpr int kCoarseSupportSubsteps = 12;

/// @brief RagdollRig が所有する接触の状態。剛体の形状から接触点を探し、XPBD 接触へ変換して
/// @brief ソルバへ渡し、World 側の動的な相手へ返す反作用の力積を溜める。
/// @note 剛体・ソルバ・操作は RagdollRig の持ち物を借りる (友達クラス)。接触の状態そのものはここだけが書く。
class RagdollContacts {
public:
    /// @note 前 substep の接触の位置と摩擦の持ち越しに使う、1 接触ぶんの記録。
    struct CachedContact {
        const physics::Collider* a=nullptr;
        const physics::Collider* b=nullptr;
        std::weak_ptr<const void> lifetimeA,lifetimeB,bodyA,bodyB;
        math::Vector3 localPoint;
        math::Vector3 otherPoint;
        physics::XPBDContact contact;
        bool used=false;
    };

    explicit RagdollContacts(RagdollRig& rig);

    void SetSettings(const RagdollContactSettings& settings) { m_contactSettings = settings; }
    [[nodiscard]] const RagdollContactSettings& Settings() const { return m_contactSettings; }
    void SetIgnoredColliders(std::vector<const physics::Collider*> colliders) { m_ignoredColliders = std::move(colliders); }
    void SetIgnoredBody(physics::RigidBody* body) { m_ignoredBody = body; }

    /// @brief 全状態を捨てる。RagdollRig::Clear から呼ぶ。
    void Clear();
    /// @brief 今ある接触と持ち越しの記録だけを捨てる。剛体を瞬間移動させるときに使う。
    void DiscardContacts();
    /// @brief 剛体の補助形状を組み、組んだ時点で重なっている組を自己衝突から外す。
    void Build(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile);

    /// @brief このフレームの接触を作り直す。Step の前に毎フレーム呼ぶ。
    /// @param[in] world null で «世界と当たらない»。次の Step が返るまで生存すること。
    void Refresh(physics::World* world);
    /// @brief World の相手へ未反映の力積を返す。
    void ApplyReactions();

    [[nodiscard]] physics::World* ContactWorld() const { return m_contactWorld; }
    void ForgetWorld() { m_contactWorld = nullptr; }
    /// @brief 今の substep の接触を作り直す。Step の substep 境界から呼ぶ。
    void Rebuild(physics::World* world);

    [[nodiscard]] const std::vector<physics::XPBDContact>& Contacts() const { return m_contacts; }
    [[nodiscard]] std::vector<physics::XPBDContact>& MutableContacts() { return m_contacts; }
    /// @note 添字は Contacts() と対。
    [[nodiscard]] const std::vector<CachedContact>& Cache() const { return m_contactCache; }
    [[nodiscard]] const std::vector<physics::ColliderInstance>& Instances() const { return m_instances; }
    [[nodiscard]] int CountTouching() const;

private:
    struct ContactReaction {
        physics::RigidBody* body = nullptr;
        math::Vector3 impulse;
        math::Vector3 point;
    };

    void BuildShapeInstances();
    void CollectWorldPairs(physics::World& world);
    void CollectSelfPairs();
    /// @note 自己衝突を許す組か。先祖–子孫の距離と、組んだ時点での重なりで決まる。
    [[nodiscard]] bool AllowsSelfContact(int a, int b) const;
    void MakeContacts();
    void AccumulateReactions();

    /// @brief 1 つの接触点を、ラグドール側の剛体を基準にそろえた作業用の値。
    struct ContactCandidate {
        physics::RigidBody* body = nullptr; ///< ラグドール側の剛体。押し出される側。
        physics::RigidBody* other = nullptr; ///< 相手の剛体。静的な地形などなら null。
        const RagdollRig::BodyLink* ownLink = nullptr; ///< body に対応する剛体の対応表。
        const physics::Collider* ownCollider = nullptr; ///< ラグドール側で当たった形状。
        const physics::Collider* otherCollider = nullptr; ///< 相手側で当たった形状。
        math::Vector3 normal; ///< 相手から body へ向く法線。
        math::Vector3 worldPoint; ///< 接触点 (ワールド空間 [m])。
        float depth = 0.0f; ///< 貫通の深さ [m]。
        bool solveOther = false; ///< 相手も自分の骨なら true。双方を動かす。
        bool externalBox = false; ///< 箱のボディに外部の形状が接触している場合 true。
    };
    /// @brief 接触点を ContactCandidate へそろえる。どちらもラグドールのボディでなければ false。
    [[nodiscard]] bool ResolveCandidate(const physics::ContactPoint& point, ContactCandidate& c) const;
    /// @brief 箱に付けた補助球の接触を、箱本体の接触と整合させる。
    void AlignProbeContact(ContactCandidate& c) const;
    /// @brief 面をまたいだ補助球の接触を、箱本体と同じ側へ押し戻すべきかを調べる。
    [[nodiscard]] bool ShouldFlipProbe(const ContactCandidate& c, const RagdollBoxCollider& box, bool crossedMeshFace) const;
    /// @brief 箱自身の接触を、各頂点の高さで貫通の深さを評価し直して補正する。深さが 0 以下なら false。
    [[nodiscard]] bool RefineBoxContact(ContactCandidate& c) const;
    /// @brief 材質から摩擦と反発を決め、ソルバー用の接触を m_contacts へ追加して返す。
    physics::XPBDContact& AddSolverContact(const physics::ContactPoint& point, const ContactCandidate& c);
    /// @brief 前フレームの接触と対応付けて摩擦を引き継ぎ、今回の接触の記録を m_contactCache へ追加する。
    void RecordCachedContact(const ContactCandidate& c, physics::XPBDContact& contact);

    RagdollRig& m_rig; ///< 剛体・ソルバ・操作を借りる所有者。この接触状態より長く生きる。

    /// @note 自分のカプセルと両端球を ColliderInstance にしたもの。NarrowPhase の入力。
    /// @note **CollisionPair が中身を指すので、Build 以外で再確保しないこと。**
    std::vector<physics::ColliderInstance> m_instances; ///< 各 BodyLink の instanceIndex が本体を指し、カプセルだけ両端の補助球を後続させる。
    std::vector<physics::XPBDContact>      m_contacts; ///< このフレームの接触。実体はここが持ち、ソルバへは非所有ポインタで渡す。
    std::vector<CachedContact> m_contactCache; ///< 前 substep の接触の記録。添字は m_contacts と対。
    std::vector<CachedContact> m_previousContacts; ///< 一つ前の接触の記録。摩擦の持ち越し相手を探すために使う。
    std::vector<physics::CollisionPair>    m_pairs; ///< 広域の候補として今回残ったコライダーの組。
    std::vector<physics::AABB>             m_selfContactBounds; ///< 自己衝突の候補を絞る各剛体の境界。
    std::vector<physics::ContactPoint>     m_contactPoints; ///< NarrowPhase が返した接触点。
    std::vector<ContactReaction>           m_contactReactions; ///< World の動的な相手へ未反映の力積。
    physics::World*                        m_contactWorld = nullptr; ///< Refresh から次の Step 終了までの非所有参照。
    /// @note 組んだ時点で既に重なっている剛体の組。自己衝突から永久に外す。
    /// @note 添字は a * 剛体数 + b (a < b)。
    std::vector<bool>                      m_selfOverlapAtBuild; ///< 組んだ時点で重なっていた剛体の組の表。
    RagdollContactSettings                 m_contactSettings; ///< 接触の作り方の設定。
    std::vector<const physics::Collider*>  m_ignoredColliders; ///< 当てないコライダー。自分の GameObject が持つもの。
    physics::RigidBody*                    m_ignoredBody = nullptr; ///< 当てない剛体。非所有。
};

} // namespace fbzz::scene
