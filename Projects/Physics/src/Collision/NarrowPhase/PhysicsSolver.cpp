/// @file    PhysicsSolver.cpp
/// @brief   形状ペアの詳細衝突判定と接触マニフォールドの生成。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace fbzz::physics
{
    namespace
    {
        struct ContactManifold
        {
            ContactPoint points[4]; ///< 同じ形状ペアから生成した接触点を格納する固定長配列。
            int count = 0; ///< points の先頭から使用中の接触点数。
        };

        void AddManifoldPoint(ContactManifold& manifold, const ContactPoint& base,
                              const math::Vector3& point)
        {
            ContactPoint cp = base;
            cp.point = point;
            manifold.points[manifold.count++] = cp;
        }

        ContactManifold BuildAABBManifold(const AABB& aabbA, const AABB& aabbB,
                                          const ContactPoint& base)
        {
            constexpr float EPS = 1e-5f;

            // 両箱が重なる範囲から、接触法線に垂直な長方形の端を求める。
            ContactManifold manifold;
            const float minX = std::max(aabbA.min.x, aabbB.min.x);
            const float maxX = std::min(aabbA.max.x, aabbB.max.x);
            const float minY = std::max(aabbA.min.y, aabbB.min.y);
            const float maxY = std::min(aabbA.max.y, aabbB.max.y);
            const float minZ = std::max(aabbA.min.z, aabbB.min.z);
            const float maxZ = std::min(aabbA.max.z, aabbB.max.z);

            auto AddRect = [&](float fixed, int axis)
            {
                float u0 = minX;
                float u1 = maxX;
                float v0 = minZ;
                float v1 = maxZ;

                if (axis == 0)
                {
                    u0 = minY;
                    u1 = maxY;
                }
                else if (axis == 2)
                {
                    v0 = minY;
                    v1 = maxY;
                }

                if ((u1 - u0) <= EPS || (v1 - v0) <= EPS)
                {
                    AddManifoldPoint(manifold, base, base.point);
                    return;
                }

                const float us[2] = { u0, u1 };
                const float vs[2] = { v0, v1 };
                for (float u : us)
                {
                    for (float v : vs)
                    {
                        if (axis == 0) {
                            AddManifoldPoint(manifold, base, { fixed, u, v });
                        }
                        else if (axis == 1) {
                            AddManifoldPoint(manifold, base, { u, fixed, v });
                        }
                        else {
                            AddManifoldPoint(manifold, base, { u, v, fixed });
                        }
                    }
                }
            };

            if (std::abs(base.normal.x) > 0.5f) {
                AddRect(base.point.x, 0);
            }
            else if (std::abs(base.normal.y) > 0.5f) {
                AddRect(base.point.y, 1);
            }
            else {
                AddRect(base.point.z, 2);
            }

            if (manifold.count == 0) {
                AddManifoldPoint(manifold, base, base.point);
            }

            // 補正量を全接触点に分け、点を増やしても箱全体の位置補正が増えないようにする。
            const float weight = 1.0f / static_cast<float>(manifold.count);
            for (int i = 0; i < manifold.count; ++i) {
                manifold.points[i].positionCorrectionWeight = weight;
            }

            return manifold;
        }

        bool IsPointInsideOBB(const math::Vector3& point, const OBBCollider& box, float tolerance)
        {
            const math::Vector3 delta = point - box.GetCenter();
            const float halfExtents[] = {box.m_halfExtents.x, box.m_halfExtents.y, box.m_halfExtents.z};
            for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
            {
                const float projection = math::Vector3::Dot(delta, box.GetAxis(axisIndex));
                if (std::abs(projection) > halfExtents[axisIndex] + tolerance) {
                    return false;
                }
            }
            return true;
        }

        void AddUniqueManifoldPoint(ContactManifold& manifold, const ContactPoint& base,
                                    const math::Vector3& point)
        {
            constexpr float MATCH_RADIUS_SQ = 1e-4f;
            for (int i = 0; i < manifold.count; ++i)
            {
                if ((manifold.points[i].point - point).LengthSq() <= MATCH_RADIUS_SQ) {
                    return;
                }
            }

            if (manifold.count < 4) {
                AddManifoldPoint(manifold, base, point);
            }
        }

        ContactManifold BuildOBBManifold(const OBBCollider& a, const OBBCollider& b,
                                         const ContactPoint& base)
        {
            ContactManifold manifold;
            const float tolerance = std::max(base.depth, 0.01f) + 1e-4f;
            const auto cornersA = a.GetCorners();
            const auto cornersB = b.GetCorners();

            for (const math::Vector3& point : cornersA)
            {
                if (IsPointInsideOBB(point, b, tolerance)) {
                    AddUniqueManifoldPoint(manifold, base, point);
                }
            }
            for (const math::Vector3& point : cornersB)
            {
                if (IsPointInsideOBB(point, a, tolerance)) {
                    AddUniqueManifoldPoint(manifold, base, point);
                }
            }

            if (manifold.count == 0) {
                AddManifoldPoint(manifold, base, base.point);
            }

            const float weight = 1.0f / static_cast<float>(manifold.count);
            for (int i = 0; i < manifold.count; ++i) {
                manifold.points[i].positionCorrectionWeight = weight;
            }

            return manifold;
        }

        /// @note 判定関数が期待する引数順。メッシュと高さ場は凸包と組む場合も B 側に置く。
        int ContactShapeOrder(ColliderType type)
        {
            switch (type)
            {
            case ColliderType::SPHERE:
                return 0;
            case ColliderType::AABB:
                return 1;
            case ColliderType::OBB:
                return 2;
            case ColliderType::CAPSULE:
                return 3;
            case ColliderType::CYLINDER:
                return 4;
            case ColliderType::CONVEX_HULL:
                return 5;
            case ColliderType::TRIANGLE_MESH:
                return 6;
            case ColliderType::HEIGHT_FIELD:
                return 7;
            }
            return 8;
        }

        constexpr int CONTACT_SHAPE_COUNT = 8; ///< 判定表の一辺。ColliderType の種類数と一致させる。

        /// @brief 形状の組ごとの詳細判定を型消去して並べる関数の型。
        using PairTestFn = bool (*)(PhysicsSolver&, const Collider&, const Collider&, ContactPoint&);
        /// @brief ContactShapeOrder(A) と ContactShapeOrder(B) で引く判定表。空の枠は判定しない組を表す。
        using ContactTestTable = std::array<std::array<PairTestFn, CONTACT_SHAPE_COUNT>, CONTACT_SHAPE_COUNT>;

        /// @brief 形状ごとの判定関数 (メンバー関数ポインター) を、基底参照から呼べる関数へ包む。
        /// @note 判定関数本体は組ごとのまま残し、ここでは基底参照を具象型へ戻して転送するだけ。
        template<typename ShapeA, typename ShapeB, auto TestFn>
        bool InvokePairTest(PhysicsSolver& solver, const Collider& shapeA, const Collider& shapeB,
                            ContactPoint& outContact)
        {
            return (solver.*TestFn)(static_cast<const ShapeA&>(shapeA), static_cast<const ShapeB&>(shapeB), outContact);
        }

        void AppendContact(const CollisionPair& pair, ContactPoint contact,
                           std::vector<ContactPoint>& outContacts)
        {
            contact.bodyA = pair.colliderA->body;
            contact.bodyB = pair.colliderB->body;
            contact.colliderA = pair.colliderA->collider;
            contact.colliderB = pair.colliderB->collider;
            contact.materialA = pair.colliderA->material;
            contact.materialB = pair.colliderB->material;
            contact.isTrigger = pair.colliderA->isTrigger || pair.colliderB->isTrigger;
            if (contact.bodyA && contact.bodyB)
            {
                // 形状ごとの法線を bodyB → bodyA へ揃える。
                const math::Vector3 bodyDelta = contact.bodyA->GetPosition() - contact.bodyB->GetPosition();
                if (bodyDelta.LengthSq() > 1e-8f &&
                    math::Vector3::Dot(contact.normal, bodyDelta) < 0.0f)
                {
                    contact.normal = -contact.normal;
                }
            }
            outContacts.push_back(contact);
        }
    }

    /// @brief 形状の組ごとの判定関数を引く表。PhysicsSolver の判定関数を並べるため、friend として宣言する。
    struct ContactPairTests
    {
        /// @note 判定関数は形状の順を固定して呼び、逆順の組に同じ実装を使う。
        /// @note 表の添字は (ContactShapeOrder(A), ContactShapeOrder(B))。A の順が B 以下の組だけを登録する。
        static const ContactTestTable& Table()
        {
            static const ContactTestTable testTable = [] {
                ContactTestTable table{};
                const auto set = [&table](ColliderType typeA, ColliderType typeB, PairTestFn fn) {
                    table[ContactShapeOrder(typeA)][ContactShapeOrder(typeB)] = fn;
                };
                using T = ColliderType;
                set(T::SPHERE, T::SPHERE, &InvokePairTest<SphereCollider, SphereCollider, &PhysicsSolver::TestSphereSphere>);
                set(T::SPHERE, T::AABB, &InvokePairTest<SphereCollider, AABBCollider, &PhysicsSolver::TestSphereAABB>);
                set(T::AABB, T::AABB, &InvokePairTest<AABBCollider, AABBCollider, &PhysicsSolver::TestAABBAABB>);
                set(T::SPHERE, T::OBB, &InvokePairTest<SphereCollider, OBBCollider, &PhysicsSolver::TestSphereOBB>);
                set(T::AABB, T::OBB, &InvokePairTest<AABBCollider, OBBCollider, &PhysicsSolver::TestAABBOBB>);
                set(T::OBB, T::OBB, &InvokePairTest<OBBCollider, OBBCollider, &PhysicsSolver::TestOBBOBB>);
                set(T::SPHERE, T::CAPSULE, &InvokePairTest<SphereCollider, CapsuleCollider, &PhysicsSolver::TestSphereCapsule>);
                set(T::AABB, T::CAPSULE, &InvokePairTest<AABBCollider, CapsuleCollider, &PhysicsSolver::TestAABBCapsule>);
                set(T::OBB, T::CAPSULE, &InvokePairTest<OBBCollider, CapsuleCollider, &PhysicsSolver::TestOBBCapsule>);
                set(T::CAPSULE, T::CAPSULE, &InvokePairTest<CapsuleCollider, CapsuleCollider, &PhysicsSolver::TestCapsuleCapsule>);
                set(T::SPHERE, T::CYLINDER, &InvokePairTest<SphereCollider, CylinderCollider, &PhysicsSolver::TestSphereCylinder>);
                set(T::AABB, T::CYLINDER, &InvokePairTest<AABBCollider, CylinderCollider, &PhysicsSolver::TestAABBCylinder>);
                set(T::OBB, T::CYLINDER, &InvokePairTest<OBBCollider, CylinderCollider, &PhysicsSolver::TestOBBCylinder>);
                set(T::CAPSULE, T::CYLINDER, &InvokePairTest<CapsuleCollider, CylinderCollider, &PhysicsSolver::TestCapsuleCylinder>);
                set(T::CYLINDER, T::CYLINDER, &InvokePairTest<CylinderCollider, CylinderCollider, &PhysicsSolver::TestCylinderCylinder>);
                set(T::SPHERE, T::CONVEX_HULL, &InvokePairTest<SphereCollider, ConvexHullCollider, &PhysicsSolver::TestSphereConvex>);
                set(T::AABB, T::CONVEX_HULL, &InvokePairTest<AABBCollider, ConvexHullCollider, &PhysicsSolver::TestAABBConvex>);
                set(T::OBB, T::CONVEX_HULL, &InvokePairTest<OBBCollider, ConvexHullCollider, &PhysicsSolver::TestOBBConvex>);
                set(T::CAPSULE, T::CONVEX_HULL, &InvokePairTest<CapsuleCollider, ConvexHullCollider, &PhysicsSolver::TestCapsuleConvex>);
                set(T::CYLINDER, T::CONVEX_HULL, &InvokePairTest<CylinderCollider, ConvexHullCollider, &PhysicsSolver::TestCylinderConvex>);
                set(T::CONVEX_HULL, T::CONVEX_HULL, &InvokePairTest<ConvexHullCollider, ConvexHullCollider, &PhysicsSolver::TestConvexConvex>);
                set(T::SPHERE, T::TRIANGLE_MESH, &InvokePairTest<SphereCollider, TriangleMeshCollider, &PhysicsSolver::TestSphereTriangleMesh>);
                set(T::AABB, T::TRIANGLE_MESH, &InvokePairTest<AABBCollider, TriangleMeshCollider, &PhysicsSolver::TestAABBTriangleMesh>);
                set(T::OBB, T::TRIANGLE_MESH, &InvokePairTest<OBBCollider, TriangleMeshCollider, &PhysicsSolver::TestOBBTriangleMesh>);
                set(T::CAPSULE, T::TRIANGLE_MESH, &InvokePairTest<CapsuleCollider, TriangleMeshCollider, &PhysicsSolver::TestCapsuleTriangleMesh>);
                set(T::CYLINDER, T::TRIANGLE_MESH, &InvokePairTest<CylinderCollider, TriangleMeshCollider, &PhysicsSolver::TestCylinderTriangleMesh>);
                set(T::CONVEX_HULL, T::TRIANGLE_MESH, &InvokePairTest<ConvexHullCollider, TriangleMeshCollider, &PhysicsSolver::TestConvexHullTriangleMesh>);
                set(T::SPHERE, T::HEIGHT_FIELD, &InvokePairTest<SphereCollider, HeightFieldCollider, &PhysicsSolver::TestSphereHeightField>);
                set(T::AABB, T::HEIGHT_FIELD, &InvokePairTest<AABBCollider, HeightFieldCollider, &PhysicsSolver::TestAABBHeightField>);
                set(T::OBB, T::HEIGHT_FIELD, &InvokePairTest<OBBCollider, HeightFieldCollider, &PhysicsSolver::TestOBBHeightField>);
                set(T::CAPSULE, T::HEIGHT_FIELD, &InvokePairTest<CapsuleCollider, HeightFieldCollider, &PhysicsSolver::TestCapsuleHeightField>);
                set(T::CYLINDER, T::HEIGHT_FIELD, &InvokePairTest<CylinderCollider, HeightFieldCollider, &PhysicsSolver::TestCylinderHeightField>);
                set(T::CONVEX_HULL, T::HEIGHT_FIELD, &InvokePairTest<ConvexHullCollider, HeightFieldCollider, &PhysicsSolver::TestConvexHullHeightField>);
                return table;
            }();
            return testTable;
        }
    };

    bool PhysicsSolver::HasPairTest(ColliderType typeA, ColliderType typeB)
    {
        const int orderA = ContactShapeOrder(typeA);
        const int orderB = ContactShapeOrder(typeB);
        if (orderA >= CONTACT_SHAPE_COUNT || orderB >= CONTACT_SHAPE_COUNT) {
            return false;
        }
        return ContactPairTests::Table()[(std::min)(orderA, orderB)][(std::max)(orderA, orderB)] != nullptr;
    }

    void PhysicsSolver::NarrowPhase(const std::vector<CollisionPair>& pairs,
                                    std::vector<ContactPoint>& outContacts)
    {
        const auto testOrderedPair = [this](const Collider& shapeA, ColliderType typeA,
                                           const Collider& shapeB, ColliderType typeB,
                                           ContactPoint& outContact) -> bool
        {
            const int orderA = ContactShapeOrder(typeA);
            const int orderB = ContactShapeOrder(typeB);
            if (orderA >= CONTACT_SHAPE_COUNT || orderB >= CONTACT_SHAPE_COUNT) {
                return false;
            }
            const PairTestFn test = ContactPairTests::Table()[orderA][orderB];
            return test && test(*this, shapeA, shapeB, outContact);
        };

        // 検出した法線を入力順へ戻し、面で接触する箱同士は位置補正を分ける複数の点を作る。
        for (const CollisionPair& pair : pairs)
        {
            const Collider& shapeA = *pair.colliderA->collider;
            const Collider& shapeB = *pair.colliderB->collider;
            const ColliderType typeA = shapeA.GetType();
            const ColliderType typeB = shapeB.GetType();
            const bool swapped = ContactShapeOrder(typeA) > ContactShapeOrder(typeB);

            ContactPoint baseContact;
            const bool hit = swapped
                ? testOrderedPair(shapeB, typeB, shapeA, typeA, baseContact)
                : testOrderedPair(shapeA, typeA, shapeB, typeB, baseContact);
            if (!hit) {
                continue;
            }
            if (swapped) {
                baseContact.normal = -baseContact.normal;
            }

            const auto appendManifold = [&](const ContactManifold& manifold)
            {
                for (int pointIndex = 0; pointIndex < manifold.count; ++pointIndex) {
                    AppendContact(pair, manifold.points[pointIndex], outContacts);
                }
            };
            if (typeA == ColliderType::AABB && typeB == ColliderType::AABB) {
                appendManifold(BuildAABBManifold(shapeA.GetAABB(), shapeB.GetAABB(), baseContact));
            }
            else if (typeA == ColliderType::OBB && typeB == ColliderType::OBB) {
                appendManifold(BuildOBBManifold(static_cast<const OBBCollider&>(shapeA),
                                                static_cast<const OBBCollider&>(shapeB), baseContact));
            }
            else {
                AppendContact(pair, baseContact, outContacts);
            }
        }
    }
}
