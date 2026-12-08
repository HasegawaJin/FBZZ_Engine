/// @file    RagdollContacts.cpp
/// @brief   ラグドールの接触探索・XPBD 接触の生成と、World の相手へ返す反作用。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "RagdollContacts.hpp"
#include "RagdollBoxCollider.hpp"
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Engine/Scene/Ragdoll/RagdollControls.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/World/World.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace fbzz::scene {

namespace {

/// @note 1 フレームに解く接触の上限。倒れた関節体が地形の凹みへ嵌ると際限なく増えるので、
/// @note «増えるほど遅くなる» の上限だけ決めておく。深い順ではなく作られた順に採る ─
/// @note 並べ替えるコストの方が、たまに 1 点取りこぼす害より大きい。
constexpr std::size_t kMaxContacts = 256;

physics::AABB ExpandAABB(const physics::AABB& box, float margin)
{
    const math::Vector3 pad{ margin, margin, margin };
    return physics::AABB{ box.min - pad, box.max + pad };
}

} // namespace

bool IsFlatSupportContact(const physics::XPBDContact& contact, const physics::Collider* surface,
                          const math::Vector3& up)
{
    if (contact.IsOtherSolved() || (contact.GetOther() && !contact.GetOther()->IsStatic()) || !surface) {
        return false;
    }
    const auto type = surface->GetType();
    return (type == physics::ColliderType::AABB || type == physics::ColliderType::OBB)
        && math::Vector3::Dot(contact.GetNormal(), up) >= 1.0f - 1.0e-5f;
}

RagdollContacts::RagdollContacts(RagdollRig& rig) : m_rig(rig) {}

void RagdollContacts::Clear()
{
    m_contacts.clear();
    m_contactCache.clear();
    m_previousContacts.clear();
    m_contactReactions.clear();
    m_contactWorld = nullptr;
    m_contactPoints.clear();
    m_pairs.clear();
    m_instances.clear();
    m_selfOverlapAtBuild.clear();
}

void RagdollContacts::DiscardContacts()
{
    m_contacts.clear();
    m_contactCache.clear();
    m_previousContacts.clear();
}

int RagdollContacts::CountTouching() const
{
    int count = 0;
    for (const auto& contact : m_contacts) {
        if (contact.IsTouching()) {
            ++count;
        }
    }
    return count;
}

void RagdollContacts::Build(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile)
{
    BuildShapeInstances();

    // 組んだ時点で重なっている組は自己衝突から永久に外す。関節で繋がっていなくても
    // 肩と胸のように «元から重ねてある» 組があり、当てると起動した瞬間に押し合って自壊する。
    const std::size_t bodyCount = m_rig.m_bodies.size();
    m_selfOverlapAtBuild.assign(bodyCount * bodyCount, false);
    for (std::size_t a = 0; a < bodyCount; ++a) {
        m_rig.m_bodies[a].collider->Update(m_rig.m_bodies[a].body->GetPosition(),
                                           m_rig.m_bodies[a].body->GetRotation());
    }
    for (std::size_t a = 0; a < bodyCount; ++a) {
        for (std::size_t b = a + 1; b < bodyCount; ++b) {
            if (!m_rig.m_bodies[a].collider->GetAABB().Overlaps(m_rig.m_bodies[b].collider->GetAABB())) {
                continue;
            }
            m_selfOverlapAtBuild[a * bodyCount + b] = true;
            m_selfOverlapAtBuild[b * bodyCount + a] = true;
        }
    }

    for (const auto& pair : profile.collisionExclusions) {
        int a=-1,b=-1;
        for (std::size_t i=0;i<m_rig.m_bodies.size();++i) {
            const auto& name=bones[static_cast<std::size_t>(m_rig.m_bodies[i].boneIndex)].name;
            if (name==pair.bodyA) {
                a=static_cast<int>(i);
            }
            if (name==pair.bodyB) {
                b=static_cast<int>(i);
            }
        }
        if (a>=0 && b>=0) {
            m_selfOverlapAtBuild[static_cast<std::size_t>(a)*bodyCount+static_cast<std::size_t>(b)]=true;
            m_selfOverlapAtBuild[static_cast<std::size_t>(b)*bodyCount+static_cast<std::size_t>(a)]=true;
        }
    }
}

void RagdollContacts::BuildShapeInstances()
{
    m_instances.clear();
    m_instances.reserve(m_rig.m_bodies.size() * 9);

    for (RagdollRig::BodyLink& link : m_rig.m_bodies) {
        const float half = link.halfHeight;
        link.instanceIndex = m_instances.size();

        physics::ColliderInstance capsule;
        capsule.collider = link.collider.get();
        capsule.body     = link.body.get();
        capsule.material = &m_contactSettings.surface;
        m_instances.push_back(capsule);
        if (link.shape==RagdollBodyShape::BOX) {
            auto& box=static_cast<RagdollBoxCollider&>(*link.collider);
            for (std::size_t i=0;i<box.m_corners.size();++i) {
                auto corner=capsule;
                corner.collider=&box.m_corners[i];
                corner.centerOffset=box.m_offsets[i];
                m_instances.push_back(corner);
            }
        }

        for (int end = 0; end < 2; ++end) {
            if (!link.caps[end]) {
                continue;
            }
            physics::ColliderInstance cap;
            cap.collider     = link.caps[end].get();
            cap.body         = link.body.get();
            cap.material     = &m_contactSettings.surface;
            cap.centerOffset = { 0.0f, end == 0 ? half : -half, 0.0f };
            m_instances.push_back(cap);
        }
    }
}

void RagdollContacts::Refresh(physics::World* world)
{
    m_contactWorld = world;
    m_contactReactions.clear();
    Rebuild(world);
}

void RagdollContacts::Rebuild(physics::World* world)
{
    FBZZ_PROFILE_SCOPE("RagdollContacts::Rebuild");
    m_rig.m_solver.ClearTransient();
    for (std::size_t i=0;i<m_contacts.size() && i<m_contactCache.size();++i) {
        m_contactCache[i].contact=m_contacts[i];
    }
    m_rig.m_controls->RegisterGrabs(m_rig.m_solver);
    m_previousContacts.swap(m_contactCache);
    m_contactCache.clear();
    for (auto& cached:m_previousContacts) {
        cached.used=false;
    }
    m_contacts.clear();
    m_contactPoints.clear();
    m_pairs.clear();
    if (m_instances.empty()) {
        return;
    }

    for (auto& link:m_rig.m_bodies) if (link.shape==RagdollBodyShape::BOX) {
        auto& box=static_cast<RagdollBoxCollider&>(*link.collider);
        box.m_probeMargin=std::max(m_contactSettings.margin,0.0f);
        for (auto& corner:box.m_corners) {
            corner.m_radius=box.m_cornerRadius+box.m_probeMargin;
        }
    }

    // 形状を今の姿勢へ同期する。NarrowPhase はコライダーが覚えているワールド形状を見るので、
    // ここを飛ばすと «前フレームの位置で当たり判定する» ことになる。
    for (const physics::ColliderInstance& instance : m_instances) {
        const math::Quaternion rotation = instance.body->GetRotation();
        instance.collider->Update(
            instance.body->GetPosition() + rotation * instance.centerOffset, rotation);
    }

    if (world && (m_contactSettings.world || m_contactSettings.dynamic)) {
        CollectWorldPairs(*world);
    }
    if (m_contactSettings.self) {
        CollectSelfPairs();
    }
    if (m_pairs.empty()) {
        return;
    }

    // PhysicsSolver は状態を持たないので、呼ぶたびに作ってよい。
    physics::PhysicsSolver narrowPhase;
    {
        FBZZ_PROFILE_SCOPE("RagdollContacts::NarrowPhase");
        narrowPhase.NarrowPhase(m_pairs, m_contactPoints);
    }
    MakeContacts();
}

void RagdollContacts::CollectWorldPairs(physics::World& world)
{
    FBZZ_PROFILE_SCOPE("RagdollContacts::CollectWorldPairs");
    m_rig.m_controls->UpdateContactExclusions(world);
    // 全身を包む球で 1 回だけ問い合わせる。OverlapSphere は全コライダーを線形に走査する
    // ため、剛体ごと (骨 20 個) に引くと 20 往復で «コライダー総数 × 20» になり、
    // アリーナ 1 枚を拾うために払う額として割に合わない。粗く 1 回拾ってから、
    // こちらで AABB を突き合わせる方が安い。
    physics::AABB bounds = m_instances.front().collider->GetAABB();
    for (const physics::ColliderInstance& instance : m_instances) {
        bounds = bounds.Merge(instance.collider->GetAABB());
    }
    bounds = ExpandAABB(bounds, m_contactSettings.margin);

    const bool wantStatic  = m_contactSettings.world;
    const bool wantDynamic = m_contactSettings.dynamic;

    const std::vector<const physics::ColliderInstance*> candidates =
        world.Query().OverlapSphere(bounds.Center(), bounds.Extents().Length(),
            [&](const physics::ColliderInstance& candidate) {
                if (!candidate.collider || candidate.isTrigger) {
                    return false;
                }
                if (m_ignoredBody && candidate.body == m_ignoredBody) {
                    return false;
                }
                if (m_rig.m_controls->IgnoresContactsWith(candidate.body)) {
                    return false;
                }
                // 静的 = World が積分しないもの。地形も «剛体を持たないコライダー» なのでここ。
                const bool isStatic = !candidate.body || candidate.body->IsStatic();
                if (isStatic ? !wantStatic : !wantDynamic) {
                    return false;
                }
                return std::none_of(m_ignoredColliders.begin(), m_ignoredColliders.end(), [&](const physics::Collider* ignored) {
                    return ignored == candidate.collider;
                });
            });
    if (candidates.empty()) {
        return;
    }

    for (std::size_t i = 0; i < m_instances.size(); ++i) {
        const physics::AABB own =
            ExpandAABB(m_instances[i].collider->GetAABB(), m_contactSettings.margin);
        for (const physics::ColliderInstance* candidate : candidates) {
            if (!own.Overlaps(candidate->collider->GetAABB())) {
                continue;
            }
            m_pairs.push_back(physics::CollisionPair{ &m_instances[i], candidate });
        }
    }
}

void RagdollContacts::CollectSelfPairs()
{
    // 自己衝突は各部位の本体だけを見る。補助球まで当てると同じ重なりを複数回
    // 報告することになり、押し戻しがそのぶん硬くなる。
    // BuildShapeInstances が «剛体 1 個につきカプセル → 端 → 端» の順で並べるので、
    // 本体の ColliderInstance は各剛体の instanceIndex で引く。
    const std::size_t count = m_rig.m_bodies.size();
    m_selfContactBounds.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        m_selfContactBounds[i] = m_rig.m_bodies[i].collider->GetAABB();
    }

    for (std::size_t a = 0; a < count; ++a) {
        for (std::size_t b = a + 1; b < count; ++b) {
            if (!m_selfContactBounds[a].Overlaps(m_selfContactBounds[b])) {
                continue;
            }
            if (!AllowsSelfContact(static_cast<int>(a), static_cast<int>(b))) {
                continue;
            }
            m_pairs.push_back(physics::CollisionPair{ &m_instances[m_rig.m_bodies[a].instanceIndex], &m_instances[m_rig.m_bodies[b].instanceIndex] });
        }
    }
}

