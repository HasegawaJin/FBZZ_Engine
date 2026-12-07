/// @file    RenderGraphDeclarationTests.cpp
/// @brief   RenderGraphDeclaration (パス・出力・資源の宣言の保管庫) を単独で検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 計画も実行も使わない。登録した内容がそのまま読み出せることと、取り込みの規則 (AS は alias 不可、imported 判定) を固定する。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>

#include <string>
#include <vector>

namespace fbzz::tests {

using renderer::RenderGraphDeclaration;
using renderer::RenderGraphResourceDesc;
using renderer::RenderGraphResourceKind;
using renderer::RenderResourceAccess;
using renderer::RenderResourceUsage;

class RenderGraphDeclarationTest : public testkit::Fixture {};

/// @brief 名前だけで読み書きを列挙した登録は Read と Write の申告になり、登録順を保つ。
TEST_F(RenderGraphDeclarationTest, NameListOverloadBecomesReadAndWriteAccessesInOrder)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", { "In0", "In1" }, { "Out" }, [] {});
    declaration.AddPass("B", { "Out" }, {}, [] {}, false);

    ASSERT_EQ(declaration.Passes().size(), 2u);
    const auto& a = declaration.Passes()[0];
    EXPECT_EQ(a.name, "A");
    EXPECT_TRUE(a.allowCulling);
    ASSERT_EQ(a.accesses.size(), 3u);
    EXPECT_EQ(a.accesses[0].name, "In0");
    EXPECT_EQ(a.accesses[0].usage, RenderResourceUsage::Read);
    EXPECT_EQ(a.accesses[2].name, "Out");
    EXPECT_EQ(a.accesses[2].usage, RenderResourceUsage::Write);
    EXPECT_EQ(a.Reads(), (std::vector<std::string>{ "In0", "In1" }));
    EXPECT_EQ(a.Writes(), (std::vector<std::string>{ "Out" }));
    EXPECT_FALSE(declaration.Passes()[1].allowCulling);
}

/// @brief ReadWrite は Reads と Writes の両方に現れる。
TEST_F(RenderGraphDeclarationTest, ReadWriteAccessAppearsInBothLists)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("P", std::vector<RenderResourceAccess>{ { "HDR", RenderResourceUsage::ReadWrite } }, [] {});

    const auto& pass = declaration.Passes()[0];
    EXPECT_EQ(pass.Reads(), (std::vector<std::string>{ "HDR" }));
    EXPECT_EQ(pass.Writes(), (std::vector<std::string>{ "HDR" }));
}

/// @brief SetOutputs は置き換え、AddOutput は足す。
TEST_F(RenderGraphDeclarationTest, SetOutputsReplacesAndAddOutputAppends)
{
    RenderGraphDeclaration declaration;
    declaration.SetOutputs({ "A", "B" });
    declaration.AddOutput("C");
    EXPECT_EQ(declaration.Outputs(), (std::vector<std::string>{ "A", "B", "C" }));

    declaration.SetOutputs({ "Z" });
    EXPECT_EQ(declaration.Outputs(), (std::vector<std::string>{ "Z" }));
}

/// @brief 加速構造は alias 許可で宣言しても alias 対象から外れる。
TEST_F(RenderGraphDeclarationTest, AccelerationStructureIsNeverAliasable)
{
    RenderGraphDeclaration declaration;
    RenderGraphResourceDesc desc;
    desc.kind = RenderGraphResourceKind::AccelerationStructure;
    desc.allowAliasing = true;
    declaration.DeclareResource("TLAS", desc);

    EXPECT_FALSE(declaration.Resources().at("TLAS").allowAliasing);
}

/// @brief external か非 transient の宣言だけが imported。未宣言は imported ではない。
TEST_F(RenderGraphDeclarationTest, ImportedMeansExternalOrNonTransientAndDeclared)
{
    RenderGraphDeclaration declaration;
    RenderGraphResourceDesc external;
    external.external = true;
    RenderGraphResourceDesc persistent;
    persistent.transient = false;
    RenderGraphResourceDesc transient;
    declaration.DeclareResource("Ext", external);
    declaration.DeclareResource("Persist", persistent);
    declaration.DeclareResource("Temp", transient);

    EXPECT_TRUE(declaration.IsImportedResource("Ext"));
    EXPECT_TRUE(declaration.IsImportedResource("Persist"));
    EXPECT_FALSE(declaration.IsImportedResource("Temp"));
    EXPECT_FALSE(declaration.IsImportedResource("Unknown"));
}

/// @brief Clear はパス・出力・資源をすべて捨てる。
TEST_F(RenderGraphDeclarationTest, ClearDropsEverything)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", {}, { "X" }, [] {});
    declaration.AddOutput("X");
    declaration.DeclareResource("X", RenderGraphResourceDesc{});

    declaration.Clear();

    EXPECT_TRUE(declaration.Passes().empty());
    EXPECT_TRUE(declaration.Outputs().empty());
    EXPECT_TRUE(declaration.Resources().empty());
}

} // namespace fbzz::tests
