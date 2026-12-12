/// @file    RenderPipelineTests.cpp
/// @brief   Plan キャッシュの鍵とパス上書きの畳み込みを固定する。
/// @author  Hasegawa Jin
/// @date    2026-09-16
/// @note デバイス不要の指紋計算・上書き・型付き資源登録を検証する。
/// @note 記述変更が指紋へ反映されないと古い実行順を再利用するため、項目ごとに差を確認する。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>

#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using Pipeline = renderer::RenderPipeline;
using RG       = renderer::RenderGraph;

/// @brief 項目ごとの差分比較に使う記述を返す。
renderer::RenderGraphResourceDesc BaseDesc()
{
    return renderer::RenderGraphResourceDesc{ renderer::RenderGraphResourceKind::RenderTarget, 1920, 1080,
                             renderer::Format::RGBA16F, 1, true, false, true };
}

/// @brief 単一リソースの指紋を返す。
uint64_t ResourceKey(const renderer::RenderGraphResourceDesc& desc)
{
    Pipeline::GraphFingerprint fingerprint;
    fingerprint.MixResource("HDR", desc);
    return fingerprint.Value();
}

std::vector<renderer::RenderResourceAccess> Accesses(std::initializer_list<const char*> reads)
{
    std::vector<renderer::RenderResourceAccess> result;
    for (const char* read : reads)
        result.push_back({ std::string(read), renderer::RenderResourceUsage::Read });
    return result;
}

} /// @note namespace

class RenderPipelineFingerprintTest : public testkit::Fixture {};

/// @brief Checks identical declarations produce the same key.
TEST_F(RenderPipelineFingerprintTest, IdenticalDeclarationsProduceTheSameKey)
{
    Pipeline::GraphFingerprint first;
    Pipeline::GraphFingerprint second;
    for (auto* fingerprint : { &first, &second }) {
        fingerprint->MixResource("HDR", BaseDesc());
        fingerprint->MixOutput("Output");
        fingerprint->MixPass("Sky", true, Accesses({ "HDR" }));
    }
    EXPECT_EQ(first.Value(), second.Value());
}

/// @brief Checks every resource desc field changes the key.
TEST_F(RenderPipelineFingerprintTest, EveryResourceDescFieldChangesTheKey)
{
    const uint64_t base = ResourceKey(BaseDesc());

    auto kind = BaseDesc();
    kind.kind = renderer::RenderGraphResourceKind::Texture;
    EXPECT_NE(ResourceKey(kind), base);

    auto width = BaseDesc();
    width.width = 1280;
    EXPECT_NE(ResourceKey(width), base);

    auto height = BaseDesc();
    height.height = 720;
    EXPECT_NE(ResourceKey(height), base);

    auto format = BaseDesc();
    format.format = renderer::Format::RGBA8;
    EXPECT_NE(ResourceKey(format), base);

    // colorCount と withDepth は «実体の形» を決める。抜けていた 2 項目なので必ず押さえる。
    auto colorCount = BaseDesc();
    colorCount.colorCount = 2;
    EXPECT_NE(ResourceKey(colorCount), base);

    auto withDepth = BaseDesc();
    withDepth.withDepth = false;
    EXPECT_NE(ResourceKey(withDepth), base);

    auto external = BaseDesc();
    external.external = true;
    EXPECT_NE(ResourceKey(external), base);

    auto transient = BaseDesc();
    transient.transient = false;
    EXPECT_NE(ResourceKey(transient), base);

    auto byteSize = BaseDesc();
    byteSize.byteSize = 4096;
    EXPECT_NE(ResourceKey(byteSize), base);

    auto stride = BaseDesc();
    stride.stride = 32;
    EXPECT_NE(ResourceKey(stride), base);

    auto allowAliasing = BaseDesc();
    allowAliasing.allowAliasing = false;
    EXPECT_NE(ResourceKey(allowAliasing), base);
}

/// @brief Resource name changes the key.
TEST_F(RenderPipelineFingerprintTest, ResourceNameChangesTheKey)
{
    Pipeline::GraphFingerprint hdr;
    hdr.MixResource("HDR", BaseDesc());
    Pipeline::GraphFingerprint ldr;
    ldr.MixResource("LDR", BaseDesc());
    EXPECT_NE(hdr.Value(), ldr.Value());
}

