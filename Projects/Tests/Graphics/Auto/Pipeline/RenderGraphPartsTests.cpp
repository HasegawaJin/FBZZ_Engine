/// @file    RenderGraphPartsTests.cpp
/// @brief   RenderPipeline から分けた部品 (資源の表 GraphResourceTable・計画のバリアの記録 GraphBarrierSubmitter) の契約を、GPU を使わずに固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-14
/// @note 有効判定と申告の収集 (PassSetupCollector) は RenderPipelinePlanSkipTests、構成の鍵 (GraphFingerprint) は RenderPipelineTests が固定する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Frame/RenderGraph/GraphBarrierSubmitter.hpp>
#include <Graphics/Frame/RenderGraph/GraphFingerprint.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceTable.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/RHI/IRenderGraphCommands.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <span>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr renderer::GraphTargetId MAIN{"Main"}; ///< 実体を呼び出し側が持つ描画先。
constexpr renderer::GraphTargetId SCRATCH{"Scratch"}; ///< グラフが所有する一時の描画先。
constexpr renderer::GraphTextureId HISTORY{"History"}; ///< 実体を呼び出し側が持つテクスチャ。

/// @brief 寸法だけを指定した描画先の記述。
renderer::RenderGraphResourceDesc TargetDesc(uint32_t width)
{
    renderer::RenderGraphResourceDesc desc;
    desc.kind = renderer::RenderGraphResourceKind::RenderTarget;
    desc.width = width;
    desc.height = 64;
    return desc;
}

/// @brief 渡されたバリアの並びを、呼ばれた回ごとに写して残す記録先。
class RecordingGraphCommands final : public renderer::IRenderGraphCommands {
public:
    void SubmitGraphBarriers(std::span<const renderer::GraphBarrierCommand> barriers, renderer::ResourceManager&) override
    {
        submissions.emplace_back(barriers.begin(), barriers.end());
    }

    std::vector<std::vector<renderer::GraphBarrierCommand>> submissions; ///< 呼ばれた回ごとの、受け取ったバリアの写し。
};

class GraphResourceTableTest : public testkit::Fixture {};

class GraphBarrierSubmitterTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。ResourceManager を作るためだけに使う。
};

} // namespace

/// @brief 登録簿へ流すのは実体のある資源だけ。一時資源は計画のあとで TransientResources が登録するので、ここでは登録しない。前の登録は消える。
TEST_F(GraphResourceTableTest, BindToRegistersOnlyResourcesWithHandles)
{
    const renderer::ResourceHandle<renderer::RenderTargetTag> mainHandle{1, 1};
    const renderer::ResourceHandle<renderer::TextureTag> historyHandle{2, 1};
    renderer::GraphResourceTable table;
    table.DeclareTarget(MAIN, mainHandle, TargetDesc(64));
    table.DeclareTransientTarget(SCRATCH, TargetDesc(64));
    table.DeclareTexture(HISTORY, historyHandle, {});

    renderer::RenderResourceRegistry registry;
    registry.BindTarget(renderer::GraphTargetId{"Stale"}, {9, 9});
    table.BindTo(registry);

    EXPECT_EQ(registry.Target(MAIN), mainHandle);
    EXPECT_EQ(registry.Texture(HISTORY), historyHandle);
    EXPECT_FALSE(registry.Target(SCRATCH).IsValid());
    EXPECT_FALSE(registry.Target(renderer::GraphTargetId{"Stale"}).IsValid());
}

/// @brief グラフの宣言へは、申告した全資源と最終出力が書かれる。一時資源にはグラフ所有の印が付く。
TEST_F(GraphResourceTableTest, DeclareIntoWritesResourcesOutputsAndTransientFlags)
{
    renderer::GraphResourceTable table;
    table.DeclareTarget(MAIN, {1, 1}, TargetDesc(64));
    table.DeclareTransientTarget(SCRATCH, TargetDesc(64));
    table.SetOutputNames({MAIN.Name()});

    renderer::RenderGraphDeclaration declaration;
    table.DeclareInto(declaration);

    ASSERT_EQ(declaration.Resources().size(), 2u);
    ASSERT_EQ(declaration.Outputs().size(), 1u);
    EXPECT_EQ(declaration.Outputs()[0], "Main");
    const auto& main = declaration.Resources().at("Main");
    EXPECT_FALSE(main.owned);
    const auto& scratch = declaration.Resources().at("Scratch");
    EXPECT_TRUE(scratch.owned);
    EXPECT_TRUE(scratch.transient);
    EXPECT_EQ(scratch.kind, renderer::RenderGraphResourceKind::RenderTarget);
}

