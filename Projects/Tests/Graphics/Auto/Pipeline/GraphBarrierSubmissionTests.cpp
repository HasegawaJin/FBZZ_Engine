/// @file    GraphBarrierSubmissionTests.cpp
/// @brief   描画グラフが計画したバリアを DX12 の層が受け取る規則 (状態の追跡の «保持»・申告漏れの検出・従来と Enhanced Barriers の出し分け) を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
/// @note WARP (CPU で動く D3D12 の実装) のデバイスでコマンドリストへ記録し、DX12StateTracker が数えたバリアの数を見る。GPU で実行はしない。
/// @note Enhanced Barriers の検証は、WARP が対応していない環境では飛ばす。デバイスを作る関数のため d3d12.lib と dxgi.lib を pragma でつなぐ。
#include <TestKit/TestKit.hpp>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include "../../../../Graphics/src/RHI/Platform/DX12/Commands/DX12BarrierTranslation.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Commands/DX12StateTracker.hpp"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

namespace fbzz::tests {
namespace {

using Microsoft::WRL::ComPtr;
using renderer::DX12StateTracker;
using renderer::GraphQueue;
using renderer::GraphResourcePlane;
using renderer::GraphResourceUse;

constexpr UINT64 TEXTURE_SIZE = 64; ///< 試すテクスチャの一辺 [px]。
constexpr D3D12_RESOURCE_STATES SHADER_READ_STATES = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE; ///< 計画のシェーダー読み取りに当たる状態。

/// @brief 描画先にも UAV にもできる 64x64 の RGBA16F テクスチャの記述。
D3D12_RESOURCE_DESC TextureDesc()
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = TEXTURE_SIZE;
    desc.Height = static_cast<UINT>(TEXTURE_SIZE);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return desc;
}

/// @brief WARP のデバイス・コマンドリストと、試す資源を持つ土台。
class GraphBarrierSubmissionTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))
            || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device)))) {
            GTEST_SKIP() << "WARP の D3D12 デバイスを作れません";
        }
        ASSERT_TRUE(SUCCEEDED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocator))));
        ASSERT_TRUE(SUCCEEDED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocator.Get(), nullptr,
            IID_PPV_ARGS(&m_commands))));
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
        m_enhancedSupported = SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options)))
            && options.EnhancedBarriersSupported;
    }

    /// @brief 通常の確保 (committed) のテクスチャを作る。
    /// @param[in] state 作ったときの状態。
    ComPtr<ID3D12Resource> CreateTexture(D3D12_RESOURCE_STATES state)
    {
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        const D3D12_RESOURCE_DESC desc = TextureDesc();
        ComPtr<ID3D12Resource> texture;
        EXPECT_TRUE(SUCCEEDED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
            IID_PPV_ARGS(&texture))));
        return texture;
    }

    /// @brief ヒープへ置いたテクスチャを作り、状態の追跡へ «未活性» で登録する。
    /// @param[in,out] tracker 登録先。
    ComPtr<ID3D12Resource> CreatePlacedTexture(DX12StateTracker& tracker)
    {
        const D3D12_RESOURCE_DESC desc = TextureDesc();
        const D3D12_RESOURCE_ALLOCATION_INFO info = m_device->GetResourceAllocationInfo(0, 1, &desc);
        D3D12_HEAP_DESC heapDesc{};
        heapDesc.SizeInBytes = info.SizeInBytes;
        heapDesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        heapDesc.Alignment = info.Alignment;
        heapDesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
        EXPECT_TRUE(SUCCEEDED(m_device->CreateHeap(&heapDesc, IID_PPV_ARGS(&m_heap))));
        ComPtr<ID3D12Resource> texture;
        EXPECT_TRUE(SUCCEEDED(m_device->CreatePlacedResource(m_heap.Get(), 0, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
            IID_PPV_ARGS(&texture))));
        tracker.RegisterPlaced(texture.Get(), m_heap.Get(), 0, info.SizeInBytes);
        return texture;
    }

    /// @return 追跡している状態。追跡していなければ COMMON。
    static D3D12_RESOURCE_STATES StateOf(const DX12StateTracker& tracker, ID3D12Resource* resource)
    {
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        static_cast<void>(tracker.ReadState(resource, state));
        return state;
    }

    ComPtr<ID3D12Device> m_device; ///< WARP のデバイス。
    ComPtr<ID3D12CommandAllocator> m_allocator; ///< コマンドリストの記録先のメモリ。
    ComPtr<ID3D12GraphicsCommandList> m_commands; ///< バリアを記録するリスト。実行はしない。
    ComPtr<ID3D12Heap> m_heap; ///< ヒープへ置くテクスチャの置き先。
    bool m_enhancedSupported = false; ///< WARP が Enhanced Barriers に対応しているか。
};

} // namespace