/// @brief Checks pass accesses and culling change the key.
TEST_F(RenderPipelineFingerprintTest, PassAccessesAndCullingChangeTheKey)
{
    Pipeline::GraphFingerprint base;
    base.MixPass("SSR", true, Accesses({ "GBuffer" }));

    // 設定トグルで reads が増減するフレームを、パス集合が同じでも別物として見分ける。
    Pipeline::GraphFingerprint extraRead;
    extraRead.MixPass("SSR", true, Accesses({ "GBuffer", "GTAOResult" }));
    EXPECT_NE(extraRead.Value(), base.Value());

    Pipeline::GraphFingerprint culling;
    culling.MixPass("SSR", false, Accesses({ "GBuffer" }));
    EXPECT_NE(culling.Value(), base.Value());

    Pipeline::GraphFingerprint usage;
    usage.MixPass("SSR", true, { { std::string("GBuffer"), renderer::RenderResourceUsage::Write } });
    EXPECT_NE(usage.Value(), base.Value());
}

/// @brief Concatenation cannot collide.
TEST_F(RenderPipelineFingerprintTest, ConcatenationCannotCollide)
{
    // 区切りが無いと "ab"+"c" と "a"+"bc" が同じ鍵になる。
    Pipeline::GraphFingerprint split;
    split.MixOutput("ab");
    split.MixOutput("c");

    Pipeline::GraphFingerprint joined;
    joined.MixOutput("a");
    joined.MixOutput("bc");

    EXPECT_NE(split.Value(), joined.Value());
}

/// @brief Pass order changes the key.
TEST_F(RenderPipelineFingerprintTest, PassOrderChangesTheKey)
{
    Pipeline::GraphFingerprint forward;
    forward.MixPass("Sky", true, {});
    forward.MixPass("Fog", true, {});

    Pipeline::GraphFingerprint reversed;
    reversed.MixPass("Fog", true, {});
    reversed.MixPass("Sky", true, {});

    EXPECT_NE(forward.Value(), reversed.Value());
}

/// @brief Checks access purpose changes the key without changing dependencies.
TEST_F(RenderPipelineFingerprintTest, AccessPurposeChangesTheKeyWithoutChangingDependencies)
{
    Pipeline::GraphFingerprint build;
    build.MixPass("ReadVertices", true,
                  { { "Vertices", renderer::RenderResourceUsage::Read, renderer::RenderResourceAccessPurpose::BUILD_INPUT } });
    Pipeline::GraphFingerprint shader;
    shader.MixPass("ReadVertices", true,
                   { { "Vertices", renderer::RenderResourceUsage::Read, renderer::RenderResourceAccessPurpose::SHADER_READ } });
    EXPECT_NE(build.Value(), shader.Value());
}

class RenderPassResourcesTest : public testkit::Fixture {};

/// @brief Registry preserves typed handles and clears all kinds.
TEST_F(RenderPassResourcesTest, RegistryPreservesTypedHandlesAndClearsAllKinds)
{
    renderer::RenderResourceRegistry registry;
    const renderer::ResourceHandle<renderer::BufferTag> vertices{ 1, 2 };
    const renderer::ResourceHandle<renderer::StructuredBufferTag> table{ 3, 4 };
    const renderer::ResourceHandle<renderer::AccelerationStructureTag> tlas{ 5, 6 };
    registry.BindBuffer(renderer::GraphBufferId{"Vertices"}, vertices);
    registry.BindStructuredBuffer(renderer::GraphStructuredBufferId{"Table"}, table);
    registry.BindAccelerationStructure(renderer::GraphAccelId{"TLAS"}, tlas);

    EXPECT_EQ(registry.Buffer(renderer::GraphBufferId{"Vertices"}), vertices);
    EXPECT_EQ(registry.StructuredBuffer(renderer::GraphStructuredBufferId{"Table"}), table);
    EXPECT_EQ(registry.AccelerationStructure(renderer::GraphAccelId{"TLAS"}), tlas);
    EXPECT_FALSE(registry.StructuredBuffer(renderer::GraphStructuredBufferId{"Vertices"}).IsValid());
    EXPECT_FALSE(registry.Buffer(renderer::GraphBufferId{"Table"}).IsValid());
    EXPECT_FALSE(registry.AccelerationStructure(renderer::GraphAccelId{"Missing"}).IsValid());

    registry.Clear();
    EXPECT_FALSE(registry.Buffer(renderer::GraphBufferId{"Vertices"}).IsValid());
    EXPECT_FALSE(registry.StructuredBuffer(renderer::GraphStructuredBufferId{"Table"}).IsValid());
    EXPECT_FALSE(registry.AccelerationStructure(renderer::GraphAccelId{"TLAS"}).IsValid());
}

