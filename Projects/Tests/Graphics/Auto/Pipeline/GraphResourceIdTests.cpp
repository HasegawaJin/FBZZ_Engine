/// @file    GraphResourceIdTests.cpp
/// @brief   描画グラフの資源の ID (GraphResourceId) の型の約束と、番号付きの並び・前後のフレームの組・定数の名前を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 種別の取り違え (テクスチャの口にバッファを渡す、加速構造を描画先にするなど) はコンパイルが止まる。止まること自体はテストにできないので、
/// @note       「その呼び出しが書けるか」を requires 式と型特性で調べ、static_assert で固定する。
/// @note 定数の名前 (文字列) は構成テキスト・計測テスト・Render Pass Viewer に出るので、型付きにする前と同じ名前であることを確かめる。
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

namespace r = fbzz::renderer;

using Purpose = r::PassBuilder::Purpose;
using ShaderRead = decltype(Purpose::SHADER_READ);
using Uav = decltype(Purpose::UAV);
using TraceRead = decltype(Purpose::TRACE_READ);
using AsWrite = decltype(Purpose::AS_WRITE);
using BuildInput = decltype(Purpose::BUILD_INPUT);

/// @name 申告の口 (PassBuilder) に書けるか
/// @{
template<class Id>
concept CanRead = requires(r::PassBuilder& builder, Id id) { builder.Read(id); };
template<class Id>
concept CanWrite = requires(r::PassBuilder& builder, Id id) { builder.Write(id); };
template<class Id, class PurposeType>
concept CanReadFor = requires(r::PassBuilder& builder, Id id, PurposeType purpose) { builder.Read(id, purpose); };
template<class Id, class PurposeType>
concept CanWriteFor = requires(r::PassBuilder& builder, Id id, PurposeType purpose) { builder.Write(id, purpose); };
template<class Id, class PurposeType>
concept CanReadWriteFor = requires(r::PassBuilder& builder, Id id, PurposeType purpose) { builder.ReadWrite(id, purpose); };
template<class Id>
concept CanAutoTarget = requires(r::PassBuilder& builder, Id id) { builder.SetAutoTarget(id); };
/// @}

/// @name 取り出し口 (PassResources) と宣言の口 (RenderPipeline・登録簿) に渡せるか
/// @{
template<class Id>
concept CanTakeTarget = requires(const r::PassResources& resources, Id id) { resources.Target(id); };
template<class Id>
concept CanTakeTexture = requires(const r::PassResources& resources, Id id) { resources.Texture(id); };
template<class Id>
concept CanTakeBuffer = requires(const r::PassResources& resources, Id id) { resources.Buffer(id); };
template<class Id>
concept CanTakeAccel = requires(const r::PassResources& resources, Id id) { resources.AccelerationStructure(id); };
template<class Id>
concept CanDeclareTarget = requires(r::RenderPipeline& pipeline, Id id, r::RenderGraphResourceDesc desc) {
    pipeline.DeclareTarget(id, r::ResourceHandle<r::RenderTargetTag>{}, desc);
};
template<class Id>
concept CanDeclareAccel = requires(r::RenderPipeline& pipeline, Id id, r::RenderGraphResourceDesc desc) {
    pipeline.DeclareAccelerationStructure(id, r::ResourceHandle<r::AccelerationStructureTag>{}, desc);
};
template<class Id>
concept CanBindTexture = requires(r::RenderResourceRegistry& registry, Id id) {
    registry.BindTexture(id, r::ResourceHandle<r::TextureTag>{});
};
/// @}

/// 文字列は申告の口へ直接は渡せない (ID は explicit にだけ作れる)。ID から文字列へも暗黙には変わらない。
static_assert(!CanRead<std::string_view>);
static_assert(!CanRead<const char*>);
static_assert(!CanTakeTexture<std::string_view>);
static_assert(!CanDeclareTarget<const char*>);
static_assert(std::is_constructible_v<r::GraphTargetId, std::string_view>);
static_assert(!std::is_convertible_v<std::string_view, r::GraphTargetId>);
static_assert(!std::is_convertible_v<r::GraphTargetId, std::string_view>);
static_assert(!std::is_convertible_v<r::GraphTextureId, r::GraphTargetId>, "種別の違う ID は互いに変わらない");

