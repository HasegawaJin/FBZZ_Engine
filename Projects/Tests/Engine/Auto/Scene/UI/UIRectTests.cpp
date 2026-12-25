/// @file    UIRectTests.cpp
/// @brief   アンカー・ピボット・ストレッチから最終矩形を求める規則を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-08

/// @note この式は以前 UISystem.cpp と Editor の ViewportUI.cpp に別々に書かれており、
/// @note Play 中と編集中で結果が分かれていた。1 本に寄せた «いまの形» を固定しないと、
/// @note 片方だけ直された瞬間に同じ状態へ戻る。既定値が «アンカー導入前と一致する»
/// @note ことも、既存シーンを動かさないための契約として残す。
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Scene/Components/UI/UIRect.hpp>
#include "../../../../../Engine/src/Scene/Systems/UI/CanvasWorklist.hpp"

#include <Math/LinearAlgebra/Vector2.hpp>

#include <random>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr math::Vector2 kParent{ 1000.0f, 600.0f };

/// @brief 有効な Canvas を、階層をそのまま深さ優先でたどって集める。CollectCanvasEntities の答え合わせに使う。
void CollectCanvasesDepthFirst(scene::GameObject& object, std::vector<scene::EntityID>& result)
{
    if (!object.activeSelf()) {
        return;
    }
    if (const auto* canvas = object.GetComponent<scene::UICanvas>(); canvas && canvas->enabled) {
        result.push_back(object.GetID());
    }
    for (int index = 0; index < object.GetChildCount(); ++index) {
        CollectCanvasesDepthFirst(*object.GetChild(index), result);
    }
}

} /// @note namespace

class UIRectTest : public testkit::EngineFixture {};

/// @brief Canvas worklist retains depth first order instead of component insertion order.
TEST_F(UIRectTest, CanvasWorklistRetainsDepthFirstOrderInsteadOfComponentInsertionOrder)
{
    scene::Scene world;
    auto& first = world.CreateGameObject("first");
    auto& second = world.CreateGameObject("second");
    auto& secondCanvas = world.CreateGameObject("secondCanvas");
    secondCanvas.SetParent(second);
    auto& firstCanvas = world.CreateGameObject("firstCanvas");
    firstCanvas.SetParent(first);
    secondCanvas.AddComponent<scene::UICanvas>();
    firstCanvas.AddComponent<scene::UICanvas>();
    first.AddComponent<scene::UICanvas>();
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world),
        (std::vector<scene::EntityID>{first.GetID(), firstCanvas.GetID(), secondCanvas.GetID()}));
}

/// @brief Canvas worklist follows root sibling and parent changes.
TEST_F(UIRectTest, CanvasWorklistFollowsRootSiblingAndParentChanges)
{
    scene::Scene world;
    auto& first = world.CreateGameObject("first");
    auto& second = world.CreateGameObject("second");
    auto& a = world.CreateGameObject("a");
    a.SetParent(first);
    auto& b = world.CreateGameObject("b");
    b.SetParent(first);
    auto& c = world.CreateGameObject("c");
    c.SetParent(second);
    b.AddComponent<scene::UICanvas>();
    c.AddComponent<scene::UICanvas>();
    a.AddComponent<scene::UICanvas>();
    b.SetSiblingIndex(0);
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world),
        (std::vector<scene::EntityID>{b.GetID(), a.GetID(), c.GetID()}));
    ASSERT_TRUE(world.SetRootSiblingIndex(second.GetID(), 0));
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world),
        (std::vector<scene::EntityID>{c.GetID(), b.GetID(), a.GetID()}));
    a.SetParent(second);
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world),
        (std::vector<scene::EntityID>{c.GetID(), a.GetID(), b.GetID()}));
}