/// @brief Setup keeps dependency usage separate from GPU purpose.
TEST_F(RenderPassResourcesTest, SetupKeepsDependencyUsageSeparateFromGpuPurpose)
{
    using Purpose = renderer::PassBuilder::Purpose;
    renderer::PassBuilder builder;
    builder.Read(renderer::GraphBufferId{"Vertices"}, Purpose::BUILD_INPUT)
           .Write(renderer::GraphAccelId{"BLAS"}, Purpose::AS_WRITE)
           .Read(renderer::GraphAccelId{"TLAS"}, Purpose::TRACE_READ)
           .Read(renderer::GraphStructuredBufferId{"Table"}, Purpose::SHADER_READ)
           .ReadWrite(renderer::GraphTextureId{"Scratch"}, Purpose::UAV);

    std::vector<renderer::RenderResourceAccess> accesses;
    std::string autoTarget;
    builder.MoveOut(accesses, autoTarget);
    ASSERT_EQ(accesses.size(), 5u);
    EXPECT_EQ(accesses[0].usage, renderer::RenderResourceUsage::Read);
    EXPECT_EQ(accesses[0].purpose, renderer::RenderResourceAccessPurpose::BUILD_INPUT);
    EXPECT_EQ(accesses[1].usage, renderer::RenderResourceUsage::Write);
    EXPECT_EQ(accesses[1].purpose, renderer::RenderResourceAccessPurpose::AS_WRITE);
    EXPECT_EQ(accesses[2].purpose, renderer::RenderResourceAccessPurpose::TRACE_READ);
    EXPECT_EQ(accesses[3].purpose, renderer::RenderResourceAccessPurpose::SHADER_READ);
    EXPECT_EQ(accesses[4].usage, renderer::RenderResourceUsage::ReadWrite);
    EXPECT_EQ(accesses[4].purpose, renderer::RenderResourceAccessPurpose::UAV);
}

/// @brief Reused builder keeps storage but drops old declarations and auto target.
TEST_F(RenderPassResourcesTest, ReusedBuilderKeepsStorageButDropsOldDeclarationsAndAutoTarget)
{
    std::vector<renderer::RenderResourceAccess> accesses;
    accesses.reserve(4);
    accesses.push_back({ "OldVertices", renderer::RenderResourceUsage::Read });
    std::string autoTarget = "OldTarget";
    const auto* storage = accesses.data();
    const auto capacity = accesses.capacity();
    renderer::PassBuilder builder(std::move(accesses), std::move(autoTarget));
    EXPECT_TRUE(builder.Accesses().empty());
    EXPECT_TRUE(builder.AutoTarget().empty());
    builder.Read(renderer::GraphBufferId{"NewVertices"}, renderer::PassBuilder::Purpose::BUILD_INPUT)
           .Write(renderer::GraphTextureId{"NewOutput"}, renderer::PassBuilder::Purpose::UAV);
    builder.MoveOut(accesses, autoTarget);

    EXPECT_EQ(accesses.data(), storage);
    EXPECT_EQ(accesses.capacity(), capacity);
    ASSERT_EQ(accesses.size(), 2u);
    EXPECT_EQ(accesses[0].name, "NewVertices");
    EXPECT_EQ(accesses[0].usage, renderer::RenderResourceUsage::Read);
    EXPECT_EQ(accesses[0].purpose, renderer::RenderResourceAccessPurpose::BUILD_INPUT);
    EXPECT_EQ(accesses[1].name, "NewOutput");
    EXPECT_EQ(accesses[1].usage, renderer::RenderResourceUsage::Write);
    EXPECT_EQ(accesses[1].purpose, renderer::RenderResourceAccessPurpose::UAV);
    EXPECT_TRUE(autoTarget.empty());
}

/// @brief Execute resolves declared buffers and acceleration structures.
TEST_F(RenderPassResourcesTest, ExecuteResolvesDeclaredBuffersAndAccelerationStructures)
{
    renderer::RenderResourceRegistry registry;
    const renderer::ResourceHandle<renderer::BufferTag> vertices{ 1, 2 };
    const renderer::ResourceHandle<renderer::StructuredBufferTag> table{ 3, 4 };
    const renderer::ResourceHandle<renderer::AccelerationStructureTag> tlas{ 5, 6 };
    registry.BindBuffer(renderer::GraphBufferId{"Vertices"}, vertices);
    registry.BindStructuredBuffer(renderer::GraphStructuredBufferId{"Table"}, table);
    registry.BindAccelerationStructure(renderer::GraphAccelId{"TLAS"}, tlas);
    const std::vector<renderer::RenderResourceAccess> accesses{
        { "Vertices", renderer::RenderResourceUsage::Read, renderer::RenderResourceAccessPurpose::SHADER_READ },
        { "Table", renderer::RenderResourceUsage::Read, renderer::RenderResourceAccessPurpose::SHADER_READ },
        { "TLAS", renderer::RenderResourceUsage::Read, renderer::RenderResourceAccessPurpose::TRACE_READ }
    };
    renderer::RenderBlackboard board;
    renderer::PassResources resources(registry, accesses, "Trace", &board);

    EXPECT_EQ(resources.Buffer(renderer::GraphBufferId{"Vertices"}), vertices);
    EXPECT_EQ(resources.StructuredBuffer(renderer::GraphStructuredBufferId{"Table"}), table);
    EXPECT_EQ(resources.AccelerationStructure(renderer::GraphAccelId{"TLAS"}), tlas);
    EXPECT_TRUE(resources.IsDeclared(renderer::GraphAccelId{"TLAS"}));
    EXPECT_FALSE(resources.IsDeclared(renderer::GraphAccelId{"Missing"}));
}

