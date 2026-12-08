/// @file    FluidPartClipboardTests.cpp
/// @brief   Fluid Editor の部品の控え (コピー & ペースト) と、添字で覚えている hide / solo の付いて回り方。
/// @author  Hasegawa Jin
/// @date    2026-09-13
///
/// 控えは «別の .fluid を開いた後でも貼れる» ことが値打ちなので、置き場は文書の外に要る。
/// ここで縛るのは «貼った先で名前が衝突しない»・«種別違いと上限を黙って通さない»・
/// «並べ替えや複製でプレビューの hide / solo が別の部品へ移らない» の 3 つ。
/// どれも画面では «なぜかこの渦だけ出ない» という形でしか現れず、目で追えない。
#include <TestKit/TestKit.hpp>

#include <Panels/FluidEditor/FluidEditorExtras.hpp>

#include <Editor/Fluid/Authoring/FluidDocument.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>

#include <Editor/EditorContext.hpp>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::tests {

/// fbzz::editor::fluidui (レシピの編集欄) と紛れないよう、パネル側は fluidpanel と呼ぶ。
namespace fluidpanel = editor::fluideditor;

namespace {

using editor::FluidDocument;
using editor::FluidSelectionKind;

/// @brief 部品の控えを持つ EditorContext。テストごとに空の控えから始める。
struct ClipboardContext {
    std::shared_ptr<fluidpanel::FluidExtrasState> extras = fluidpanel::CreateFluidExtrasState(); ///< 控えの持ち主。
    editor::EditorContext ctx; ///< extras だけを繋いだ文脈。
    ClipboardContext() { ctx.fluidExtras = extras.get(); }
};

fluid::FluidRecipe RecipeWithNamedSources(const std::vector<std::string>& names)
{
    fluid::FluidRecipe recipe = asset::MakeFluidPreset(asset::FluidPreset::Smoke);
    recipe.sources.clear();
    recipe.forces.clear();
    recipe.colliders.clear();
    recipe.sources.resize(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        recipe.sources[i].name = names[i];
        recipe.sources[i].startTime = static_cast<float>(i);
    }
    return recipe;
}

} // namespace

/// @brief Unique name adds serial within the same list.
TEST(FluidPartClipboardTest, UniqueNameAddsSerialWithinTheSameList)
{
    const fluid::FluidRecipe recipe = RecipeWithNamedSources({ "Vortex", "Vortex (1)", "Jet" });

    // 衝突しなければそのまま。
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Source, "Puff", -1), "Puff");
    // 連番は «埋まっていない最初の番号»。"Vortex (1) (1)" のようには伸ばさない。
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Source, "Vortex", -1),
              "Vortex (2)");
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Source, "Vortex (1)", -1),
              "Vortex (2)");
    // 自分自身の名前は衝突と数えない (リネームで «変えていないのに連番が付く» を防ぐ)。
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Source, "Vortex", 0), "Vortex");
    // 名前が空の部品は添字から表示名を作るので、空のままでも衝突しない。
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Source, "", -1), "");
    // 別のリストの名前は見ない。
    EXPECT_EQ(fluidpanel::MakeUniqueFluidPartName(recipe, FluidSelectionKind::Force, "Vortex", -1), "Vortex");
}

/// @brief Paste carries the part into another recipe.
TEST(FluidPartClipboardTest, PasteCarriesThePartIntoAnotherRecipe)
{
    ClipboardContext holder;
    editor::EditorContext& ctx = holder.ctx;
    const fluid::FluidRecipe from = RecipeWithNamedSources({ "Bystander", "Vortex" });
    fluidpanel::SetFluidPartClipboard(ctx, from, FluidSelectionKind::Source, 1);

    EXPECT_TRUE(fluidpanel::HasFluidPartClipboard(ctx));
    EXPECT_TRUE(fluidpanel::FluidPartClipboardMatches(ctx, FluidSelectionKind::Source));
    EXPECT_EQ(fluidpanel::FluidPartClipboardKind(ctx), FluidSelectionKind::Source);
    EXPECT_FALSE(fluidpanel::FluidPartClipboardLabel(ctx).empty());

    // 別の .fluid を開いたのと同じこと — 控えは元のレシピを参照しない。
    fluid::FluidRecipe into = RecipeWithNamedSources({ "Vortex" });
    ASSERT_TRUE(fluidpanel::PasteFluidPartClipboard(ctx, into, FluidSelectionKind::Source, 1));

    ASSERT_EQ(into.sources.size(), 2u);
    EXPECT_FLOAT_EQ(into.sources[1].startTime, 1.0f);
    // 貼る先で名前が衝突したら連番を振り直す。
    EXPECT_EQ(into.sources[1].name, "Vortex (1)");
    EXPECT_EQ(into.sources[0].name, "Vortex");

    // 範囲外の位置は末尾へ寄せる。
    ASSERT_TRUE(fluidpanel::PasteFluidPartClipboard(ctx, into, FluidSelectionKind::Source, 99));
    ASSERT_EQ(into.sources.size(), 3u);
    EXPECT_EQ(into.sources[2].name, "Vortex (2)");
}

