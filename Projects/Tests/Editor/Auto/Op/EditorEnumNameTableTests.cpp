/// @file    EditorEnumNameTableTests.cpp
/// @brief   Editor が持つ enum の名前表で、保存名の往復と読み込み専用の別名を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/Import/Fbx/IFbxSubExporter.hpp>
#include <Editor/Op/HotkeyManager.hpp>
#include <optional>

namespace fbzz::tests {
namespace {

/// @brief 全行で保存名が往復し、保存名が空でないことを確かめる。
template <typename Table>
void ExpectSaveNamesRoundTrip(const Table& table)
{
    for (const auto& entry : table.Entries()) {
        EXPECT_FALSE(entry.saveName.empty());
        const auto parsed = table.FromString(entry.saveName);
        ASSERT_TRUE(parsed.has_value()) << entry.saveName;
        EXPECT_EQ(*parsed, entry.value) << entry.saveName;
    }
}

} // namespace

/// @brief Editor の名前表で保存名が往復する。
TEST(EditorEnumNameTableTest, SaveNamesRoundTrip)
{
    ExpectSaveNamesRoundTrip(editor::FLUID_JOB_STATE_TABLE);
    ExpectSaveNamesRoundTrip(editor::HOTKEY_CATEGORY_TABLE);
    ExpectSaveNamesRoundTrip(editor::FBX_SOURCE_DCC_TABLE);
}

/// @brief ファイルや Bus に出す綴りが従来どおりで、表示名は別に持つ。
TEST(EditorEnumNameTableTest, SaveAndDisplayNamesKeepTheirSpelling)
{
    EXPECT_EQ(editor::FLUID_JOB_STATE_TABLE.ToString(editor::FluidJobState::Cancelled, ""), "cancelled");
    EXPECT_EQ(editor::FLUID_JOB_STATE_TABLE.ToDisplayName(editor::FluidJobState::Running, ""), "Baking...");
    EXPECT_EQ(editor::FBX_SOURCE_DCC_TABLE.ToString(editor::FbxSourceDcc::Maya, ""), "Maya");
    EXPECT_EQ(editor::FBX_SOURCE_DCC_TABLE.ToDisplayName(editor::FbxSourceDcc::Maya, ""), "Maya / FBX SDK");
    EXPECT_EQ(editor::HOTKEY_CATEGORY_TABLE.ToString(editor::HotkeyCategory::Tools, ""), "Tools");
}

/// @brief Operator の "Render" カテゴリは Tools に載り、未知のカテゴリは呼び出し側の既定になる。
TEST(EditorEnumNameTableTest, HotkeyCategoryAcceptsRenderAliasOnReadOnly)
{
    EXPECT_EQ(editor::HOTKEY_CATEGORY_TABLE.FromString("Render"), std::optional<editor::HotkeyCategory>(editor::HotkeyCategory::Tools));
    EXPECT_EQ(editor::HOTKEY_CATEGORY_TABLE.FromStringOr("Nothing", editor::HotkeyCategory::Edit), editor::HotkeyCategory::Edit);
    EXPECT_EQ(editor::HOTKEY_CATEGORY_TABLE.ToString(editor::HotkeyCategory::Tools, ""), "Tools");
}

} // namespace fbzz::tests