class RenderPipelineOverrideTest : public testkit::Fixture {};

/// @brief Extra reads are appended as reads.
TEST_F(RenderPipelineOverrideTest, ExtraReadsAreAppendedAsReads)
{
    renderer::RenderPassOverride over;
    over.name = "Sky";
    over.extraReads = { "ShadowMap" };

    auto accesses = Accesses({ "HDR" });
    bool allowCulling = true;
    Pipeline::ApplyOverride(over, accesses, allowCulling);

    ASSERT_EQ(accesses.size(), 2u);
    EXPECT_EQ(accesses[1].name, "ShadowMap");
    EXPECT_EQ(accesses[1].usage, renderer::RenderResourceUsage::Read);
}

/// @brief Already declared names are not duplicated.
TEST_F(RenderPipelineOverrideTest, AlreadyDeclaredNamesAreNotDuplicated)
{
    // 同じ名前を二重に申告しても辺は増えないが、鍵が変わって Plan を無駄にやり直す。
    renderer::RenderPassOverride over;
    over.extraReads = { "HDR", "ShadowMap" };

    auto accesses = Accesses({ "HDR" });
    bool allowCulling = true;
    Pipeline::ApplyOverride(over, accesses, allowCulling);

    ASSERT_EQ(accesses.size(), 2u);
    EXPECT_EQ(accesses[0].name, "HDR");
    EXPECT_EQ(accesses[1].name, "ShadowMap");
}

/// @brief Write declaration blocks the same extra read.
TEST_F(RenderPipelineOverrideTest, WriteDeclarationBlocksTheSameExtraRead)
{
    // 書いている名前を «追加で読む» と申告しても、自分自身への辺になるだけ。
    renderer::RenderPassOverride over;
    over.extraReads = { "HDR" };

    std::vector<renderer::RenderResourceAccess> accesses{ { std::string("HDR"), renderer::RenderResourceUsage::Write } };
    bool allowCulling = true;
    Pipeline::ApplyOverride(over, accesses, allowCulling);

    EXPECT_EQ(accesses.size(), 1u);
    EXPECT_EQ(accesses[0].usage, renderer::RenderResourceUsage::Write);
}

/// @brief Culling only ever becomes stricter.
TEST_F(RenderPipelineOverrideTest, CullingOnlyEverBecomesStricter)
{
    std::vector<renderer::RenderResourceAccess> accesses;

    // 刈ってよいパスを «残す» へ倒せる。
    renderer::RenderPassOverride keep;
    keep.allowCulling = false;
    bool cullable = true;
    Pipeline::ApplyOverride(keep, accesses, cullable);
    EXPECT_FALSE(cullable);

    // パス自身のカリング禁止は UI の既定値から解除できない。
    renderer::RenderPassOverride release;
    release.allowCulling = true;
    bool mustRun = false;
    Pipeline::ApplyOverride(release, accesses, mustRun);
    EXPECT_FALSE(mustRun);
}

/// @brief Default override is recognised and changes nothing.
TEST_F(RenderPipelineOverrideTest, DefaultOverrideIsRecognisedAndChangesNothing)
{
    // 既定に戻った行は保存も適用もしない。無害な行がプロジェクトに溜まるのを避ける。
    renderer::RenderPassOverride over;
    over.name = "Sky";
    EXPECT_TRUE(over.IsDefault());

    over.extraReads = { "HDR" };
    EXPECT_FALSE(over.IsDefault());
    over.extraReads.clear();
    over.enabled = false;
    EXPECT_FALSE(over.IsDefault());
    over.enabled = true;
    over.allowCulling = false;
    EXPECT_FALSE(over.IsDefault());

    renderer::RenderPassOverride neutral;
    auto accesses = Accesses({ "HDR" });
    bool allowCulling = true;
    Pipeline::ApplyOverride(neutral, accesses, allowCulling);
    EXPECT_EQ(accesses.size(), 1u);
    EXPECT_TRUE(allowCulling);
}

} /// @note namespace fbzz::tests