bool RagdollContacts::AllowsSelfContact(int a, int b) const
{
    const std::size_t count = m_rig.m_bodies.size();
    if (m_selfOverlapAtBuild.size() == count * count &&
        m_selfOverlapAtBuild[static_cast<std::size_t>(a) * count + static_cast<std::size_t>(b)]) {
        return false;
    }

    // 関節グラフ上の距離。先祖を selfSkip 段まで遡って相手に当たれば «繋がっている» 扱い。
    const int skip = std::max(m_contactSettings.selfSkip, 0);
    for (int side = 0; side < 2; ++side) {
        int from      = side == 0 ? a : b;
        const int to  = side == 0 ? b : a;
        for (int step = 0; step <= skip && from >= 0; ++step) {
            if (from == to) {
                return false;
            }
            from = m_rig.m_bodies[static_cast<std::size_t>(from)].parentBody;
        }
    }
    return true;
}

void RagdollContacts::MakeContacts()
{
    FBZZ_PROFILE_SCOPE("RagdollContacts::MakeContacts");
    // 物理ワールドから集めた接触点を、ラグドールのボディが関わるものだけソルバー用の接触へ変換する。
    // トリガーと、どちらもラグドールのボディでない組は除き、接触数には上限を設ける。
    for (const physics::ContactPoint& point : m_contactPoints) {
        if (point.isTrigger) {
            continue;
        }
        if (m_contacts.size() >= kMaxContacts) {
            break;
        }

        const int indexA = m_rig.OwnBodyIndex(point.bodyA);
        const int indexB = m_rig.OwnBodyIndex(point.bodyB);
        if (indexA < 0 && indexB < 0) {
            continue;
        }

        // 法線は B → A。押し出される側をこちらに揃えると、拘束は片側だけを見ればよくなる。
        physics::RigidBody* body   = indexA >= 0 ? point.bodyA : point.bodyB;
        physics::RigidBody* other  = indexA >= 0 ? point.bodyB : point.bodyA;
        math::Vector3 normal = indexA >= 0 ? point.normal : -point.normal;
        // 相手も自分の骨なら双方を動かす。World が積分している剛体は動かさない
        // (同じフレームで 2 回進んでしまう。反作用は ApplyContactReactions で返す)。
        const bool solveOther = indexA >= 0 && indexB >= 0;
        math::Vector3 worldPoint=point.point;
        float depth=point.depth;
        const auto& ownLink=m_rig.m_bodies[static_cast<std::size_t>(indexA>=0 ? indexA : indexB)];
        const auto* ownCollider=indexA>=0 ? point.colliderA : point.colliderB;
        const auto* otherCollider = indexA >= 0 ? point.colliderB : point.colliderA;
        // 箱のボディに外部との接触が来たとき、箱本体と補助球の接触を整合させる。面をまたいだ補助球は、箱本体と同じ側へ押し戻す。
        const bool externalBox = !solveOther && ownLink.shape == RagdollBodyShape::BOX;
        if (externalBox && ownCollider && ownCollider != ownLink.collider.get()
            && ownCollider->GetType() == physics::ColliderType::SPHERE) {
            const auto& box = static_cast<const RagdollBoxCollider&>(*ownLink.collider);
            const auto& probe = static_cast<const physics::SphereCollider&>(*ownCollider);
            const bool heightField = otherCollider && otherCollider->GetType() == physics::ColliderType::HEIGHT_FIELD;
            const bool crossedMeshFace = otherCollider && otherCollider->GetType() == physics::ColliderType::TRIANGLE_MESH
                && math::Vector3::Dot(normal, box.GetCenter() - worldPoint) < 0.0f;
            if (heightField || crossedMeshFace) {
                // 面をまたいだ頂点の補助球は、箱本体と同じ側へ押し戻す。
                for (const auto& primary : m_contactPoints) {
                    const bool ownA = primary.bodyA == body && primary.colliderA == &box && primary.colliderB == otherCollider;
                    const bool ownB = primary.bodyB == body && primary.colliderB == &box && primary.colliderA == otherCollider;
                    if (!ownA && !ownB) {
                        continue;
                    }
                    const auto primaryNormal = ownA ? primary.normal : -primary.normal;
                    const float alignment = math::Vector3::Dot(normal, primaryNormal);
                    if (alignment >= 0.0f) {
                        break;
                    }
                    if (crossedMeshFace) {
                        // メッシュ内の別の面を反転しないよう、SAT の押し戻し先と補助球の接触面を照合する。
                        const auto support = box.SupportPoint(-primaryNormal);
                        const float planeOffset = math::Vector3::Dot(worldPoint - support, primaryNormal) - primary.depth;
                        if (alignment > -0.9999f || std::abs(planeOffset) > 0.001f) {
                            break;
                        }
                    }
                    normal = -normal;
                    depth = 2.0f * probe.m_radius - depth;
                    break;
                }
            }
            depth -= box.m_probeMargin;
        }
        // 箱自身の接触は、支持面を 1 点へ潰さず各頂点の高さで貫通の深さを評価し直す。地形との接触では底面の支持位置の平均を接触点にする。
        if (externalBox && ownCollider == ownLink.collider.get()) {
            // NarrowPhase の支持面を1点へ潰さない。自身の頂点なら、各頂点の高さで貫通を評価する。
            const auto corners=static_cast<const physics::OBBCollider&>(*ownCollider).GetCorners();
            float lowest=math::Vector3::Dot(corners[0],normal);
            for (const auto& corner:corners) {
                lowest=std::min(lowest,math::Vector3::Dot(corner,normal));
            }
            bool projectToSurface=false;
            if (otherCollider && otherCollider->GetType()==physics::ColliderType::HEIGHT_FIELD) {
                projectToSurface=true;
                // 地形の単点 SAT は支持面上の点を保証しないため、底面の支持位置で受ける。
                worldPoint=math::Vector3::ZERO;
                int count=0;
                for (const auto& corner:corners) {
                    if (math::Vector3::Dot(corner, normal) <= lowest + 0.001f) {
                        worldPoint += corner;
                        ++count;
                    }
                }
                if (count>0) {
                    worldPoint=worldPoint*(1.0f/static_cast<float>(count));
                }
            }
            for (const auto& corner:corners) {
                if ((corner-worldPoint).LengthSq()<1.0e-8f) {
                    depth-=math::Vector3::Dot(corner,normal)-lowest;
                    projectToSurface=true;
                    break;
                }
            }
            if (depth<=0.0f) {
                continue;
            }
            // 自身の貫通頂点を相手の接触面へ戻す。IK と支持観測へ、床の内側の点を返さない。
            if (projectToSurface) {
                worldPoint+=normal*depth;
            }
        }

        // 双方の材質があれば摩擦・反発を合成し、無ければ接触設定の既定値を使う。
        const bool hasMaterials = point.materialA && point.materialB;
        const float friction = hasMaterials
            ? physics::PhysicsMaterial::CombineFriction(*point.materialA, *point.materialB)
            : m_contactSettings.surface.dynamicFriction;
        const float restitution = hasMaterials
            ? physics::PhysicsMaterial::CombineRestitution(*point.materialA, *point.materialB)
            : m_contactSettings.surface.restitution;

        const float staticFriction=hasMaterials
            ? physics::PhysicsMaterial::CombineStaticFriction(*point.materialA,*point.materialB)
            : m_contactSettings.surface.staticFriction;
        // ソルバー用の接触を作る。
        m_contacts.emplace_back();
        auto& contact=m_contacts.back();
        contact.Set(body,other,solveOther,worldPoint,normal,depth,friction,restitution);
        contact.SetStaticFriction(staticFriction);
        contact.SetContactSlop(std::min(m_contactSettings.margin,0.001f));
        // 前フレームの接触を、近い点どうしで対応付けて摩擦の状態を引き継ぐ。形状や剛体が破棄されていれば対応付けない。
        CachedContact cached;
        cached.a=indexA>=0 ? point.colliderA : point.colliderB;
        cached.b=indexA>=0 ? point.colliderB : point.colliderA;
        cached.localPoint=body->GetRotation().Inverse()*(worldPoint-body->GetPosition());
        cached.otherPoint=other ? other->GetRotation().Inverse()*(worldPoint-other->GetPosition()) : worldPoint;
        cached.bodyA=body->ObserveLifetime();
        if (other) {
            cached.bodyB=other->ObserveLifetime();
        }
        if (cached.a) {
            cached.lifetimeA=cached.a->ObserveLifetime();
        }
        if (cached.b) {
            cached.lifetimeB=cached.b->ObserveLifetime();
        }
        float nearest=0.02f*0.02f;
        CachedContact* match=nullptr;
        for (auto& old:m_previousContacts) {
            if (old.used || old.a!=cached.a || old.b!=cached.b || old.bodyA.expired()
                || (other && old.bodyB.expired()) || (old.a && old.lifetimeA.expired())
                || (old.b && old.lifetimeB.expired())) {
                continue;
            }
            const float distance=(old.localPoint-cached.localPoint).LengthSq()
                +(old.otherPoint-cached.otherPoint).LengthSq();
            if (distance < nearest) {
                nearest = distance;
                match = &old;
            }
        }
        if (match) {
            contact.ContinueFrictionFrom(match->contact);
            match->used = true;
        }
        cached.contact=contact;
        m_contactCache.push_back(std::move(cached));
    }

    // 実体が出揃ってからソルバへ渡す。作りながら渡すと、再確保で全部が宙を指す。
    for (physics::XPBDContact& contact : m_contacts) {
        m_rig.m_solver.AddTransient(&contact);
    }
}

void RagdollContacts::AccumulateReactions()
{
    for (physics::XPBDContact& contact : m_contacts) {
        physics::RigidBody* other = contact.GetOther();
        if (!other || contact.IsOtherSolved() || other->IsStatic()) {
            continue;
        }

        const math::Vector3 impulse = contact.TakeReactionImpulse();
        if (impulse.LengthSq() <= 0.0f) {
            continue;
        }
        m_contactReactions.push_back({ other, impulse, contact.ContactPointWorld() });
    }
}

void RagdollContacts::ApplyReactions()
{
    AccumulateReactions();
    for (const auto& reaction : m_contactReactions) {
        reaction.body->ApplyImpulseAtPoint(reaction.impulse, reaction.point);
    }
    m_contactReactions.clear();
}

} // namespace fbzz::scene