/// @brief グラフが計画の使い方へ切り替えた資源は、同じ使い方の束縛で自動の遷移を出さない (読み取りはピクセルとそれ以外の両方で使える)。
TEST_F(GraphBarrierSubmissionTest, GraphHeldResourceGetsNoAutomaticTransition)
{
    DX12StateTracker tracker;
    tracker.ResetFrameStats();
    const auto texture = CreateTexture(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    tracker.Register(texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::RENDER_TARGET, false, GraphQueue::GRAPHICS);
    tracker.FlushGraphBarriers(m_commands.Get());
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    tracker.FlushBarriers(m_commands.Get());
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::GRAPHICS);
    tracker.FlushGraphBarriers(m_commands.Get());
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    tracker.FlushBarriers(m_commands.Get());

    const auto& stats = tracker.GetFrameStats();
    EXPECT_EQ(stats.graph.transitions, 2u);
    EXPECT_EQ(stats.graph.calls, 2u);
    EXPECT_EQ(stats.outside.transitions, 0u) << "グラフの資源に束縛のときの自動の遷移が出た";
    EXPECT_EQ(stats.outside.calls, 0u);
    EXPECT_EQ(stats.undeclaredUses, 0u);
    EXPECT_EQ(StateOf(tracker, texture.Get()), SHADER_READ_STATES);
    EXPECT_TRUE(SUCCEEDED(m_commands->Close()));
}

/// @brief 計画と違う使い方の束縛は申告漏れとして数え、保持を外して従来どおり遷移する (絵は壊さない)。グラフの外へ返した資源は数えない。
TEST_F(GraphBarrierSubmissionTest, MismatchedBindingIsCountedAndFallsBackToTheTracker)
{
    DX12StateTracker tracker;
    tracker.ResetFrameStats();
    const auto texture = CreateTexture(D3D12_RESOURCE_STATE_COMMON);
    tracker.Register(texture.Get(), D3D12_RESOURCE_STATE_COMMON);

    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::GRAPHICS);
    tracker.FlushGraphBarriers(m_commands.Get());
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    tracker.FlushBarriers(m_commands.Get());
    EXPECT_EQ(tracker.GetFrameStats().undeclaredUses, 1u);
    EXPECT_EQ(tracker.GetFrameStats().outside.transitions, 1u);
    EXPECT_EQ(StateOf(tracker, texture.Get()), D3D12_RESOURCE_STATE_RENDER_TARGET);

    // グラフの最後に外へ返した資源は、外の束縛が自由に遷移させてよい。
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::GRAPHICS);
    tracker.QueueGraphRelease(texture.Get());
    tracker.FlushGraphBarriers(m_commands.Get());
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    tracker.FlushBarriers(m_commands.Get());
    EXPECT_EQ(tracker.GetFrameStats().undeclaredUses, 1u) << "外へ返した資源の束縛を申告漏れと数えた";
    EXPECT_TRUE(SUCCEEDED(m_commands->Close()));
}

/// @brief 従来のバリア: コンピュートキューだけが触る面の読み取りはピクセル以外の読み取りにし、描画キューが読む前にピクセルの読み取りを足す。
/// @note コンピュートキューは PIXEL_SHADER_RESOURCE を含む状態から切り替えられないので、区間の中の切り替えはその状態を通らない。
TEST_F(GraphBarrierSubmissionTest, ComputeQueueReadsExcludePixelShaderState)
{
    DX12StateTracker tracker;
    tracker.SetEnhancedBarriers(false);
    tracker.ResetFrameStats();
    const auto texture = CreateTexture(D3D12_RESOURCE_STATE_COMMON);
    tracker.Register(texture.Get(), D3D12_RESOURCE_STATE_COMMON);

    // 区間へ渡す前に描画キューで UAV へ、区間の中でコンピュートキューが読み取りへ切り替える。
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::UNORDERED_ACCESS, false, GraphQueue::ASYNC_COMPUTE);
    tracker.FlushGraphBarriers(m_commands.Get());
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::ASYNC_COMPUTE);
    tracker.FlushGraphBarriers(m_commands.Get());
    EXPECT_EQ(StateOf(tracker, texture.Get()), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // コンピュートの束縛 (ピクセル以外の読み取り) は、保持中の状態のまま使える。
    tracker.QueueTransition(texture.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    tracker.FlushBarriers(m_commands.Get());

    // 区間の後、描画キューが読む前に、ピクセルの読み取りを足す。
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::GRAPHICS);
    tracker.FlushGraphBarriers(m_commands.Get());
    EXPECT_EQ(StateOf(tracker, texture.Get()), SHADER_READ_STATES);
    const auto& stats = tracker.GetFrameStats();
    EXPECT_EQ(stats.graph.transitions, 3u);
    EXPECT_EQ(stats.outside.transitions, 0u);
    EXPECT_EQ(stats.undeclaredUses, 0u);
    EXPECT_TRUE(SUCCEEDED(m_commands->Close()));
}