/// @brief 親の付け替え・並べ替え・破棄・有効の切り替えをどう重ねても、階層をたどった順と一致する。
TEST_F(UIRectTest, CanvasWorklistMatchesADepthFirstWalkThroughRandomChanges)
{
    constexpr int OBJECT_COUNT = 40;
    scene::Scene world;
    std::vector<scene::EntityID> ids;
    for (int index = 0; index < OBJECT_COUNT; ++index) {
        auto& object = world.CreateGameObject("object");
        if (index % 3 == 0) {
            object.AddComponent<scene::UICanvas>();
        }
        ids.push_back(object.GetID());
    }

    std::mt19937 random(20261224u);
    const auto pick = [&random](int count) { return std::uniform_int_distribution<int>(0, count - 1)(random); };
    for (int step = 0; step < 500; ++step) {
        auto* object = world.GetGameObject(ids[static_cast<size_t>(pick(OBJECT_COUNT))]);
        auto* other = world.GetGameObject(ids[static_cast<size_t>(pick(OBJECT_COUNT))]);
        if (!object || !other) {
            continue;
        }
        switch (pick(6)) {
        case 0:
        case 1:
            (void)object->SetParent(other);
            break;
        case 2:
            (void)object->ClearParent();
            break;
        case 3:
            (void)object->SetSiblingIndex(pick(6));
            break;
        case 4:
            object->SetActive(!object->activeSelf());
            break;
        default:
            // 親を破棄すると子孫も消える。減りすぎないように、たまにだけ試す。
            if (step % 25 == 0) {
                (void)world.DestroyGameObject(object->GetID());
            }
            break;
        }
        std::vector<scene::EntityID> expected;
        for (auto* root : world.GetRootGameObjects()) {
            CollectCanvasesDepthFirst(*root, expected);
        }
        ASSERT_EQ(scene::ui_detail::CollectCanvasEntities(world), expected) << step;
    }
}

/// @brief Canvas worklist reevaluates empty single disabled and new members.
TEST_F(UIRectTest, CanvasWorklistReevaluatesEmptySingleDisabledAndNewMembers)
{
    scene::Scene world;
    auto& root = world.CreateGameObject("root");
    auto& child = world.CreateGameObject("child");
    child.SetParent(root);
    auto& other = world.CreateGameObject("other");
    EXPECT_TRUE(scene::ui_detail::CollectCanvasEntities(world).empty());
    child.AddComponent<scene::UICanvas>();
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world), (std::vector<scene::EntityID>{child.GetID()}));
    root.SetActive(false);
    EXPECT_TRUE(scene::ui_detail::CollectCanvasEntities(world).empty());
    other.AddComponent<scene::UICanvas>().enabled = false;
    EXPECT_TRUE(scene::ui_detail::CollectCanvasEntities(world).empty());
    root.SetActive(true);
    other.GetComponent<scene::UICanvas>()->enabled = true;
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world),
        (std::vector<scene::EntityID>{child.GetID(), other.GetID()}));
    child.RemoveComponent<scene::UICanvas>();
    EXPECT_EQ(scene::ui_detail::CollectCanvasEntities(world), (std::vector<scene::EntityID>{other.GetID()}));
}


/// @name 矩形そのもの

/// @brief Centre is the middle of the rect.
TEST_F(UIRectTest, CentreIsTheMiddleOfTheRect)
{
    const scene::UIRect rect{ { 10.0f, 20.0f }, { 100.0f, 50.0f } };

    EXPECT_VEC2_NEAR(rect.Center(), math::Vector2(60.0f, 45.0f), testkit::kTolerance);
}

/// @brief Checks point at maps normalised coordinates.
TEST_F(UIRectTest, PointAtMapsNormalisedCoordinates)
{
    // (0,0)=左上 〜 (1,1)=右下。y が下向きであることも含めて固定する。
    const scene::UIRect rect{ { 10.0f, 20.0f }, { 100.0f, 50.0f } };

    EXPECT_VEC2_NEAR(rect.PointAt({ 0.0f, 0.0f }), math::Vector2(10.0f, 20.0f),
                     testkit::kTolerance);
    EXPECT_VEC2_NEAR(rect.PointAt({ 1.0f, 1.0f }), math::Vector2(110.0f, 70.0f),
                     testkit::kTolerance);
}

/// @brief Contains includes the edges.
TEST_F(UIRectTest, ContainsIncludesTheEdges)
{
    const scene::UIRect rect{ { 0.0f, 0.0f }, { 100.0f, 50.0f } };

    EXPECT_TRUE(rect.Contains({ 0.0f, 0.0f }));
    EXPECT_TRUE(rect.Contains({ 100.0f, 50.0f }));
    EXPECT_TRUE(rect.Contains({ 50.0f, 25.0f }));
    EXPECT_FALSE(rect.Contains({ -0.1f, 25.0f }));
    EXPECT_FALSE(rect.Contains({ 50.0f, 50.1f }));
}

