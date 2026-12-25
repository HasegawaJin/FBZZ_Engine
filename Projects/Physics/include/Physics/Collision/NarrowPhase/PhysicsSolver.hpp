/// @file    PhysicsSolver.hpp
/// @brief   衝突検出 (Broad/Narrow フェーズ) と衝突解決 (PGS インパルスベース)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <functional>
#include <Physics/Solver/ContactPoint.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Collision/Shapes/AABBCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/NarrowPhase/EPA.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <vector>
#include <memory>

namespace fbzz::physics
{
    struct BroadPhaseDebugRequest;
    struct BroadPhaseDebugSnapshot;
    struct ContactPairTests;

    class PhysicsSolver
    {
    public:
        /// @brief 広域判定の索引を空にしたソルバーを作る。
        FBZZ_PHYSICS_API PhysicsSolver();
        FBZZ_PHYSICS_API ~PhysicsSolver();
        /// @param[in] other 広域判定の索引を複製するコピー元。
        FBZZ_PHYSICS_API PhysicsSolver(const PhysicsSolver& other);
        /// @param[in] other 広域判定の索引を複製するコピー元。自己代入では索引を維持する。
        FBZZ_PHYSICS_API PhysicsSolver& operator=(const PhysicsSolver& other);
        /// @param[in,out] other 広域判定の索引の所有権を渡す移動元。
        FBZZ_PHYSICS_API PhysicsSolver(PhysicsSolver&& other) noexcept;
        /// @param[in,out] other 広域判定の索引の所有権を渡す移動元。
        FBZZ_PHYSICS_API PhysicsSolver& operator=(PhysicsSolver&& other) noexcept;

        /// @brief AABB の重なりだけを見て NarrowPhase 対象を絞る。レイヤー行列はここで適用する。
        /// @param[in] colliders 今回の候補検索で参照するコライダーと剛体の状態。
        /// @param[in,out] outPairs 検出した候補を追記する。追記した対は colliders の要素を参照する。
        /// @param[in] layerFilter レイヤーの組を通すか判定する。空ならレイヤーで絞り込まない。
        /// @note 次回へは境界と索引を保持し、コライダーと剛体は呼び出しごとに参照する。
        /// @pre 同じsolverの並行実行、およびfilterからの同じsolverへの再入・入力変更は禁止。
        /// @see Docs/design/broadphase-incremental.md
        FBZZ_PHYSICS_API void BroadPhase(const std::vector<ColliderInstance>& colliders,
                        std::vector<CollisionPair>& outPairs,
                        const std::function<bool(int, int)>& layerFilter);

        /// @brief 形状の組み合わせごとに詳細判定し、ContactPoint を生成する。
        /// @param[in] pairs BroadPhase が抽出した候補対。各要素が参照するコライダーは呼び出し中有効であること。
        /// @param[in,out] outContacts 検出した接触点を追記する。箱同士では複数点を追加する場合がある。
        FBZZ_PHYSICS_API void NarrowPhase(const std::vector<CollisionPair>& pairs,
                        std::vector<ContactPoint>& outContacts);

        /// @brief この 2 種類の形の組に、詳細判定があるか。
        /// @param[in] typeA 1 番目の形状の種別。
        /// @param[in] typeB 2 番目の形状の種別。引数の順は結果に影響しない。
        /// @return 判定がなければ false。その組は重なっても接触にならない (三角形メッシュ同士など)。
        [[nodiscard]] FBZZ_PHYSICS_API static bool HasPairTest(ColliderType typeA, ColliderType typeB);

        /// @brief PGS ベースの衝突解決 (Warm Starting 済みの蓄積インパルスを引き継ぐ)。
        /// @param[in,out] contacts 既存の接触と蓄積インパルスを読み、剛体と接触の解法結果を更新する。
        /// @note 接触島ごとに法線・摩擦の速度解決を反復し、最後に貫通を位置で補正する。
        FBZZ_PHYSICS_API void Resolve(std::vector<ContactPoint>& contacts);

        /// @brief ワールド空間の接触点における A の速度から B の速度を引く。重心まわりの回転も含む。
        /// @note 速度解決前の接近速度が必要な場合は Resolve より前に呼ぶ。
        [[nodiscard]] FBZZ_PHYSICS_API static math::Vector3 RelativeVelocityAt(const ContactPoint& contact);

    private:
        friend class World;
        friend struct ContactPairTests; ///< 形状の組ごとの判定関数を表に並べる。
        /// @brief 同じ接線基底を WarmStart の前と単独の Resolve 呼び出しで使う。
        static void PrepareContactTangents(std::vector<ContactPoint>& contacts);