/// 取り出し口は ID の種別と同じ種別の口だけが受ける (テクスチャの口にバッファの ID は渡せない)。
static_assert(CanTakeTexture<r::GraphTextureId>);
static_assert(!CanTakeTexture<r::GraphBufferId>);
static_assert(!CanTakeTexture<r::GraphTargetId>);
static_assert(CanTakeTarget<r::GraphTargetId>);
static_assert(!CanTakeTarget<r::GraphAccelId>);
static_assert(CanTakeBuffer<r::GraphBufferId>);
static_assert(!CanTakeBuffer<r::GraphStructuredBufferId>);
static_assert(CanTakeAccel<r::GraphAccelId>);
static_assert(!CanTakeAccel<r::GraphStructuredBufferId>);
static_assert(CanDeclareTarget<r::GraphTargetId>);
static_assert(!CanDeclareTarget<r::GraphTextureId>);
static_assert(CanDeclareAccel<r::GraphAccelId>);
static_assert(!CanDeclareAccel<r::GraphTargetId>);
static_assert(CanBindTexture<r::GraphTextureId>);
static_assert(!CanBindTexture<r::GraphTargetId>);

/// 描画先として自動で束縛できるのは描画先だけ (加速構造やテクスチャを描画先にできない)。
static_assert(CanAutoTarget<r::GraphTargetId>);
static_assert(!CanAutoTarget<r::GraphAccelId>);
static_assert(!CanAutoTarget<r::GraphTextureId>);

/// 加速構造は目的を書かずには申告できず、追跡 (TRACE_READ)・構築の入力 (BUILD_INPUT)・構築 (AS_WRITE) だけを受ける。
static_assert(!CanRead<r::GraphAccelId>);
static_assert(!CanWrite<r::GraphAccelId>);
static_assert(CanReadFor<r::GraphAccelId, TraceRead>);
static_assert(CanReadFor<r::GraphAccelId, BuildInput>);
static_assert(CanWriteFor<r::GraphAccelId, AsWrite>);
static_assert(!CanReadFor<r::GraphAccelId, ShaderRead>);
static_assert(!CanWriteFor<r::GraphAccelId, Uav>);
static_assert(!CanReadFor<r::GraphAccelId, AsWrite>, "構築は書く目的なので、読む申告には付けられない");
static_assert(!CanReadWriteFor<r::GraphAccelId, AsWrite>);

/// 追跡と構築の目的は加速構造の外では使えない。UAV は書く目的で、描画先には付けない。
static_assert(!CanReadFor<r::GraphTextureId, TraceRead>);
static_assert(!CanWriteFor<r::GraphStructuredBufferId, AsWrite>);
static_assert(CanWriteFor<r::GraphTextureId, Uav>);
static_assert(CanReadWriteFor<r::GraphStructuredBufferId, Uav>);
static_assert(!CanWriteFor<r::GraphTargetId, Uav>);
static_assert(!CanReadFor<r::GraphTextureId, Uav>);
static_assert(!CanWriteFor<r::GraphTextureId, ShaderRead>);
static_assert(CanReadFor<r::GraphTargetId, ShaderRead>);
static_assert(CanReadFor<r::GraphBufferId, BuildInput>);
static_assert(!CanReadFor<r::GraphTextureId, BuildInput>);

/// @brief 番号付きの並びが、前置きと番号から名前を作り、同じ番号には同じ文字列を返す。
TEST(GraphResourceIdTest, SeriesNamesAreStableAndDistinctPerPrefix)
{
    constexpr r::GraphResourceSeries<r::TextureTag> chain{"GraphResourceIdTestChain"};
    constexpr r::GraphResourceSeries<r::TextureTag> other{"GraphResourceIdTestOther"};
    const auto third = chain.At(3);
    EXPECT_EQ(third.Name(), "GraphResourceIdTestChain3");
    EXPECT_EQ(chain.At(0).Name(), "GraphResourceIdTestChain0");
    EXPECT_EQ(chain.At(3).Name().data(), third.Name().data()) << "同じ番号は登録済みの同じ文字列を指す (保存してよい)";
    EXPECT_EQ(chain.At(3), third);
    EXPECT_NE(chain.At(3), other.At(3));
    EXPECT_EQ(other.At(3).Name(), "GraphResourceIdTestOther3");
}