/// @name 既定値 (アンカー導入前との一致)

/// @brief Default anchoring places the rect at the local position.
TEST_F(UIRectTest, DefaultAnchoringPlacesTheRectAtTheLocalPosition)
{
    // 既定は「親の左上を基準に、自分の左上を合わせる」。ここが動くと
    // アンカーを設定していない既存シーンが全部ずれる。
    const scene::UIAnchor anchoring;

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, { 30.0f, 40.0f }, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.position, math::Vector2(30.0f, 40.0f), testkit::kTolerance);
    EXPECT_VEC2_NEAR(rect.size, math::Vector2(200.0f, 100.0f), testkit::kTolerance);
}

/// @name 点アンカー

/// @brief Anchor picks the reference point in the parent.
TEST_F(UIRectTest, AnchorPicksTheReferencePointInTheParent)
{
    scene::UIAnchor anchoring;
    // 親の右下
    anchoring.anchor = { 1.0f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.position, math::Vector2(1000.0f, 600.0f), testkit::kTolerance);
}

/// @brief Pivot picks which corner meets the anchor.
TEST_F(UIRectTest, PivotPicksWhichCornerMeetsTheAnchor)
{
    // 右下基準・右下合わせ = 画面の右下にぴったり収まる。
    scene::UIAnchor anchoring;
    anchoring.anchor = { 1.0f, 1.0f };
    anchoring.pivot  = { 1.0f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.position, math::Vector2(800.0f, 500.0f), testkit::kTolerance);
    EXPECT_VEC2_NEAR(rect.size, math::Vector2(200.0f, 100.0f), testkit::kTolerance);
}

/// @brief Centre anchor with centre pivot sits in the middle.
TEST_F(UIRectTest, CentreAnchorWithCentrePivotSitsInTheMiddle)
{
    scene::UIAnchor anchoring;
    anchoring.anchor = { 0.5f, 0.5f };
    anchoring.pivot  = { 0.5f, 0.5f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.Center(), math::Vector2(500.0f, 300.0f), testkit::kTolerance);
}

/// @brief Local position offsets from the anchor.
TEST_F(UIRectTest, LocalPositionOffsetsFromTheAnchor)
{
    // 「右下から左へ 20px」がアンカーとピボットを分けた理由そのもの。
    scene::UIAnchor anchoring;
    anchoring.anchor = { 1.0f, 1.0f };
    anchoring.pivot  = { 1.0f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, { -20.0f, -10.0f }, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.position, math::Vector2(780.0f, 490.0f), testkit::kTolerance);
}

/// @brief Anchored layout follows a resized parent.
TEST_F(UIRectTest, AnchoredLayoutFollowsAResizedParent)
{
    // Canvas の解像度が変わっても «右下からの距離» が保たれること。
    scene::UIAnchor anchoring;
    anchoring.anchor = { 1.0f, 1.0f };
    anchoring.pivot  = { 1.0f, 1.0f };

    const scene::UIRect small =
        scene::ResolveUIRect({ 800.0f, 600.0f }, { -20.0f, -20.0f }, { 100.0f, 50.0f },
                             anchoring);
    const scene::UIRect large =
        scene::ResolveUIRect({ 1920.0f, 1080.0f }, { -20.0f, -20.0f }, { 100.0f, 50.0f },
                             anchoring);

    EXPECT_NEAR(800.0f - (small.position.x + small.size.x), 20.0f, testkit::kTolerance);
    EXPECT_NEAR(1920.0f - (large.position.x + large.size.x), 20.0f, testkit::kTolerance);
}

/// @brief Pivot does not change the size.
TEST_F(UIRectTest, PivotDoesNotChangeTheSize)
{
    scene::UIAnchor anchoring;
    anchoring.pivot = { 0.5f, 0.5f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, anchoring);

    EXPECT_VEC2_NEAR(rect.size, math::Vector2(200.0f, 100.0f), testkit::kTolerance);
}

/// @name ストレッチ

/// @brief Stretching spans the parent width.
TEST_F(UIRectTest, StretchingSpansTheParentWidth)
{
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.anchor    = { 0.0f, 0.0f };
    anchoring.anchorMax = { 1.0f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, anchoring);

    EXPECT_NEAR(rect.position.x, 0.0f, testkit::kTolerance);
    EXPECT_NEAR(rect.size.x, 1000.0f, testkit::kTolerance);
}