/// @brief 従来のバリア: 領域の引き継ぎは aliasing barrier・遷移・DiscardResource、加速構造の同期は資源を指さない UAV バリア 1 本。1 回の受け渡しは 1 回の呼び出し。
TEST_F(GraphBarrierSubmissionTest, LegacyBarriersAliasTransitionDiscardAndSyncAcceleration)
{
    DX12StateTracker tracker;
    tracker.SetEnhancedBarriers(false);
    tracker.ResetFrameStats();
    const auto texture = CreatePlacedTexture(tracker);

    tracker.QueueGraphAliasing(texture.Get());
    tracker.QueueGraphTransition(texture.Get(), GraphResourcePlane::COLOR, GraphResourceUse::RENDER_TARGET, true, GraphQueue::GRAPHICS);
    tracker.QueueAccelerationStructureSync();
    tracker.FlushGraphBarriers(m_commands.Get());

    const auto& graph = tracker.GetFrameStats().graph;
    EXPECT_FALSE(tracker.GetFrameStats().enhanced);
    EXPECT_EQ(graph.aliasing, 1u);
    EXPECT_EQ(graph.transitions, 1u);
    EXPECT_EQ(graph.discards, 1u);
    EXPECT_EQ(graph.uav, 1u) << "加速構造の同期は 1 本";
    EXPECT_EQ(graph.calls, 1u);
    EXPECT_EQ(StateOf(tracker, texture.Get()), D3D12_RESOURCE_STATE_RENDER_TARGET);
    EXPECT_TRUE(SUCCEEDED(m_commands->Close()));
}

