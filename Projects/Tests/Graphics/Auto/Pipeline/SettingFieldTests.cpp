/// @file    SettingFieldTests.cpp
/// @brief   設定の項目リスト (SettingField) の完全性検査、コピー、範囲が検証規則と一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/View/HybridQualitySettings.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstdint>
#include <tuple>
#include <type_traits>

namespace {

namespace r = fbzz::renderer;

struct Sample {
    int a = 1;
    float b = 2.0f;
    float color[3] = {0.1f, 0.2f, 0.3f};
    bool runtimeOnly = false;
};

inline constexpr auto SAMPLE_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a).Within(0, 10),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
    r::RuntimeField("runtimeOnly", &Sample::runtimeOnly),
};
inline constexpr auto MISSING_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
};
inline constexpr auto DUPLICATE_FIELDS = std::tuple{
    r::AssetField("a", &Sample::a),
    r::AssetField("a2", &Sample::a),
    r::AssetField("b", &Sample::b),
    r::AssetField("color", &Sample::color),
};

static_assert(r::IsCompleteSettingFieldList<Sample>(SAMPLE_FIELDS));
static_assert(!r::IsCompleteSettingFieldList<Sample>(MISSING_FIELDS), "メンバーの書き漏れを検出できること");
static_assert(!r::IsCompleteSettingFieldList<Sample>(DUPLICATE_FIELDS), "同じメンバーの重複を検出できること");

} // namespace

namespace fbzz::tests {

/// @brief Asset の項目だけがコピーされ、Runtime の項目はコピー先の値のまま残る。配列は要素ごとにコピーされる。
TEST(SettingFieldTest, CopyOnlyCopiesFieldsOfRequestedOwner)
{
    Sample source;
    source.a = 7;
    source.b = 9.5f;
    source.color[1] = 0.9f;
    source.runtimeOnly = true;
    Sample target;
    r::CopySettingFields(source, target, SAMPLE_FIELDS, r::SettingOwner::Asset);
    EXPECT_EQ(target.a, 7);
    EXPECT_FLOAT_EQ(target.b, 9.5f);
    EXPECT_FLOAT_EQ(target.color[1], 0.9f);
    EXPECT_FALSE(target.runtimeOnly);
}

/// @brief 範囲を付けた項目だけが範囲を持ち、付けた値が保たれる。
TEST(SettingFieldTest, WithinRecordsBounds)
{
    const auto& first = std::get<0>(SAMPLE_FIELDS);
    EXPECT_TRUE(first.bounds.enabled);
    EXPECT_EQ(first.bounds.min, 0.0);
    EXPECT_EQ(first.bounds.max, 10.0);
    EXPECT_FALSE(std::get<1>(SAMPLE_FIELDS).bounds.enabled);
}

/// @brief Hybrid 品質の項目リストの範囲と IsHybridQualityValid の境界が一致する (範囲内は有効、範囲の外は無効)。
TEST(SettingFieldTest, HybridQualityBoundsMatchValidity)
{
    int checkedFields = 0;
    r::ForEachSettingField(r::HYBRID_QUALITY_FIELDS, [&](const auto& field) {
        if (!field.bounds.enabled) {
            return;
        }
        ++checkedFields;
        r::HybridQualitySettings base;
        ASSERT_TRUE(r::IsHybridQualityValid(base));
        using Value = std::remove_cvref_t<decltype(base.*(field.member))>;
        r::HybridQualitySettings low = base;
        low.*(field.member) = static_cast<Value>(field.bounds.min);
        EXPECT_TRUE(r::IsHybridQualityValid(low)) << field.key;
        r::HybridQualitySettings high = base;
        high.*(field.member) = static_cast<Value>(field.bounds.max);
        EXPECT_TRUE(r::IsHybridQualityValid(high)) << field.key;
        r::HybridQualitySettings above = base;
        above.*(field.member) = static_cast<Value>(field.bounds.max + 1.0);
        EXPECT_FALSE(r::IsHybridQualityValid(above)) << field.key;
        if (field.bounds.min >= 1.0) {
            r::HybridQualitySettings below = base;
            below.*(field.member) = static_cast<Value>(field.bounds.min - 1.0);
            EXPECT_FALSE(r::IsHybridQualityValid(below)) << field.key;
        }
    });
    EXPECT_EQ(checkedFields, 7);
}

} // namespace fbzz::tests