/// @brief 資源の寸法が変われば計画の鍵も変わる。同じ申告なら同じ鍵になる。
TEST_F(GraphResourceTableTest, MixIntoChangesOnlyWhenTheDeclarationChanges)
{
    const auto keyOf = [](uint32_t width) {
        renderer::GraphResourceTable table;
        table.DeclareTarget(MAIN, {1, 1}, TargetDesc(width));
        table.SetOutputNames({MAIN.Name()});
        renderer::GraphFingerprint fingerprint;
        table.MixInto(fingerprint);
        return fingerprint.Value();
    };
    EXPECT_EQ(keyOf(64), keyOf(64));
    EXPECT_NE(keyOf(64), keyOf(128));
}

/// @brief Clear のあとは申告も出力も残らない。
TEST_F(GraphResourceTableTest, ClearDropsDeclarationsAndOutputs)
{
    renderer::GraphResourceTable table;
    table.DeclareTarget(MAIN, {1, 1}, TargetDesc(64));
    table.SetOutputNames({MAIN.Name()});
    table.Clear();

    renderer::RenderGraphDeclaration declaration;
    table.DeclareInto(declaration);
    EXPECT_TRUE(declaration.Resources().empty());
    EXPECT_TRUE(declaration.Outputs().empty());
}

/// @brief 実体の無い資源のバリアは飛ばし、資源を指さないバリア (加速構造の同期) はそのまま渡す。描画先は target、テクスチャは texture に入る。
TEST_F(GraphBarrierSubmitterTest, SkipsUnboundResourcesAndKeepsResourcelessBarriers)
{
    renderer::ResourceManager resources(m_device);
    const renderer::ResourceHandle<renderer::RenderTargetTag> mainHandle{1, 1};
    const renderer::ResourceHandle<renderer::TextureTag> historyHandle{2, 1};
    renderer::RenderResourceRegistry registry;
    registry.BindTarget(MAIN, mainHandle);
    registry.BindTexture(HISTORY, historyHandle);

    std::vector<renderer::RenderGraphResourceLifetime> lifetimes(3);
    lifetimes[0].name = "Main";
    lifetimes[0].desc.kind = renderer::RenderGraphResourceKind::RenderTarget;
    lifetimes[1].name = "History";
    lifetimes[1].desc.kind = renderer::RenderGraphResourceKind::Texture;
    lifetimes[2].name = "Unbound";
    lifetimes[2].desc.kind = renderer::RenderGraphResourceKind::RenderTarget;

    std::vector<renderer::RenderGraphBarrier> planned(4);
    planned[0].resource = 0;
    planned[1].resource = 1;
    planned[2].resource = 2;
    planned[3].kind = renderer::GraphBarrierKind::AS_SYNC;

    RecordingGraphCommands commands;
    renderer::GraphBarrierSubmitter submitter;
    submitter.Submit(planned, lifetimes, registry, commands, resources);

    ASSERT_EQ(commands.submissions.size(), 1u);
    const auto& submitted = commands.submissions[0];
    ASSERT_EQ(submitted.size(), 3u);
    EXPECT_EQ(submitted[0].target, mainHandle);
    EXPECT_FALSE(submitted[0].texture.IsValid());
    EXPECT_EQ(submitted[1].texture, historyHandle);
    EXPECT_FALSE(submitted[1].target.IsValid());
    EXPECT_EQ(submitted[2].kind, renderer::GraphBarrierKind::AS_SYNC);
}

/// @brief 出すバリアが 1 本も無ければ、記録先を呼ばない (描画スレッドの代行へ空の記録を積まない)。
TEST_F(GraphBarrierSubmitterTest, DoesNotCallTheRecorderWhenNothingRemains)
{
    renderer::ResourceManager resources(m_device);
    renderer::RenderResourceRegistry registry;
    std::vector<renderer::RenderGraphResourceLifetime> lifetimes(1);
    lifetimes[0].name = "Unbound";
    lifetimes[0].desc.kind = renderer::RenderGraphResourceKind::RenderTarget;
    std::vector<renderer::RenderGraphBarrier> planned(1);
    planned[0].resource = 0;

    RecordingGraphCommands commands;
    renderer::GraphBarrierSubmitter submitter;
    submitter.Submit(planned, lifetimes, registry, commands, resources);
    submitter.Submit({}, lifetimes, registry, commands, resources);

    EXPECT_TRUE(commands.submissions.empty());
}

} // namespace fbzz::tests