/// @brief Paste rejects other kinds and full lists.
TEST(FluidPartClipboardTest, PasteRejectsOtherKindsAndFullLists)
{
    ClipboardContext holder;
    editor::EditorContext& ctx = holder.ctx;
    const fluid::FluidRecipe from = RecipeWithNamedSources({ "Vortex" });
    fluidpanel::SetFluidPartClipboard(ctx, from, FluidSelectionKind::Source, 0);

    fluid::FluidRecipe into = RecipeWithNamedSources({});
    EXPECT_FALSE(fluidpanel::FluidPartClipboardMatches(ctx, FluidSelectionKind::Force));
    EXPECT_FALSE(fluidpanel::PasteFluidPartClipboard(ctx, into, FluidSelectionKind::Force, 0));
    EXPECT_FALSE(fluidpanel::PasteFluidPartClipboard(ctx, into, FluidSelectionKind::Collider, 0));
    EXPECT_TRUE(into.forces.empty());
    EXPECT_TRUE(into.colliders.empty());

    into.sources.resize(static_cast<std::size_t>(fluid::kMaxFluidSources));
    EXPECT_FALSE(fluidpanel::PasteFluidPartClipboard(ctx, into, FluidSelectionKind::Source, 0));
    EXPECT_EQ(into.sources.size(), static_cast<std::size_t>(fluid::kMaxFluidSources));
}

/// @brief Hidden and solo follow their part.
TEST(FluidVisibilityRemapTest, HiddenAndSoloFollowTheirPart)
{
    FluidDocument document;
    document.SetHidden(FluidSelectionKind::Source, 1, true);
    document.SetHidden(FluidSelectionKind::Force, 1, true);
    document.ToggleSolo(FluidSelectionKind::Source, 1);

    // 前へ 1 つ挿し込んだら、その後ろの印は 1 つ後ろへ。挿し込んだ部品自身は印なしで始まる。
    document.RemapVisibilityAfterInsert(FluidSelectionKind::Source, 0);
    EXPECT_FALSE(document.IsHidden(FluidSelectionKind::Source, 0));
    EXPECT_FALSE(document.IsHidden(FluidSelectionKind::Source, 1));
    EXPECT_TRUE(document.IsHidden(FluidSelectionKind::Source, 2));
    EXPECT_TRUE(document.IsSolo(FluidSelectionKind::Source, 2));
    // 別のリストの印は動かさない。
    EXPECT_TRUE(document.IsHidden(FluidSelectionKind::Force, 1));

    // 並べ替え (2 → 0)。間に挟まれた部品は 1 つずつずれる。
    document.RemapVisibilityAfterMove(FluidSelectionKind::Source, 2, 0);
    EXPECT_TRUE(document.IsHidden(FluidSelectionKind::Source, 0));
    EXPECT_TRUE(document.IsSolo(FluidSelectionKind::Source, 0));
    EXPECT_FALSE(document.IsHidden(FluidSelectionKind::Source, 2));

    // 消えた部品の印は落とす (残すと «隣の部品が勝手に隠れる»)。
    document.RemapVisibilityAfterRemove(FluidSelectionKind::Source, 0);
    EXPECT_FALSE(document.IsHidden(FluidSelectionKind::Source, 0));
    EXPECT_FALSE(document.IsSolo(FluidSelectionKind::Source, 0));
    EXPECT_TRUE(document.IsHidden(FluidSelectionKind::Force, 1));
}

} // namespace fbzz::tests