/// @brief Enhanced Barriers: 領域の引き継ぎは全体の同期 (書き込みの種類ごとに 3 本) と UNDEFINED からの遷移 (Discard のフラグつき)、加速構造の同期は全体の同期 1 本。まとめて Barrier 1 回。
/// @note パスが書く資源のパスの中の切り替えも Enhanced Barrier で出す。申告に無い使い方は COMMON へ戻してから従来のバリアで遷移する (同じ資源へ種類を混ぜない)。WARP がすべての記録を受け付ける (Close が成功する) ことも確かめる。
TEST_F(GraphBarrierSubmissionTest, EnhancedBarriersFoldAliasingAndDiscardIntoOneCall)
{
    if (!m_enhancedSupported) {
        GTEST_SKIP() << "WARP が Enhanced Barriers に対応していません";
    }
    DX12StateTracker tracker;
    tracker.SetEnhancedBarriers(true);
    tracker.ResetFrameStats();
    const auto placed = CreatePlacedTexture(tracker);

    tracker.QueueGraphAliasing(placed.Get());
    tracker.QueueGraphTransition(placed.Get(), GraphResourcePlane::COLOR, GraphResourceUse::RENDER_TARGET, true, GraphQueue::GRAPHICS);
    tracker.QueueAccelerationStructureSync();
    tracker.FlushGraphBarriers(m_commands.Get());
    const auto graph = tracker.GetFrameStats().graph;
    EXPECT_TRUE(tracker.GetFrameStats().enhanced);
    EXPECT_EQ(graph.aliasing, renderer::ALIASING_SYNC_BARRIERS);
    EXPECT_EQ(graph.transitions, 1u);
    EXPECT_EQ(graph.discards, 1u);
    EXPECT_EQ(graph.uav, 1u);
    EXPECT_EQ(graph.calls, 1u);

    // 描画先として書くパスが、パスの中で同じ資源を読む: 申告漏れではなく、Enhanced Barrier で切り替えて保持を続ける。
    tracker.QueueTransition(placed.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    tracker.FlushBarriers(m_commands.Get());
    EXPECT_EQ(tracker.GetFrameStats().undeclaredUses, 0u);
    EXPECT_EQ(tracker.GetFrameStats().outside.transitions, 1u);
    // 次のパスが読むと計画した: すでに読み取りのレイアウトなので、何も出さない。
    tracker.QueueGraphTransition(placed.Get(), GraphResourcePlane::COLOR, GraphResourceUse::SHADER_READ, false, GraphQueue::GRAPHICS);
    tracker.FlushGraphBarriers(m_commands.Get());
    EXPECT_EQ(tracker.GetFrameStats().graph.transitions, 1u);

    // 読むと計画したパスが描画先として束縛した: 申告漏れ。COMMON へ戻す Enhanced Barrier と、従来の COMMON → 描画先の遷移。
    tracker.QueueTransition(placed.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    tracker.FlushBarriers(m_commands.Get());
    const auto& outside = tracker.GetFrameStats().outside;
    EXPECT_EQ(tracker.GetFrameStats().undeclaredUses, 1u);
    EXPECT_EQ(outside.transitions, 3u);
    EXPECT_EQ(outside.calls, 3u);
    EXPECT_TRUE(SUCCEEDED(m_commands->Close())) << "WARP が Enhanced Barriers の記録を拒んだ";
}

/// @brief 使い方から従来の状態と Enhanced Barriers の値への変換。
TEST_F(GraphBarrierSubmissionTest, TranslationMatchesTheSpecificationTables)
{
    EXPECT_EQ(renderer::LegacyStateOf(GraphResourceUse::RENDER_TARGET, GraphResourcePlane::DEPTH), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    EXPECT_EQ(renderer::LegacyStateOf(GraphResourceUse::SHADER_READ, GraphResourcePlane::COLOR), SHADER_READ_STATES);
    EXPECT_EQ(renderer::LegacyStateOf(GraphResourceUse::SHADER_READ, GraphResourcePlane::COLOR, GraphQueue::ASYNC_COMPUTE),
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) << "コンピュートキューだけが読む面にピクセルの読み取りを含めた";
    EXPECT_EQ(renderer::LegacyStateOf(GraphResourceUse::UNDEFINED, GraphResourcePlane::COLOR), D3D12_RESOURCE_STATE_COMMON);
    EXPECT_TRUE(renderer::SatisfiesState(SHADER_READ_STATES, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
    EXPECT_FALSE(renderer::SatisfiesState(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, SHADER_READ_STATES));
    EXPECT_FALSE(renderer::SatisfiesState(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
    EXPECT_FALSE(renderer::SatisfiesState(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    EXPECT_EQ(renderer::UseOfLegacyState(D3D12_RESOURCE_STATE_DEPTH_WRITE), GraphResourceUse::RENDER_TARGET);
    EXPECT_EQ(renderer::UseOfLegacyState(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), GraphResourceUse::SHADER_READ);
    EXPECT_FALSE(renderer::UseOfLegacyState(D3D12_RESOURCE_STATE_COPY_SOURCE).has_value());

    // Discard のフラグは UNDEFINED からの遷移にだけ付く。
    const auto undefined = renderer::ScopeOfUse(GraphResourceUse::UNDEFINED, GraphResourcePlane::COLOR);
    const auto target = renderer::ScopeOfUse(GraphResourceUse::RENDER_TARGET, GraphResourcePlane::COLOR);
    const auto read = renderer::ScopeOfUse(GraphResourceUse::SHADER_READ, GraphResourcePlane::COLOR);
    const auto activate = renderer::MakeTextureBarrier(nullptr, undefined, target, true);
    EXPECT_EQ(activate.LayoutBefore, D3D12_BARRIER_LAYOUT_UNDEFINED);
    EXPECT_EQ(activate.LayoutAfter, D3D12_BARRIER_LAYOUT_RENDER_TARGET);
    EXPECT_EQ(activate.SyncBefore, D3D12_BARRIER_SYNC_ALL) << "前の持ち主の処理を待ってから引き継ぐ";
    EXPECT_EQ(activate.AccessBefore, D3D12_BARRIER_ACCESS_NO_ACCESS);
    EXPECT_EQ(activate.Flags, D3D12_TEXTURE_BARRIER_FLAG_DISCARD);
    EXPECT_EQ(renderer::MakeTextureBarrier(nullptr, target, read, true).Flags, D3D12_TEXTURE_BARRIER_FLAG_NONE);

    // 領域の引き継ぎの全体の同期は、書き込みの種類ごとに 1 本 (1 本に複数の書き込みのアクセスを書くと記録が拒まれる)。
    for (const auto& barrier : renderer::MakeAliasingSync()) {
        EXPECT_EQ(barrier.AccessAfter, barrier.AccessBefore);
        EXPECT_NE(barrier.AccessBefore, D3D12_BARRIER_ACCESS_NO_ACCESS);
    }

    // 加速構造の同期は、構築の書き込み → 読み取り。レイアウトを持たないので全体の同期で表す。
    const auto acceleration = renderer::MakeAccelerationStructureSync();
    EXPECT_EQ(acceleration.SyncBefore, D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE);
    EXPECT_EQ(acceleration.AccessBefore, D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE);
    EXPECT_EQ(acceleration.AccessAfter, D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ);
}

} // namespace fbzz::tests