        /// @brief 直近の広域判定の索引と候補対から診断データを作る。
        /// @param[in] request 採取する範囲と各項目の上限を指定する。
        /// @param[in] colliders 直近の BroadPhase に渡した配列。
        /// @param[in] pairs 直近の BroadPhase が結果を書いた配列。
        /// @param[in] selectedIndex 選択したコライダーを指す colliders の添字。
        /// @param[in,out] snapshot 呼び出し側が設定した選択状態を読み、採取結果を追加する。
        /// @pre 所有スレッドで BroadPhase の直後に呼ぶこと。
        FBZZ_PHYSICS_API void CaptureBroadPhaseDebugSnapshot(const BroadPhaseDebugRequest& request,
            const std::vector<ColliderInstance>& colliders, const std::vector<CollisionPair>& pairs,
            std::size_t selectedIndex, BroadPhaseDebugSnapshot& snapshot) const;
        struct BroadPhaseState;
        std::unique_ptr<BroadPhaseState> m_broadPhase; ///< 衝突候補の絞り込みに再利用する空間索引を、このソルバーが所有する。剛体の現在の状態は呼び出しごとに入力から読む。

        /// @brief 球（第 1 引数）と球（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereSphere(const SphereCollider& a, const SphereCollider& b,
                            ContactPoint& out);
        /// @brief AABB（第 1 引数）とAABB（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBAABB    (const AABBCollider&   a, const AABBCollider&   b,
                            ContactPoint& out);
        /// @brief OBB（第 1 引数）とOBB（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBOBB      (const OBBCollider&    a, const OBBCollider&    b,
                            ContactPoint& out);
        /// @brief 球（第 1 引数）とOBB（第 2 引数）の接触を判定する。
        /// @param[in] s 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereOBB   (const SphereCollider& s, const OBBCollider&    b,
                            ContactPoint& out);
        /// @brief AABB（第 1 引数）とOBB（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBOBB     (const AABBCollider&   a, const OBBCollider&    b,
                            ContactPoint& out);
        /// @brief 球（第 1 引数）とAABB（第 2 引数）の接触を判定する。
        /// @param[in] s 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereAABB  (const SphereCollider& s, const AABBCollider&   b,
                            ContactPoint& out);
        /// @brief 球（第 1 引数）とカプセル（第 2 引数）の接触を判定する。
        /// @param[in] s 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereCapsule(const SphereCollider& s, const CapsuleCollider& c,
                            ContactPoint& out);
        /// @brief AABB（第 1 引数）とカプセル（第 2 引数）の接触を判定する。
        /// @param[in] b 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBCapsule(const AABBCollider& b, const CapsuleCollider& c,
                            ContactPoint& out);
        /// @brief OBB（第 1 引数）とカプセル（第 2 引数）の接触を判定する。
        /// @param[in] b 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBCapsule (const OBBCollider& b, const CapsuleCollider& c,
                            ContactPoint& out);
        /// @brief カプセル（第 1 引数）とカプセル（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleCapsule(const CapsuleCollider& a, const CapsuleCollider& b,
                            ContactPoint& out);

        /// @name Cylinder 用テスト関数。球以外は解析解の場合分けが増えすぎるため GJK + EPA に委譲する。
        /// @{
        /// @brief 球（第 1 引数）と円柱（第 2 引数）の接触を判定する。
        /// @param[in] s 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereCylinder (const SphereCollider&  s, const CylinderCollider& c,
                            ContactPoint& out);
        /// @brief AABB（第 1 引数）と円柱（第 2 引数）の接触を判定する。
        /// @param[in] b 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBCylinder   (const AABBCollider&    b, const CylinderCollider& c,
                            ContactPoint& out);
        /// @brief OBB（第 1 引数）と円柱（第 2 引数）の接触を判定する。
        /// @param[in] b 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBCylinder    (const OBBCollider&     b, const CylinderCollider& c,
                            ContactPoint& out);
        /// @brief カプセル（第 1 引数）と円柱（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] c 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleCylinder(const CapsuleCollider& a, const CylinderCollider& c,
                            ContactPoint& out);
        /// @brief 円柱（第 1 引数）と円柱（第 2 引数）の接触を判定する。
        /// @param[in] a 第 1 形状。
        /// @param[in] b 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCylinderCylinder(const CylinderCollider& a, const CylinderCollider& b,
                            ContactPoint& out);
        /// @}

        /// @name TriangleMesh 用テスト関数。メッシュ全体ではなく BVH で候補三角形を絞ってから呼ぶ。
        /// @{
        /// @brief 球（第 1 引数）と三角形（第 2 引数）の接触を判定する。
        /// @param[in] s 第 1 形状。
        /// @param[in] tri 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereTriangle  (const SphereCollider&  s, const Triangle& tri, ContactPoint& out);
        /// @brief AABB（第 1 引数）と三角形（第 2 引数）の接触を判定する。
        /// @param[in] b 第 1 形状。
        /// @param[in] tri 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBTriangle    (const AABBCollider&    b, const Triangle& tri, ContactPoint& out);
        /// @brief カプセル（第 1 引数）と三角形（第 2 引数）の接触を判定する。
        /// @param[in] c 第 1 形状。
        /// @param[in] tri 第 2 形状。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleTriangle (const CapsuleCollider& c, const Triangle& tri, ContactPoint& out);

        /// @brief 球（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereTriangleMesh  (const SphereCollider&,  const TriangleMeshCollider&, ContactPoint& out);
        /// @brief AABB（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBTriangleMesh    (const AABBCollider&,    const TriangleMeshCollider&, ContactPoint& out);
        /// @brief カプセル（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleTriangleMesh (const CapsuleCollider&, const TriangleMeshCollider&, ContactPoint& out);
        /// @brief OBB（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBTriangleMesh     (const OBBCollider&,      const TriangleMeshCollider&, ContactPoint& out);
        /// @brief 凸包（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestConvexHullTriangleMesh(const ConvexHullCollider&, const TriangleMeshCollider&, ContactPoint& out);
        /// @brief 円柱（第 1 引数）と三角形メッシュ（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCylinderTriangleMesh  (const CylinderCollider&,   const TriangleMeshCollider&, ContactPoint& out);
        /// @}

        /// @name HeightField 用テスト関数。内部 BVH に対して TriangleMesh と同一アルゴリズムを適用する。
        /// @{
        /// @brief 球（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereHeightField    (const SphereCollider&,  const HeightFieldCollider&, ContactPoint& out);
        /// @brief AABB（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBHeightField      (const AABBCollider&,    const HeightFieldCollider&, ContactPoint& out);
        /// @brief カプセル（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleHeightField   (const CapsuleCollider&, const HeightFieldCollider&, ContactPoint& out);
        /// @brief OBB（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBHeightField       (const OBBCollider&,     const HeightFieldCollider&, ContactPoint& out);
        /// @brief 凸包（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestConvexHullHeightField(const ConvexHullCollider&, const HeightFieldCollider&, ContactPoint& out);
        /// @brief 円柱（第 1 引数）と高さフィールド（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCylinderHeightField  (const CylinderCollider&,   const HeightFieldCollider&, ContactPoint& out);
        /// @}

        /// @name ConvexHull 用テスト関数 (GJK + EPA)。形状差分をサポート関数で抽象化する。
        /// @{
        /// @brief 凸包（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestConvexConvex  (const ConvexHullCollider&, const ConvexHullCollider&, ContactPoint& out);
        /// @brief 球（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestSphereConvex  (const SphereCollider&,     const ConvexHullCollider&, ContactPoint& out);
        /// @brief AABB（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestAABBConvex    (const AABBCollider&,        const ConvexHullCollider&, ContactPoint& out);
        /// @brief OBB（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestOBBConvex     (const OBBCollider&,         const ConvexHullCollider&, ContactPoint& out);
        /// @brief カプセル（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCapsuleConvex (const CapsuleCollider&,     const ConvexHullCollider&, ContactPoint& out);
        /// @brief 円柱（第 1 引数）と凸包（第 2 引数）の接触を判定する。
        /// @param[out] out 接触があれば法線（第 2 形状から第 1 形状へ向く）・貫通の深さ・接触点を書く。接触がなければ未確定。
        /// @return 接触していれば true。
        FBZZ_PHYSICS_API bool TestCylinderConvex(const CylinderCollider&,    const ConvexHullCollider&, ContactPoint& out);
        /// @}

        /// @brief 法線方向の PGS インパルス解決 (クランプ付き蓄積)。
        FBZZ_PHYSICS_API void ResolveVelocity(ContactPoint& contact);
        /// @brief 摩擦インパルス解決 (コーン制約)。
        FBZZ_PHYSICS_API void ResolveFriction(ContactPoint& contact);
        /// @brief 速度解決だけでは残る貫通を Baumgarte で補正する。
        FBZZ_PHYSICS_API void ResolvePosition(ContactPoint& contact);

        static constexpr int   VELOCITY_ITER = 6;   ///< @note Warm Starting で削減
        static constexpr float SLOP          = 0.01f; ///< 位置補正を加えずに許容する貫通の深さ [m]。
        static constexpr float BAUMGARTE     = 0.8f; ///< 許容分を超えた貫通に掛ける位置補正の係数。
    };

} // namespace fbzz::physics