/// @brief Stretching uses the margins on both sides.
TEST_F(UIRectTest, StretchingUsesTheMarginsOnBothSides)
{
    // 「左右 40px を空けた帯」。下限側は position、上限側は offsetMax が担う。
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.anchorMax = { 1.0f, 1.0f };
    anchoring.offsetMax = { 40.0f, 0.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, { 40.0f, 0.0f }, { 200.0f, 100.0f }, anchoring);

    EXPECT_NEAR(rect.position.x, 40.0f, testkit::kTolerance);
    EXPECT_NEAR(rect.size.x, 920.0f, testkit::kTolerance);
}

/// @brief Stretching is per axis.
TEST_F(UIRectTest, StretchingIsPerAxis)
{
    // 横だけ伸ばして高さは指定どおり、が実用上いちばん多い構成。
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.stretchY  = false;
    anchoring.anchorMax = { 1.0f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 80.0f }, anchoring);

    EXPECT_NEAR(rect.size.x, 1000.0f, testkit::kTolerance);
    EXPECT_NEAR(rect.size.y, 80.0f, testkit::kTolerance);
}

/// @brief Stretching ignores the pivot.
TEST_F(UIRectTest, StretchingIgnoresThePivot)
{
    // ストレッチした軸では «自分のどこを合わせるか» という問いが消える。
    scene::UIAnchor withPivot;
    withPivot.stretchX  = true;
    withPivot.anchorMax = { 1.0f, 1.0f };
    withPivot.pivot     = { 1.0f, 1.0f };

    scene::UIAnchor withoutPivot = withPivot;
    withoutPivot.pivot = { 0.0f, 0.0f };

    const scene::UIRect a =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, withPivot);
    const scene::UIRect b =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, { 200.0f, 100.0f }, withoutPivot);

    EXPECT_NEAR(a.position.x, b.position.x, testkit::kTolerance);
    EXPECT_NEAR(a.size.x, b.size.x, testkit::kTolerance);
}

/// @brief Stretching follows a resized parent.
TEST_F(UIRectTest, StretchingFollowsAResizedParent)
{
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.anchorMax = { 1.0f, 1.0f };
    anchoring.offsetMax = { 40.0f, 0.0f };

    const scene::UIRect small =
        scene::ResolveUIRect({ 800.0f, 600.0f }, { 40.0f, 0.0f }, math::Vector2::ZERO, anchoring);
    const scene::UIRect large =
        scene::ResolveUIRect({ 1920.0f, 600.0f }, { 40.0f, 0.0f }, math::Vector2::ZERO, anchoring);

    EXPECT_NEAR(small.size.x, 720.0f, testkit::kTolerance);
    EXPECT_NEAR(large.size.x, 1840.0f, testkit::kTolerance);
}

/// @brief Never produces a negative size.
TEST_F(UIRectTest, NeverProducesANegativeSize)
{
    // 余白どうしが行き違ったとき。裏返ると当たり判定が «常に当たる» 側へ倒れる。
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.anchorMax = { 1.0f, 1.0f };
    anchoring.offsetMax = { 900.0f, 0.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, { 800.0f, 0.0f }, math::Vector2::ZERO, anchoring);

    EXPECT_GE(rect.size.x, 0.0f);
    EXPECT_FALSE(rect.Contains({ 850.0f, 0.0f }));
}

/// @brief Stretching between partial anchors uses that span.
TEST_F(UIRectTest, StretchingBetweenPartialAnchorsUsesThatSpan)
{
    // 親の中央 50% を占める帯。
    scene::UIAnchor anchoring;
    anchoring.stretchX  = true;
    anchoring.anchor    = { 0.25f, 0.0f };
    anchoring.anchorMax = { 0.75f, 1.0f };

    const scene::UIRect rect =
        scene::ResolveUIRect(kParent, math::Vector2::ZERO, math::Vector2::ZERO, anchoring);

    EXPECT_NEAR(rect.position.x, 250.0f, testkit::kTolerance);
    EXPECT_NEAR(rect.size.x, 500.0f, testkit::kTolerance);
}

} /// @note namespace fbzz::tests
