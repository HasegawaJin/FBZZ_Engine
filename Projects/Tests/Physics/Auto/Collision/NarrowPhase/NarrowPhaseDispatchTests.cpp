/// @file    NarrowPhaseDispatchTests.cpp
/// @brief   NarrowPhase の形状ペア判定表が、基本形状のどの組・どの入力順でも接触を返し、法線を入力順へ戻すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>

#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/Collision/Shapes/AABBCollider.hpp>
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Solver/ContactPoint.hpp>

#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

/// @note 剛体を持たない形状だけの組を、指定した入力順で 1 ペア突き合わせる。
std::vector<physics::ContactPoint> Collide(physics::Collider& a, physics::Collider& b)
{
    physics::ColliderInstance instanceA;
    physics::ColliderInstance instanceB;
    instanceA.collider = &a;
    instanceB.collider = &b;

    const std::vector<physics::CollisionPair> pairs{ { &instanceA, &instanceB } };
    std::vector<physics::ContactPoint>        contacts;
    physics::PhysicsSolver                    solver;
    solver.NarrowPhase(pairs, contacts);
    return contacts;
}

/// @note 原点と X 方向に少しずらした位置で重なる、各種基本形状の組を作る。
std::vector<std::unique_ptr<physics::Collider>> MakeShapes(const math::Vector3& center)
{
    std::vector<std::unique_ptr<physics::Collider>> shapes;
    shapes.push_back(std::make_unique<physics::SphereCollider>(1.0f));
    shapes.push_back(std::make_unique<physics::AABBCollider>(math::Vector3(1.0f, 1.0f, 1.0f)));
    shapes.push_back(std::make_unique<physics::OBBCollider>(math::Vector3(1.0f, 1.0f, 1.0f)));
    shapes.push_back(std::make_unique<physics::CapsuleCollider>(0.5f, 1.0f));
    shapes.push_back(std::make_unique<physics::CylinderCollider>(0.5f, 1.0f));
    for (auto& shape : shapes) {
        shape->Update(center, math::Quaternion::Identity());
    }
    return shapes;
}

} /// @note namespace

class NarrowPhaseDispatchTest : public testkit::Fixture {};

/// @brief Reports a contact for every primitive shape pair in both argument orders.
TEST_F(NarrowPhaseDispatchTest, ReportsAContactForEveryPrimitivePairInBothOrders)
{
    const auto firsts  = MakeShapes(math::Vector3::ZERO);
    const auto seconds = MakeShapes(math::Vector3(0.6f, 0.0f, 0.0f));

    for (std::size_t i = 0; i < firsts.size(); ++i) {
        for (std::size_t j = 0; j < seconds.size(); ++j) {
            const auto forward  = Collide(*firsts[i], *seconds[j]);
            const auto backward = Collide(*seconds[j], *firsts[i]);
            EXPECT_FALSE(forward.empty()) << "pair (" << i << ", " << j << ")";
            EXPECT_FALSE(backward.empty()) << "pair (" << j << ", " << i << ")";
        }
    }
}

/// @brief Restores the contact normal to the input order when the pair is dispatched in swapped order.
TEST_F(NarrowPhaseDispatchTest, FlipsTheNormalWhenTheArgumentOrderIsSwapped)
{
    const auto firsts  = MakeShapes(math::Vector3::ZERO);
    const auto seconds = MakeShapes(math::Vector3(0.6f, 0.0f, 0.0f));

    for (std::size_t i = 0; i < firsts.size(); ++i) {
        for (std::size_t j = 0; j < seconds.size(); ++j) {
            const auto forward  = Collide(*firsts[i], *seconds[j]);
            const auto backward = Collide(*seconds[j], *firsts[i]);
            if (forward.empty() || backward.empty()) {
                continue;
            }
            EXPECT_LT(math::Vector3::Dot(forward.front().normal, backward.front().normal), 0.0f)
                << "pair (" << i << ", " << j << ")";
        }
    }
}

} /// @note namespace fbzz::tests