/// @brief 番号付きの並びは、複数のスレッドから同時に引いても同じ文字列を返す。
TEST(GraphResourceIdTest, SeriesCanBeReadFromSeveralThreads)
{
    constexpr r::GraphResourceSeries<r::BufferTag> buffers{"GraphResourceIdTestThreaded"};
    constexpr size_t THREAD_COUNT = 4;
    constexpr size_t INDEX_COUNT = 64;
    std::vector<std::vector<const char*>> seen(THREAD_COUNT, std::vector<const char*>(INDEX_COUNT));
    std::vector<std::thread> threads;
    for (size_t thread = 0; thread < THREAD_COUNT; ++thread) {
        threads.emplace_back([&, thread] {
            for (size_t index = 0; index < INDEX_COUNT; ++index) {
                seen[thread][index] = buffers.At(INDEX_COUNT - 1 - index).Name().data();
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    for (size_t thread = 1; thread < THREAD_COUNT; ++thread) {
        EXPECT_EQ(seen[thread], seen[0]);
    }
    EXPECT_EQ(buffers.At(10).Name(), "GraphResourceIdTestThreaded10");
}

/// @brief 申告の口は ID の名前と目的をそのまま記録する (グラフの内部の照合は名前で行う)。
TEST(GraphResourceIdTest, BuilderRecordsTheNameAndPurposeOfTheId)
{
    r::PassBuilder builder;
    builder.Read(r::resname::HDR).Write(r::resname::RAY_BOTTOM_LEVELS.At(2), Purpose::AS_WRITE).SetAutoTarget(r::resname::LDR);
    builder.ReadWrite(r::resname::RAY_REFLECTION_HISTORY.Current(), Purpose::UAV);
    std::vector<r::RenderResourceAccess> accesses;
    std::string autoTarget;
    builder.MoveOut(accesses, autoTarget);
    ASSERT_EQ(accesses.size(), 3u);
    EXPECT_EQ(accesses[0].name, "HDR");
    EXPECT_EQ(accesses[0].purpose, r::RenderResourceAccessPurpose::UNSPECIFIED);
    EXPECT_EQ(accesses[1].name, "RayBLAS2");
    EXPECT_EQ(accesses[1].usage, r::RenderResourceUsage::Write);
    EXPECT_EQ(accesses[1].purpose, r::RenderResourceAccessPurpose::AS_WRITE);
    EXPECT_EQ(accesses[2].name, "RayReflectionHistory");
    EXPECT_EQ(accesses[2].usage, r::RenderResourceUsage::ReadWrite);
    EXPECT_EQ(accesses[2].purpose, r::RenderResourceAccessPurpose::UAV);
    EXPECT_EQ(autoTarget, "LDR");
}

/// @brief 定数の名前は型付きにする前と同じ (構成テキスト・計測・Render Pass Viewer の表示が変わらない)。
TEST(GraphResourceIdTest, ConstantNamesMatchTheNamesUsedBeforeTyping)
{
    EXPECT_EQ(r::resname::OUTPUT.Name(), "Output");
    EXPECT_EQ(r::resname::EXTERNAL_REFLECTION_RESULT.Name(), "RayReflectionResult");
    EXPECT_EQ(r::resname::CUSTOM_POST_TARGETS[1].Name(), "CustomPostProcess1");
    EXPECT_EQ(r::OCCLUDER_DEPTH.Name(), "OccluderDepth");
    EXPECT_EQ(r::resname::BLOOM_CHAIN.At(2).Name(), "BloomChain2");
    EXPECT_EQ(r::resname::BLOOM_UP_CHAIN.At(0).Name(), "BloomUpChain0");
    EXPECT_EQ(r::resname::TAA_PHASE_HISTORIES.At(7).Name(), "TaaRawHistory7");
    EXPECT_EQ(r::resname::RAY_READ_BUFFERS.At(4).Name(), "RayReadBuffer4");
    EXPECT_EQ(r::resname::RAY_READ_TEXTURES.At(4).Name(), "RayReadTexture4");
    EXPECT_EQ(r::resname::RAY_REFLECTION_LIGHT_PROBES.At(1).Name(), "RayReflectionLightProbe1");
    EXPECT_EQ(r::resname::RAY_REFLECTION_PROBE_VISIBILITY.At(0).Name(), "RayReflectionProbeVisibility0");
    EXPECT_EQ(r::resname::RAY_VERTEX_BUFFERS.At(5).Name(), "RayVertex5");
    EXPECT_EQ(r::resname::RAY_INDEX_BUFFERS.At(5).Name(), "RayIndex5");
    EXPECT_EQ(r::resname::RAY_BOTTOM_LEVELS.At(5).Name(), "RayBLAS5");
}

/// @brief 前後のフレームの組は、今フレームの面と前フレームの面に、型付きにする前の 2 つの名前を持つ。
TEST(GraphResourceIdTest, HistoryPairsKeepTheCurrentAndPreviousNames)
{
    EXPECT_EQ(r::resname::RAY_REFLECTION_SURFACE.Current().Name(), "RayReflectionSurface");
    EXPECT_EQ(r::resname::RAY_REFLECTION_SURFACE.Previous().Name(), "RayReflectionSurfacePrevious");
    EXPECT_EQ(r::resname::RAY_REFLECTION_HISTORY.Current().Name(), "RayReflectionHistory");
    EXPECT_EQ(r::resname::RAY_REFLECTION_HISTORY.Previous().Name(), "RayReflectionHistoryPrevious");
    EXPECT_EQ(r::resname::RAY_GAME_HISTORY.Current().Name(), "RayGameHistoryNext");
    EXPECT_EQ(r::resname::RAY_GAME_HISTORY.Previous().Name(), "RayGameHistoryPrevious");
}

} // namespace
