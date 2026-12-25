/// @file    GraphicsStandaloneTests.cpp
/// @brief   Scene を使わず Graphics のパイプラインと GPU 描画を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <Core/Util/FileIO.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "../../../../Graphics/src/RHI/Platform/DX12/DX12Context.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Commands/DX12UploadArena.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Pipeline/DX12Shader.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Resources/DX12Buffer.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Resources/DX12Texture.hpp"
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <algorithm>
#include <atomic>
#include <chrono>
#include <d3dcommon.h>
#include <array>
#include <filesystem>
#include <future>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>
#include "../../Fixtures/EmptyOwnerFixture.hpp"

namespace fbzz::tests {
namespace {
class GraphicsStandaloneTest : public testkit::Fixture {};

class DX12RecordingTest : public testkit::Fixture {
protected:
    static constexpr uint32_t WINDOW_SIZE = 32;
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_window = CreateWindowExW(0, L"STATIC", L"Recording phase", WS_POPUP,
            0, 0, WINDOW_SIZE, WINDOW_SIZE, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
    }
    void TearDown() override
    {
        if (m_window) {
            DestroyWindow(m_window);
        }
        testkit::Fixture::TearDown();
    }
    HWND m_window = nullptr; ///< このテストでスワップチェーンを作成するウィンドウ。
};

/// @brief 前にコンパイルした結果があるときだけ、コンパイルを断る読み込みが成功し、同じバイトコードになる。HLSL が新しくなると、また断る。
TEST_F(GraphicsStandaloneTest, CompiledShadersLoadWithoutCompilingUntilTheSourceChanges)
{
    using renderer::DX12Shader;
    using renderer::StaleShaderPolicy;
    struct Source {
        const char* name; ///< ファイル名。拡張子が、シェーダーの種類を決める。
        const char* text; ///< HLSL。
    };
    constexpr std::array<Source, 2> SOURCES{{
        {"Fill.cs.hlsl", "[numthreads(1, 1, 1)]\nvoid CSMain() {}\n"},
        {"Plain.hlsl", "float4 VSMain(float3 position : POSITION) : SV_Position { return float4(position, 1.0f); }\n"
                       "float4 PSMain() : SV_Target { return 1.0f; }\n"},
    }};
    // コンパイルした結果は Shaders の下の compiled_dx12 へ置かれるため、ソースも同じ名前のフォルダーへ置く。
    const testkit::TempDir directory{"compiled-shader"};
    const auto folder = directory.File("Shaders");
    ASSERT_TRUE(std::filesystem::create_directories(folder));
    const auto bytesOf = [](const DX12Shader& shader) {
        return shader.GetComputeBytecode().BytecodeLength + shader.GetVertexBytecode().BytecodeLength + shader.GetPixelBytecode().BytecodeLength;
    };
    for (const auto& source : SOURCES) {
        SCOPED_TRACE(source.name);
        const auto file = folder / source.name;
        ASSERT_TRUE(util::file_io::WriteText(file.generic_string(), source.text));
        DX12Shader refused;
        EXPECT_FALSE(refused.Init(file.generic_string(), StaleShaderPolicy::REFUSE));

        DX12Shader compiled;
        ASSERT_TRUE(compiled.Init(file.generic_string()));
        DX12Shader loaded;
        EXPECT_TRUE(loaded.Init(file.generic_string(), StaleShaderPolicy::REFUSE));
        EXPECT_GT(bytesOf(compiled), 0u);
        EXPECT_EQ(bytesOf(loaded), bytesOf(compiled));
        EXPECT_EQ(loaded.GetContentHash(), compiled.GetContentHash());

        std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::minutes(1));
        EXPECT_FALSE(refused.Init(file.generic_string(), StaleShaderPolicy::REFUSE));
    }
}

/// @brief 頂点と索引の初期値は GPU_UPLOAD がない場合も DEFAULT に置き、部分更新で元のアドレスを上書きしない。
TEST_F(DX12RecordingTest, MeshBuffersKeepInitialDataResidentUntilFirstUpdate)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    auto* device = context.GetDevice();
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 options{};
    const bool supported = SUCCEEDED(device->CheckFeatureSupport(
        D3D12_FEATURE_D3D12_OPTIONS16, &options, sizeof(options))) && options.GPUUploadHeapSupported;
    const auto* setting = std::getenv("FBZZ_DX12_GPU_UPLOAD");
    const bool enabled = !setting || std::strcmp(setting, "0") != 0;
    const auto expectedHeap = supported && enabled ? D3D12_HEAP_TYPE_GPU_UPLOAD : D3D12_HEAP_TYPE_DEFAULT;

    // 初回提出と別スロットでの再提出はアリーナを消費しない。
    using Buffer = renderer::DX12Buffer;
    constexpr size_t RESIDENT_BYTES = 16 * 1024;
    constexpr size_t ELEMENT_COUNT = RESIDENT_BYTES / sizeof(uint32_t);
    std::vector<uint32_t> data(ELEMENT_COUNT, 1u);
    data.back() = 2u;
    const size_t bytes = data.size() * sizeof(uint32_t);
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(device, 2 * bytes));
    for (const auto kind : {Buffer::Kind::Vertex, Buffer::Kind::Index}) {
        Buffer buffer;
        ASSERT_TRUE(buffer.Init(&context, data.data(), bytes, sizeof(uint32_t), kind));
        D3D12_HEAP_PROPERTIES heap{};
        ASSERT_TRUE(SUCCEEDED(buffer.GetResource()->GetHeapProperties(&heap, nullptr)));
        EXPECT_EQ(heap.Type, expectedHeap);
        std::vector<uint32_t> initialCopy(ELEMENT_COUNT);
        ASSERT_TRUE(buffer.CopyData(0, bytes, initialCopy.data()));
        EXPECT_EQ(initialCopy, data);
        const auto address = [&]() {
            return kind == Buffer::Kind::Vertex ? buffer.GetVertexView(arena).BufferLocation
                                                : buffer.GetIndexView(arena).BufferLocation;
        };
        const auto initial = buffer.GetResource()->GetGPUVirtualAddress();
        arena.BeginFrame(0);
        EXPECT_EQ(address(), initial);
        arena.BeginFrame(1);
        EXPECT_EQ(address(), initial);
        EXPECT_EQ(arena.GetFrameUsage(1).usedBytes, 0u);
        ASSERT_NE(buffer.GetBindlessSrvIndex(), renderer::INVALID_BINDLESS_INDEX);
        EXPECT_EQ(buffer.GetSrvResource(), buffer.GetResource());

        // 先頭だけの変更では末尾を保ち、IA と SRV は新しい内容を別の領域から読む。
        constexpr uint32_t REPLACEMENT = 3;
        buffer.Update(&REPLACEMENT, sizeof(REPLACEMENT));
        const auto updated = address();
        EXPECT_NE(updated, 0u);
        EXPECT_NE(updated, initial);
        EXPECT_EQ(updated, address());
        ASSERT_NE(buffer.GetBindlessSrvIndex(), renderer::INVALID_BINDLESS_INDEX);
        EXPECT_NE(buffer.GetSrvResource(), buffer.GetResource());
        uint32_t last = 0;
        ASSERT_TRUE(buffer.CopyData(bytes - sizeof(last), sizeof(last), &last));
        EXPECT_EQ(last, data.back());
        if (kind == Buffer::Kind::Index) {
            EXPECT_FALSE(buffer.ValidateIndexRange(0, ELEMENT_COUNT, REPLACEMENT));
            EXPECT_TRUE(buffer.ValidateIndexRange(0, ELEMENT_COUNT, REPLACEMENT + 1));
        }
    }

    // しきい値未満のバッファは UPLOAD に置く。容量だけを指定したものは、番地が要るときに初めて UPLOAD へ作る。
    Buffer smallBuffer;
    ASSERT_TRUE(smallBuffer.Init(&context, data.data(), bytes - sizeof(uint32_t), sizeof(uint32_t), Buffer::Kind::Index));
    D3D12_HEAP_PROPERTIES heap{};
    ASSERT_TRUE(SUCCEEDED(smallBuffer.GetResource()->GetHeapProperties(&heap, nullptr)));
    EXPECT_EQ(heap.Type, D3D12_HEAP_TYPE_UPLOAD);
    Buffer dynamic;
    ASSERT_TRUE(dynamic.Init(&context, nullptr, bytes, sizeof(uint32_t), Buffer::Kind::Vertex));
    EXPECT_EQ(dynamic.GetResource(), nullptr);
    auto* created = dynamic.EnsureResource();
    ASSERT_NE(created, nullptr);
    EXPECT_EQ(dynamic.EnsureResource(), created);
    ASSERT_TRUE(SUCCEEDED(dynamic.GetResource()->GetHeapProperties(&heap, nullptr)));
    EXPECT_EQ(heap.Type, D3D12_HEAP_TYPE_UPLOAD);
}

/// @brief 大きく予約したバッファは、GPU の実体を作らず、書いた分だけを CPU に持つ。書き足しても短く書き直しても、書き換えない部分は残る。
TEST_F(DX12RecordingTest, ReservedBuffersHoldOnlyWhatWasWritten)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    constexpr size_t RESERVED_BYTES = 64 * 1024;
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(context.GetDevice(), RESERVED_BYTES));
    arena.BeginFrame(0);

    using Buffer = renderer::DX12Buffer;
    Buffer buffer;
    ASSERT_TRUE(buffer.Init(&context, nullptr, RESERVED_BYTES, sizeof(uint32_t), Buffer::Kind::Vertex));
    EXPECT_EQ(buffer.GetSize(), RESERVED_BYTES);
    EXPECT_EQ(buffer.GetCpuCopyBytes(), 0u);
    EXPECT_EQ(buffer.GetBindlessSrvIndex(), renderer::INVALID_BINDLESS_INDEX);

    // 描画ビューも SRV も、書いた分だけを見せる。GPU の実体は最後まで要らない。
    constexpr std::array<uint32_t, 3> FIRST{1, 2, 3};
    buffer.Update(FIRST.data(), sizeof(FIRST));
    EXPECT_EQ(buffer.GetCpuCopyBytes(), sizeof(FIRST));
    const auto view = buffer.GetVertexView(arena);
    EXPECT_NE(view.BufferLocation, 0u);
    EXPECT_EQ(view.SizeInBytes, sizeof(FIRST));
    ASSERT_NE(buffer.GetBindlessSrvIndex(), renderer::INVALID_BINDLESS_INDEX);
    EXPECT_EQ(buffer.GetSrvResource()->GetDesc().Width, sizeof(FIRST));
    EXPECT_EQ(buffer.GetResource(), nullptr);

    // 長い更新で広がり、その後の短い更新では後ろの内容が残る。書いていない範囲は読めない。
    constexpr std::array<uint32_t, 5> LONGER{4, 5, 6, 7, 8};
    constexpr uint32_t REPLACEMENT = 9;
    buffer.Update(LONGER.data(), sizeof(LONGER));
    buffer.Update(&REPLACEMENT, sizeof(REPLACEMENT));
    EXPECT_EQ(buffer.GetCpuCopyBytes(), sizeof(LONGER));
    std::array<uint32_t, 5> content{};
    ASSERT_TRUE(buffer.CopyData(0, sizeof(content), content.data()));
    EXPECT_EQ(content, (std::array<uint32_t, 5>{REPLACEMENT, 5, 6, 7, 8}));
    uint32_t beyond = 0;
    EXPECT_FALSE(buffer.CopyData(sizeof(content), sizeof(beyond), &beyond));
}

/// @brief 初期値のある小さいバッファは、最初の更新で書き換えない続きを引き継ぐ。
TEST_F(DX12RecordingTest, FirstUpdateKeepsTheRestOfSmallInitialData)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    constexpr size_t ARENA_BYTES = 1024;
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(context.GetDevice(), ARENA_BYTES));
    arena.BeginFrame(0);

    using Buffer = renderer::DX12Buffer;
    constexpr std::array<uint32_t, 4> INITIAL{1, 2, 3, 4};
    constexpr uint32_t REPLACEMENT = 9;
    Buffer filled;
    ASSERT_TRUE(filled.Init(&context, INITIAL.data(), sizeof(INITIAL), 0, Buffer::Kind::Index));
    filled.Update(&REPLACEMENT, sizeof(REPLACEMENT));
    std::array<uint32_t, 4> content{};
    ASSERT_TRUE(filled.CopyData(0, sizeof(content), content.data()));
    EXPECT_EQ(content, (std::array<uint32_t, 4>{REPLACEMENT, 2, 3, 4}));
    EXPECT_EQ(filled.GetIndexView(arena).SizeInBytes, sizeof(INITIAL));
}

/// @brief 書き込む前の予約を描いても、GPU には予約した大きさの実体を見せる。
TEST_F(DX12RecordingTest, UnwrittenReservationsStillHaveAGpuAddress)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    constexpr size_t RESERVED_BYTES = 1024;
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(context.GetDevice(), RESERVED_BYTES));
    arena.BeginFrame(0);

    renderer::DX12Buffer unwritten;
    ASSERT_TRUE(unwritten.Init(&context, nullptr, RESERVED_BYTES, sizeof(uint32_t), renderer::DX12Buffer::Kind::Vertex));
    const auto view = unwritten.GetVertexView(arena);
    ASSERT_NE(unwritten.GetResource(), nullptr);
    EXPECT_EQ(view.BufferLocation, unwritten.GetResource()->GetGPUVirtualAddress());
    EXPECT_EQ(view.SizeInBytes, RESERVED_BYTES);
}

/// @brief 作った側と内容を共有したバッファは、自分のコピーを持たない。GPU が読むものと、CPU から読み返せる内容は変わらない。
TEST_F(DX12RecordingTest, SharedContentReplacesTheOwnCopyUntilTheFirstUpdate)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    constexpr uint32_t COUNT = 4 * 1024;
    constexpr size_t BYTES = COUNT * sizeof(uint32_t);
    std::vector<uint32_t> ascending(COUNT);
    std::iota(ascending.begin(), ascending.end(), 0u);
    renderer::SharedArray<uint32_t> source(std::move(ascending));
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(context.GetDevice(), 2 * BYTES));
    arena.BeginFrame(0);

    // 共有しても、GPU が読む番地・大きさ・SRV はそのまま残る。
    using Buffer = renderer::DX12Buffer;
    Buffer buffer;
    ASSERT_TRUE(buffer.Init(&context, source.data(), BYTES, 0, Buffer::Kind::Index));
    ASSERT_EQ(buffer.GetCpuCopyBytes(), BYTES);
    const auto srv = buffer.GetBindlessSrvIndex();
    const auto before = buffer.GetIndexView(arena);
    std::shared_ptr<const void> content = source.Content();
    const std::weak_ptr<const void> shared = content;
    buffer.ShareCpuCopy(std::move(content));
    EXPECT_EQ(buffer.GetCpuCopyBytes(), 0u);
    const auto after = buffer.GetIndexView(arena);
    EXPECT_EQ(after.BufferLocation, before.BufferLocation);
    EXPECT_EQ(after.SizeInBytes, before.SizeInBytes);
    EXPECT_EQ(buffer.GetBindlessSrvIndex(), srv);

    // 作った側が配列を書き換えても捨てても、バッファから読む内容は変わらない。
    source.Edit().assign(COUNT, 0u);
    ASSERT_FALSE(shared.expired());
    uint32_t second = 0;
    ASSERT_TRUE(buffer.CopyData(sizeof(second), sizeof(second), &second));
    EXPECT_EQ(second, 1u);
    EXPECT_TRUE(buffer.ValidateIndexRange(0, COUNT, COUNT));
    EXPECT_FALSE(buffer.ValidateIndexRange(0, COUNT, COUNT - 1));

    // 最初の更新で自分のコピーへ戻り、書き換えない続きを引き継いで、共有を終える。
    constexpr std::array<uint32_t, 2> REPLACEMENT{ 7, 8 };
    buffer.Update(REPLACEMENT.data(), sizeof(REPLACEMENT));
    EXPECT_EQ(buffer.GetCpuCopyBytes(), BYTES);
    EXPECT_TRUE(shared.expired());
    std::array<uint32_t, 3> front{};
    uint32_t last = 0;
    ASSERT_TRUE(buffer.CopyData(0, sizeof(front), front.data()));
    ASSERT_TRUE(buffer.CopyData(BYTES - sizeof(last), sizeof(last), &last));
    EXPECT_EQ(front, (std::array<uint32_t, 3>{ 7, 8, 2 }));
    EXPECT_EQ(last, COUNT - 1);
    EXPECT_EQ(buffer.GetIndexView(arena).SizeInBytes, BYTES);

    // 読み返しは、CPU からは遅い GPU 側の実体ではなく、渡された内容から行う。見分けるため、ここだけ初期値と違う値を渡す。
    Buffer marked;
    ASSERT_TRUE(marked.Init(&context, source.data(), BYTES, 0, Buffer::Kind::Index));
    marked.ShareCpuCopy(renderer::SharedArray<uint32_t>(std::vector<uint32_t>(COUNT, 5u)).Content());
    ASSERT_TRUE(marked.CopyData(0, sizeof(second), &second));
    EXPECT_EQ(second, 5u);
}

/// @brief 更新した後のバッファと、もともとコピーを残さない小さいバッファは、渡された内容を抱えない。
TEST_F(DX12RecordingTest, BuffersWithoutAnInitialCopyDoNotHoldSharedContent)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    using Buffer = renderer::DX12Buffer;
    constexpr std::array<uint32_t, 3> INITIAL{ 1, 2, 3 };
    constexpr uint32_t REPLACEMENT = 9;
    for (const bool updated : { false, true }) {
        SCOPED_TRACE(updated);
        Buffer buffer;
        ASSERT_TRUE(buffer.Init(&context, INITIAL.data(), sizeof(INITIAL), 0, Buffer::Kind::Index));
        if (updated) {
            buffer.Update(&REPLACEMENT, sizeof(REPLACEMENT));
        }
        std::array<uint32_t, 3> before{};
        ASSERT_TRUE(buffer.CopyData(0, sizeof(before), before.data()));

        const auto content = std::make_shared<std::array<uint32_t, 3>>();
        buffer.ShareCpuCopy(content);

        EXPECT_EQ(content.use_count(), 1);
        std::array<uint32_t, 3> after{};
        ASSERT_TRUE(buffer.CopyData(0, sizeof(after), after.data()));
        EXPECT_EQ(after, before);
    }
}

/// @brief 読み返し用のコピーを手放しても、GPU が読む番地・大きさ・SRV は変わらない。CPU から更新した後のコピーは、描画の元データなので残る。
TEST_F(DX12RecordingTest, ReleasingTheCpuCopyKeepsWhatTheGpuReads)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    constexpr size_t BYTES = 16 * 1024;
    const std::vector<uint32_t> data(BYTES / sizeof(uint32_t), 1u);
    renderer::DX12UploadArena arena;
    ASSERT_TRUE(arena.Initialize(context.GetDevice(), 2 * BYTES));
    arena.BeginFrame(0);

    // 更新していないバッファは、コピーが無くても同じ実体を読む。
    using Buffer = renderer::DX12Buffer;
    Buffer untouched;
    ASSERT_TRUE(untouched.Init(&context, data.data(), BYTES, sizeof(uint32_t), Buffer::Kind::Vertex));
    EXPECT_EQ(untouched.GetCpuCopyBytes(), BYTES);
    const auto srv = untouched.GetBindlessSrvIndex();
    ASSERT_NE(srv, renderer::INVALID_BINDLESS_INDEX);
    const auto before = untouched.GetVertexView(arena);
    untouched.ReleaseCpuCopy();
    EXPECT_EQ(untouched.GetCpuCopyBytes(), 0u);
    const auto after = untouched.GetVertexView(arena);
    EXPECT_EQ(after.BufferLocation, before.BufferLocation);
    EXPECT_EQ(after.SizeInBytes, before.SizeInBytes);
    EXPECT_EQ(after.SizeInBytes, BYTES);
    EXPECT_EQ(untouched.GetBindlessSrvIndex(), srv);

    // 更新したバッファは、次のフレームでもう一度写す元データとしてコピーを持ち続ける。
    Buffer updated;
    ASSERT_TRUE(updated.Init(&context, data.data(), BYTES, sizeof(uint32_t), Buffer::Kind::Vertex));
    constexpr uint32_t REPLACEMENT = 3;
    updated.Update(&REPLACEMENT, sizeof(REPLACEMENT));
    updated.ReleaseCpuCopy();
    EXPECT_EQ(updated.GetCpuCopyBytes(), BYTES);
    std::array<uint32_t, 2> front{};
    ASSERT_TRUE(updated.CopyData(0, sizeof(front), front.data()));
    EXPECT_EQ(front, (std::array<uint32_t, 2>{REPLACEMENT, 1u}));
    EXPECT_NE(updated.GetVertexView(arena).BufferLocation, 0u);
}

/// @brief 描画キューが停止中でもメッシュの作成は戻り、フレーム開始の前後に作った実体を同じ描画提出から読める。
TEST_F(DX12RecordingTest, MeshBuffersUploadBeforeFirstGpuReadWithoutCpuWait)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    auto* device = context.GetDevice();
    auto& sync = context.GetFrameSync();
    sync.Flush();

    // 先行する描画を止め、初期転送ごとに GPU の完了まで待たないことを確かめる。
    using Buffer = renderer::DX12Buffer;
    constexpr size_t ELEMENT_COUNT = 16384;
    constexpr size_t BYTES = ELEMENT_COUNT * sizeof(uint32_t);
    std::vector<uint32_t> vertices(ELEMENT_COUNT);
    for (size_t i = 0; i < vertices.size(); ++i) {
        vertices[i] = static_cast<uint32_t>(i + 1);
    }
    Buffer vertex;
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    ASSERT_TRUE(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    ASSERT_TRUE(SUCCEEDED(sync.GetCommandQueue()->Wait(gate.Get(), 1)));
    auto upload = std::async(std::launch::async, [&] {
        return vertex.Init(&context, vertices.data(), BYTES, sizeof(uint32_t), Buffer::Kind::Vertex);
    });
    // 同期処理に退行した場合も待ちを解除してからテストを終了する。
    const auto whileBlocked = upload.wait_for(std::chrono::seconds(5));
    ASSERT_TRUE(SUCCEEDED(gate->Signal(1)));
    EXPECT_EQ(whileBlocked, std::future_status::ready);
    ASSERT_TRUE(upload.get());

    // 頂点の初期値、フレーム中に作る索引の初期値と部分更新後の SRV を別々の領域に集める。
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto description = vertex.GetResource()->GetDesc();
    description.Width = 3 * BYTES;
    description.Flags = D3D12_RESOURCE_FLAG_NONE;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    ASSERT_TRUE(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &description, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));

    ASSERT_TRUE(context.BeginFrame());
    std::vector<uint32_t> indices(vertices.rbegin(), vertices.rend());
    Buffer index;
    ASSERT_TRUE(index.Init(&context, indices.data(), BYTES, sizeof(uint32_t), Buffer::Kind::Index));
    auto* commands = sync.GetCommandList();
    commands->CopyBufferRegion(readback.Get(), 0, vertex.GetResource(), 0, BYTES);
    commands->CopyBufferRegion(readback.Get(), BYTES, index.GetResource(), 0, BYTES);
    constexpr uint32_t REPLACEMENT = 37;
    index.Update(&REPLACEMENT, sizeof(REPLACEMENT));
    ASSERT_NE(index.GetBindlessSrvIndex(), renderer::INVALID_BINDLESS_INDEX);
    commands->CopyBufferRegion(readback.Get(), 2 * BYTES, index.GetSrvResource(), 0, BYTES);
    ASSERT_GT(context.EndFrame(), 0u);
    sync.Flush();

    // CPU 側の保持データで成功と判定せず、GPU が見た各バイトを元の配列と照合する。
    void* mapped = nullptr;
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
    const auto* data = static_cast<const uint8_t*>(mapped);
    EXPECT_EQ(std::memcmp(data, vertices.data(), BYTES), 0);
    EXPECT_EQ(std::memcmp(data + BYTES, indices.data(), BYTES), 0);
    indices.front() = REPLACEMENT;
    EXPECT_EQ(std::memcmp(data + 2 * BYTES, indices.data(), BYTES), 0);
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
}

/// @brief デバイス削除を表すフェンス値で非同期テクスチャを公開しない。
TEST_F(DX12RecordingTest, RemovedFenceDoesNotCompleteTextureUpload)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    auto* fence = context.GetFrameSync().GetFrameRetirementFence();
    const auto previous = fence->GetCompletedValue();
    ASSERT_TRUE(SUCCEEDED(fence->Signal(UINT64_MAX)));
    EXPECT_NE(context.GetUploads().GetUploadStatus(1), renderer::UploadStatus::COMPLETE);
    ASSERT_TRUE(SUCCEEDED(fence->Signal(previous)));
}

/// @brief 同期登録も専用コピーキューのフェンスを通り、無効時は描画キューで登録できる。
TEST_F(DX12RecordingTest, SynchronousTextureRegistrationPrefersCopyQueue)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetUploads().SetUseCopyQueue(true);
    if (!context.GetUploads().UsesCopyQueue()) {
        GTEST_SKIP() << "専用コピーキューを利用できません";
    }
    const std::array<uint8_t, 4> pixel{17, 31, 63, 255};
    const renderer::DX12UploadQueue::TextureMip mip{pixel.data(), 1, 1, pixel.size()};
    const std::span levels(&mip, 1);
    Microsoft::WRL::ComPtr<ID3D12Resource> first;
    Microsoft::WRL::ComPtr<ID3D12Resource> immediate;
    Microsoft::WRL::ComPtr<ID3D12Resource> last;
    uint64_t before = 0;
    uint64_t after = 0;
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMipsAsync(levels, DXGI_FORMAT_R8G8B8A8_UNORM, first, before));
    ASSERT_NE(before & renderer::DX12UploadQueue::kCopyQueueTokenBit, 0u);
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMips(levels, DXGI_FORMAT_R8G8B8A8_UNORM, immediate));
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMipsAsync(levels, DXGI_FORMAT_R8G8B8A8_UNORM, last, after));
    EXPECT_GT(after - before, 1u);
    context.GetUploads().SetUseCopyQueue(false);
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMips(levels, DXGI_FORMAT_R8G8B8A8_UNORM, immediate));
}

constexpr size_t BLOCK_BYTES = 16; ///< BC7 の 4x4 画素ぶんのブロック 1 つの大きさ [byte]。
using BlockLevels = std::array<std::array<uint8_t, 4 * BLOCK_BYTES>, 4>; ///< 段ごとに最大 2x2 ブロック。

/// @brief 8x8 の BC7 の 4 段。8x8 は横 2 x 縦 2 ブロック、4x4 以下の 3 段は 1 ブロックずつ。
/// @note 段や行の取り違えを見つけられるよう、すべて違う値で埋める。
BlockLevels MakeBlockLevels()
{
    BlockLevels blocks{};
    for (size_t level = 0; level < blocks.size(); ++level) {
        for (size_t byte = 0; byte < blocks[level].size(); ++byte) {
            blocks[level][byte] = static_cast<uint8_t>(level * 64 + byte);
        }
    }
    return blocks;
}

/// @brief blocks の画素を借りるミップ列。
std::array<renderer::TextureMipData, 4> DescribeBlockLevels(const BlockLevels& blocks)
{
    constexpr auto BC7 = renderer::TexturePixelFormat::BC7;
    return {{{blocks[0].data(), 8, 8, BC7}, {blocks[1].data(), 4, 4, BC7}, {blocks[2].data(), 2, 2, BC7}, {blocks[3].data(), 1, 1, BC7}}};
}

/// @brief 読み取り状態のテクスチャを GPU から読み戻し、全段が blocks と同じことを確かめる。
void ExpectBlockLevels(renderer::DX12Context& context, renderer::DX12Texture& texture, const BlockLevels& blocks)
{
    EXPECT_EQ(texture.GetBytesPerTexel(), 1u);
    EXPECT_TRUE(texture.IsRayMaterialTexture());
    const auto description = texture.GetResource()->GetDesc();
    ASSERT_EQ(description.Format, DXGI_FORMAT_BC7_UNORM);
    ASSERT_EQ(description.MipLevels, blocks.size());

    // 全段を 1 つの読み戻し用バッファへ並べて写す。
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 4> layouts{};
    UINT64 size = 0;
    context.GetDevice()->GetCopyableFootprints(&description, 0, static_cast<UINT>(layouts.size()), 0,
        layouts.data(), nullptr, nullptr, &size);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    ASSERT_TRUE(SUCCEEDED(context.GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
    ASSERT_TRUE(context.BeginFrame());
    auto* commands = context.GetFrameSync().GetCommandList();
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {texture.GetResource(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
    commands->ResourceBarrier(1, &barrier);
    for (UINT level = 0; level < layouts.size(); ++level) {
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = texture.GetResource();
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source.SubresourceIndex = level;
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = readback.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = layouts[level];
        commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }
    ASSERT_GT(context.EndFrame(), 0u);
    context.GetFrameSync().Flush();

    void* mapped = nullptr;
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
    for (size_t level = 0; level < layouts.size(); ++level) {
        SCOPED_TRACE(level);
        const auto* bytes = static_cast<const uint8_t*>(mapped) + layouts[level].Offset;
        const size_t blocksPerSide = level == 0 ? 2 : 1;
        const size_t rowBytes = blocksPerSide * BLOCK_BYTES;
        for (size_t row = 0; row < blocksPerSide; ++row) {
            EXPECT_EQ(std::memcmp(bytes + row * layouts[level].Footprint.RowPitch,
                blocks[level].data() + row * rowBytes, rowBytes), 0);
        }
    }
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
}

/// @brief BC7 のミップ列を、4 画素に満たない段まで GPU へ転送し、同じバイト列を読み戻せる。
TEST_F(DX12RecordingTest, UploadsBlockCompressedMipsWithoutChangingTheirBytes)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    const auto blocks = MakeBlockLevels();
    const auto mips = DescribeBlockLevels(blocks);
    renderer::DX12Texture texture;
    ASSERT_TRUE(texture.InitFromDataMips(&context, mips.data(), static_cast<uint32_t>(mips.size())));
    ExpectBlockLevels(context, texture, blocks);
}

/// @brief 確保と画素のコピーを別のスレッドで済ませた転送も、投入すれば同じバイト列になる。準備だけで捨てても、後の転送は続けられる。
TEST_F(DX12RecordingTest, StagedTexturesAreSubmittedLaterWithoutChangingTheirBytes)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetUploads().SetUseCopyQueue(true);
    if (!context.GetUploads().UsesCopyQueue()) {
        GTEST_SKIP() << "専用コピーキューを利用できません";
    }
    context.GetSwapChain().SetRenderWhenOccluded(true);
    auto blocks = MakeBlockLevels();
    const auto mips = DescribeBlockLevels(blocks);
    const auto stage = [&] { return renderer::DX12Texture::Stage(context, mips.data(), static_cast<uint32_t>(mips.size())); };
    EXPECT_NE(std::async(std::launch::async, stage).get(), nullptr);
    const auto staged = std::async(std::launch::async, stage).get();
    ASSERT_NE(staged, nullptr);

    // 準備から戻った後は、元の画素を使わない。
    const auto expected = blocks;
    for (auto& level : blocks) {
        level.fill(0);
    }
    renderer::DX12Texture texture;
    uint64_t token = 0;
    ASSERT_TRUE(texture.InitFromStaged(&context, *staged, token));
    EXPECT_NE(token & renderer::DX12UploadQueue::kCopyQueueTokenBit, 0u);
    EXPECT_EQ(texture.GetWidth(), 8u);
    EXPECT_FALSE(renderer::DX12Texture().InitFromStaged(&context, *staged, token)) << "引き取った後の実体を、もう一度投入した";
    // 同期転送は、先に積んだコピーが終わった後に戻る。次のフレームの先頭で、読み取り状態へ移る。
    Microsoft::WRL::ComPtr<ID3D12Resource> synchronous;
    const std::array<uint8_t, 4> pixel{};
    ASSERT_TRUE(context.GetUploads().UploadTexture2D(pixel.data(), 1, 1, synchronous));
    ExpectBlockLevels(context, texture, expected);

    context.GetUploads().SetUseCopyQueue(false);
    EXPECT_EQ(stage(), nullptr) << "描画キューで転送する構成では、下準備を分けられない";
}

/// @brief 0 段目が 4 の倍数でない BC7 と、形式の混ざったミップ列は、デバイスへ渡す前に断る。
TEST_F(DX12RecordingTest, RejectsUnalignedAndMixedBlockCompressedMips)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    const std::array<uint8_t, 64> pixels{};
    constexpr auto BC7 = renderer::TexturePixelFormat::BC7;
    const renderer::TextureMipData unaligned{pixels.data(), 6, 4, BC7};
    const std::array<renderer::TextureMipData, 2> mixed{{{pixels.data(), 4, 4, BC7}, {pixels.data(), 2, 2}}};

    renderer::DX12Texture texture;
    EXPECT_FALSE(texture.InitFromDataMips(&context, &unaligned, 1));
    EXPECT_FALSE(texture.InitFromDataMips(&context, mixed.data(), static_cast<uint32_t>(mixed.size())));
}

/// @brief フレーム外の矩形更新は描画キューが停止中でも返り、後続の GPU コマンドから更新値を読める。
TEST_F(DX12RecordingTest, UpdatesDynamicTextureWithoutWaitingForEarlierGpuWork)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    renderer::DX12Texture texture;
    ASSERT_TRUE(texture.InitDynamic(&context, nullptr, 2, 1, renderer::DynamicTextureFormat::R8));
    context.GetFrameSync().Flush();

    // 既存の GPU 作業をフェンスで止めたまま、CPU が連続更新を受け付けるか確認する。
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    ASSERT_TRUE(SUCCEEDED(context.GetDevice()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    ASSERT_TRUE(SUCCEEDED(context.GetFrameSync().GetCommandQueue()->Wait(gate.Get(), 1)));
    auto update = std::async(std::launch::async, [&texture] {
        uint8_t pixel = 42;
        const bool first = texture.UpdateRegion(1, 0, 1, 1, &pixel, 1);
        pixel = 173;
        const bool second = texture.UpdateRegion(1, 0, 1, 1, &pixel, 1);
        return first && second;
    });
    // 上限は同期経路へ退行したテストを回収するためだけに使う。GPU の実行速度は測らない。
    const auto updatedWhileBlocked = update.wait_for(std::chrono::seconds(5));
    const HRESULT releaseGate = gate->Signal(1);
    EXPECT_EQ(updatedWhileBlocked, std::future_status::ready);
    ASSERT_TRUE(SUCCEEDED(releaseGate));
    ASSERT_TRUE(update.get());

    // 同じキューの次のフレームから、ゼロ初期化した左画素と最後に更新した右画素を読む。
    const auto description = texture.GetResource()->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 size = 0;
    context.GetDevice()->GetCopyableFootprints(&description, 0, 1, 0, &layout, nullptr, nullptr, &size);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    ASSERT_TRUE(SUCCEEDED(context.GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
    ASSERT_TRUE(context.BeginFrame());
    auto* commands = context.GetFrameSync().GetCommandList();
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {texture.GetResource(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
    commands->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = texture.GetResource();
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = layout;
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    ASSERT_GT(context.EndFrame(), 0u);
    context.GetFrameSync().Flush();

    void* mapped = nullptr;
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
    const auto* pixels = static_cast<const uint8_t*>(mapped) + layout.Offset;
    EXPECT_EQ(pixels[0], 0);
    EXPECT_EQ(pixels[1], 173);
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
}

/// @brief フレーム開始後に終わったコピーは、同じフレーム内で未遷移のまま公開しない。
TEST_F(DX12RecordingTest, CompletedCopyBecomesPublishableAtFrameBoundary)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetUploads().SetUseCopyQueue(true);
    if (!context.GetUploads().UsesCopyQueue()) {
        GTEST_SKIP() << "専用コピーキューを利用できません";
    }
    context.GetSwapChain().SetRenderWhenOccluded(true);
    ASSERT_TRUE(context.BeginFrame());

    const std::array<uint8_t, 4> pixel{17, 31, 63, 255};
    const renderer::DX12UploadQueue::TextureMip mip{pixel.data(), 1, 1, pixel.size()};
    const std::span levels(&mip, 1);
    Microsoft::WRL::ComPtr<ID3D12Resource> streamed;
    Microsoft::WRL::ComPtr<ID3D12Resource> synchronous;
    uint64_t token = 0;
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMipsAsync(levels, DXGI_FORMAT_R8G8B8A8_UNORM, streamed, token));
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMips(levels, DXGI_FORMAT_R8G8B8A8_UNORM, synchronous));
    EXPECT_EQ(context.GetUploads().GetUploadStatus(token), renderer::UploadStatus::PENDING);
    ASSERT_GT(context.EndFrame(), 0u);
    EXPECT_EQ(context.GetUploads().GetUploadStatus(token), renderer::UploadStatus::COMPLETE);
    ASSERT_TRUE(context.BeginFrame());
    EXPECT_EQ(context.GetUploads().GetUploadStatus(token), renderer::UploadStatus::COMPLETE);
    ASSERT_GT(context.EndFrame(), 0u);
}

void CALLBACK MarkTextureDestroyed(void* data)
{
    static_cast<std::atomic_bool*>(data)->store(true);
}

/// @brief ハンドルを手放しても、読み取り遷移を提出した DIRECT フレームが終わるまで転送先を生かす。
TEST_F(DX12RecordingTest, DiscardedCopySurvivesItsGraphicsFrame)
{
    std::atomic_bool destroyed = false;
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetUploads().SetUseCopyQueue(true);
    if (!context.GetUploads().UsesCopyQueue()) {
        GTEST_SKIP() << "専用コピーキューを利用できません";
    }
    context.GetSwapChain().SetRenderWhenOccluded(true);

    const std::array<uint8_t, 4> pixel{17, 31, 63, 255};
    const renderer::DX12UploadQueue::TextureMip mip{pixel.data(), 1, 1, pixel.size()};
    const std::span levels(&mip, 1);
    Microsoft::WRL::ComPtr<ID3D12Resource> streamed;
    Microsoft::WRL::ComPtr<ID3D12Resource> synchronous;
    uint64_t token = 0;
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMipsAsync(levels, DXGI_FORMAT_R8G8B8A8_UNORM, streamed, token));
    ASSERT_TRUE(context.GetUploads().UploadTexture2DMips(levels, DXGI_FORMAT_R8G8B8A8_UNORM, synchronous));
    Microsoft::WRL::ComPtr<ID3DDestructionNotifier> notifier;
    ASSERT_TRUE(SUCCEEDED(streamed.As(&notifier)));
    UINT registration = 0;
    ASSERT_TRUE(SUCCEEDED(notifier->RegisterDestructionCallback(MarkTextureDestroyed, &destroyed, &registration)));
    notifier.Reset();
    streamed.Reset();

    // GPU の描画を止めたまま、CPU だけ次のフレームの退役処理まで進める。
    struct QueueGate {
        Microsoft::WRL::ComPtr<ID3D12Fence> fence; ///< テスト終了時は必ず GPU の待ちを解除する。
        ~QueueGate()
        {
            if (fence) {
                (void)fence->Signal(1);
            }
        }
    } gate;
    ASSERT_TRUE(SUCCEEDED(context.GetDevice()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate.fence))));
    ASSERT_TRUE(SUCCEEDED(context.GetFrameSync().GetCommandQueue()->Wait(gate.fence.Get(), 1)));
    ASSERT_TRUE(context.BeginFrame());
    ASSERT_GT(context.EndFrame(), 0u);
    ASSERT_TRUE(context.BeginFrame());
    EXPECT_FALSE(destroyed.load());
    ASSERT_TRUE(SUCCEEDED(gate.fence->Signal(1)));
    ASSERT_GT(context.EndFrame(), 0u);
    context.GetFrameSync().Flush();
}

/// @brief 行・深度方向に余白がある 3D 入力を両方のキューで転送し、GPU から各画素を読み戻す。
TEST_F(DX12RecordingTest, TextureUploadPreservesPaddedVolumeRowsOnBothQueues)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width = 3;
    desc.Height = 2;
    desc.DepthOrArraySize = 2;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    constexpr size_t SOURCE_ROW_PITCH = 5;
    constexpr size_t SOURCE_SLICE_PITCH = 9;
    std::array<uint8_t, SOURCE_SLICE_PITCH * 2> pixels{};
    for (size_t index = 0; index < pixels.size(); ++index) {
        pixels[index] = static_cast<uint8_t>(index + 1);
    }
    const D3D12_SUBRESOURCE_DATA source{pixels.data(), SOURCE_ROW_PITCH, SOURCE_SLICE_PITCH};

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 size = 0;
    context.GetDevice()->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &size);
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    ASSERT_TRUE(SUCCEEDED(context.GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));

    for (const bool useCopyQueue : {true, false}) {
        SCOPED_TRACE(useCopyQueue);
        context.GetUploads().SetUseCopyQueue(useCopyQueue);
        ASSERT_TRUE(context.BeginFrame());
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        ASSERT_TRUE(context.GetUploads().UploadTextureSubresources(desc, std::span(&source, 1), texture));

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {texture.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
        auto* commands = context.GetFrameSync().GetCommandList();
        commands->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = texture.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = readback.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = layout;
        commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        const auto frame = context.EndFrame();
        ASSERT_GT(frame, 0u);
        context.GetFrameSync().Flush();
        ASSERT_EQ(context.GetUploads().GetUploadStatus(frame), renderer::UploadStatus::COMPLETE);

        void* mapped = nullptr;
        ASSERT_TRUE(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
        const auto* result = static_cast<const uint8_t*>(mapped);
        for (size_t slice = 0; slice < desc.DepthOrArraySize; ++slice) {
            for (size_t row = 0; row < desc.Height; ++row) {
                const auto* expected = pixels.data() + slice * SOURCE_SLICE_PITCH + row * SOURCE_ROW_PITCH;
                const auto* actual = result + layout.Offset + (slice * desc.Height + row) * layout.Footprint.RowPitch;
                EXPECT_TRUE(std::equal(expected, expected + desc.Width, actual));
            }
        }
        const D3D12_RANGE noWrite{0, 0};
        readback->Unmap(0, &noWrite);
    }
}

/// @brief ベイク用キューの各フェンスを待ってから、4 枚の DDS を読み戻せる。
TEST_F(DX12RecordingTest, HdriBakeWritesAllOutputsAfterBothSubmissions)
{
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, WINDOW_SIZE, WINDOW_SIZE);
    ASSERT_NE(bundle.renderer, nullptr);
    auto baker = bundle.renderer->CreateIblBaker();
    ASSERT_NE(baker, nullptr);
    testkit::TempDir outputDir{"dx12-hdri-fence"};
    std::array<float, 4 * 2 * 4> pixels{};
    pixels.fill(1.0f);

    renderer::IblBakeInput input;
    input.pixels = pixels.data();
    input.equirectW = 4;
    input.equirectH = 2;
    input.envCubemapSize = 4;
    input.irradianceSize = 2;
    input.prefilteredSize = 4;
    input.prefilteredMipCount = 2;
    constexpr uint32_t BAKE_SAMPLE_COUNT = 8;
    input.sampleCount = BAKE_SAMPLE_COUNT;
    input.brdfLutSize = 4;
    const std::filesystem::path shaders = FBZZ_GRAPHICS_SHADER_ROOT;
    input.compiledShadersDir = (shaders / "compiled_dx12").generic_string() + "/";

    renderer::IblBakeOutput output;
    ASSERT_TRUE(baker->Bake(input, outputDir.Path().generic_string(), "tiny", output));
    for (const auto& file : {output.envCubemapPath, output.irradiancePath, output.prefilteredPath, output.brdfLutPath}) {
        EXPECT_TRUE(std::filesystem::is_regular_file(file)) << file;
    }
}

/// @brief Compute 投入前の拒否は描画記録とその提出を妨げない。
TEST_F(DX12RecordingTest, ComputeUnavailableKeepsGraphicsRecording)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    context.GetFrameSync().SetUseAsyncCompute(false);
    ASSERT_TRUE(context.BeginFrame());
    EXPECT_EQ(context.GetFrameSync().BeginComputeList(0), nullptr);
    EXPECT_FALSE(context.GetFrameSync().IsComputeListOpen());
    ASSERT_TRUE(context.GetFrameSync().IsFrameOpen());
    EXPECT_GT(context.EndFrame(), 0u);
    EXPECT_FALSE(context.GetFrameSync().IsFrameOpen());
    ASSERT_TRUE(context.BeginFrame());
    EXPECT_GT(context.EndFrame(), 0u);
}

/// @brief 未終了の Compute を含むフレームを中断した後は、次の記録を開始できない。
TEST_F(DX12RecordingTest, AbortedComputeFrameRejectsNewRecording)
{
    renderer::DX12Context context;
    ASSERT_TRUE(context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    context.GetSwapChain().SetRenderWhenOccluded(true);
    // フレームの外ではコンピュートの記録を始められない。
    EXPECT_EQ(context.GetFrameSync().BeginComputeList(0), nullptr);
    ASSERT_TRUE(context.BeginFrame());
    if (!context.GetFrameSync().SupportsAsyncCompute()) {
        // 専用キューがない場合は描画キューでフレームを正常終了できる。
        EXPECT_GT(context.EndFrame(), 0u);
        return;
    }

    // 描画の列を割ってコンピュートの記録を始め、閉じないままフレームを終える。フレームは中断され、次の記録を始められない。
    const uint64_t graphicsDone = context.GetFrameSync().SplitGraphicsList();
    ASSERT_NE(graphicsDone, 0u);
    ASSERT_NE(context.GetFrameSync().BeginComputeList(graphicsDone), nullptr);
    EXPECT_EQ(context.EndFrame(), 0u);
    EXPECT_FALSE(context.BeginFrame());
    EXPECT_EQ(context.GetFrameSync().BeginComputeList(0), nullptr);
}

/// @brief Embedded error shaders draw without external files and respect skinning.
TEST_F(GraphicsStandaloneTest, EmbeddedErrorShadersDrawWithoutExternalFilesAndRespectSkinning)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Embedded error shaders", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 32, 32);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    struct RejectExternalShaders {
        RejectExternalShaders() {
            renderer::SetShaderPathResolver([](const std::filesystem::path&) {
                return std::filesystem::path{};
            });
        }
        ~RejectExternalShaders() { renderer::SetShaderPathResolver(nullptr); }
    } rejectExternalShaders;
    {
        renderer::ResourceManager resources(device);
        const auto output = resources.RenderTargets().Create(16, 16);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        const std::array<math::Matrix4, 3> camera{
            math::Matrix4::Identity(), math::Matrix4::Identity(), math::Matrix4::Identity()};
        const auto cameraBuffer = resources.Buffers().CreateConstant(sizeof(camera));
        const auto world = math::Matrix4::Identity();
        const auto objectBuffer = resources.Buffers().CreateConstant(sizeof(world));
        const auto paletteBuffer = resources.Buffers().CreateConstant(sizeof(math::Matrix4) * 128);
        const std::array<math::Vector3, 3> positions{{{-1, -1, 0.5f}, {-1, 3, 0.5f}, {3, -1, 0.5f}}};
        std::array<renderer::Vertex, 3> vertices{};
        std::array<renderer::SkinnedVertex, 3> skinned{};
        for (size_t i = 0; i < vertices.size(); ++i) {
            vertices[i].position = positions[i];
            skinned[i].position = positions[i];
            skinned[i].boneWeights[0] = 1;
        }
        const auto staticBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
        const auto skinnedBuffer = resources.Buffers().CreateVertex(skinned.data(), sizeof(skinned), sizeof(renderer::SkinnedVertex));
        const uint32_t indices[] = {0, 1, 2};
        const auto indexBuffer = resources.Buffers().CreateIndex(indices, 3);
        ASSERT_TRUE(output.IsValid() && state.IsValid() && cameraBuffer.IsValid() && objectBuffer.IsValid()
            && paletteBuffer.IsValid() && staticBuffer.IsValid() && skinnedBuffer.IsValid() && indexBuffer.IsValid());
        for (uint32_t variant = 0; variant < 3; ++variant) {
            SCOPED_TRACE(variant);
            const auto* material = resources.Shaders().GetErrorMaterial(variant != 0);
            ASSERT_NE(material, nullptr);
            EXPECT_FALSE(resources.Shaders().GetCapabilities(material->shader).SupportsGBuffer());
            std::array<math::Matrix4, 128> palette;
            palette.fill(math::Matrix4::Identity());
            // 変形後の全頂点を画面外へ送り、スキニングを無視した診断 shader を検出する。
            if (variant == 2) {
                palette[0].m[0][3] = 4;
            }
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetRenderTarget(output, resources);
            device.Clear({0, 0, 0, 1});
            resources.Update(cameraBuffer, camera.data(), sizeof(camera));
            resources.Update(objectBuffer, &world, sizeof(world));
            resources.Update(paletteBuffer, palette.data(), sizeof(palette));
            renderer::DrawCall draw;
            draw.vertexBuffer = variant == 0 ? staticBuffer : skinnedBuffer;
            draw.indexBuffer = indexBuffer;
            draw.indexCount = 3;
            draw.vertexCount = 3;
            draw.shader = material->shader;
            draw.pipelineState = state;
            draw.constantBuffers[0] = cameraBuffer;
            draw.constantBuffers[1] = objectBuffer;
            draw.constantBuffers[7] = paletteBuffer;
            device.Submit(draw, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(output, resources, pixels, width, height));
            ASSERT_EQ(width, 16u);
            ASSERT_EQ(height, 16u);
            const size_t center = (8u * width + 8u) * 4u;
            EXPECT_NEAR(pixels[center], variant == 2 ? 0.0f : 1.0f, 0.001f);
            EXPECT_NEAR(pixels[center + 1], 0.0f, 0.001f);
            EXPECT_NEAR(pixels[center + 2], variant == 2 ? 0.0f : 1.0f, 0.001f);
        }
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief GPU profiler keeps physical submission and view plan provenance.
TEST_F(GraphicsStandaloneTest, GpuProfilerKeepsPhysicalSubmissionAndViewPlanProvenance)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"GPU profiler provenance", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 32, 32);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto output = resources.RenderTargets().Create(16, 16);
        ASSERT_TRUE(output.IsValid());
        renderer::Camera camera;
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, output, ~0u}};
        renderer::RenderPassOutputs outputs;
        renderer::RenderPipeline first, second;
        renderer::RenderPassCapture capture;
        renderer::ResolvedRenderPlan plan;
        plan.failureReason = renderer::RenderPlanReason::NONE;
        uint64_t previousPhysicalSerial = 0;
        uint64_t firstGeneration = 0;
        for (uint32_t frame = 0; frame < 4; ++frame) {
            SCOPED_TRACE(frame);
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            first.BeginBuild();
            second.BeginBuild();
            for (auto* pipeline : {&first, &second}) {
                pipeline->AddRawPass("SameName", {}, [&] {
                    device.SetRenderTarget(output, resources);
                    device.Clear({0.2f, 0.3f, 0.4f, 1.0f});
                }, false);
                pipeline->SetGpuProfilerHooks(
                    [&](std::string_view name) { device.GpuProfBeginPass(name.data()); },
                    [&](std::string_view name) { device.GpuProfEndPass(name.data()); });
            }
            if (frame >= 3) {
                first.AddRawPass("Extra", {}, [] {}, false);
            }
            if (frame >= 2)
                plan.reflection.fallbackReason = renderer::RenderPlanReason::RAY_COVERAGE_INCOMPLETE;
            renderer::GpuProfilerViewMetadata view;
            view.applicationFrameSerial = resources.Lifetime().FrameStamp();
            view.sceneGeneration = 3;
            view.resourceEpoch = resources.Lifetime().CurrentEpoch().GetGeneration();
            view.outputId = output.id;
            view.outputGeneration = output.gen;
            view.width = 16;
            view.height = 16;
            view.viewId = 1;
            const renderer::GpuViewRecording firstRecording{device, view, plan};
            ASSERT_TRUE(first.Execute(context, outputs, &capture, &firstRecording));
            const auto firstSource = first.LastGpuProfilerView();
            if (frame == 0) {
                firstGeneration = firstSource.planGeneration;
            }
            if (frame == 1) {
                EXPECT_EQ(firstSource.planGeneration, firstGeneration);
            }
            if (frame == 2) {
                EXPECT_GT(firstSource.planGeneration, firstGeneration);
            }
            if (frame == 3) {
                EXPECT_GT(firstSource.planGeneration, firstGeneration + 1);
            }
            // 従来のビュー呼び出しや2つ目のビューが、記録中のクエリ範囲をリセットまたは公開しないことを確認する。
            device.GpuProfEndFrame();
            device.GpuProfCollect();
            device.GpuProfBeginFrame();
            for (const auto& pass : device.GpuProfGetSnapshot().passes)
                EXPECT_LT(pass.metadata.applicationFrameSerial, resources.Lifetime().FrameStamp());
            view.viewId = 2;
            const renderer::GpuViewRecording secondRecording{device, view, plan};
            ASSERT_TRUE(second.Execute(context, outputs, nullptr, &secondRecording));
            const auto secondSource = second.LastGpuProfilerView();
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            // 読み戻しで送信を完了させて結果を照合する。計時値と性能のしきい値は検証対象から外す。
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(output, resources, pixels, width, height));
            device.GpuProfCollect();
            const auto& snapshot = device.GpuProfGetSnapshot();
            ASSERT_TRUE(snapshot.supported && snapshot.available && snapshot.complete);
            ASSERT_GT(snapshot.physicalFrameSerial, previousPhysicalSerial);
            previousPhysicalSerial = snapshot.physicalFrameSerial;
            ASSERT_EQ(snapshot.passes.size(), frame >= 3 ? 3u : 2u);
            EXPECT_EQ(snapshot.passes.front().metadata, firstSource);
            EXPECT_EQ(snapshot.passes.back().metadata, secondSource);
            EXPECT_EQ(snapshot.passes.front().name, "SameName");
            EXPECT_EQ(snapshot.passes.back().name, "SameName");
            for (const auto& pass : snapshot.passes) {
                EXPECT_TRUE(pass.available);
                EXPECT_EQ(pass.physicalFrameSerial, snapshot.physicalFrameSerial);
                EXPECT_EQ(pass.deviceEpoch, snapshot.deviceEpoch);
            }
            // 時間の長さは検証せず、描画リストごとの計測が揃って合計を出せたことだけを確かめる。
            EXPECT_TRUE(snapshot.totalGpuTimeAvailable);
            EXPECT_FALSE(snapshot.preparationGpuTimeAvailable);
            EXPECT_FALSE(snapshot.perQueueGpuTimeAvailable);
            EXPECT_EQ(device.GpuProfGetResults().size(), snapshot.passes.size());
        }
        first.BeginBuild();
        // A と B を互いに読み書きし合う 2 つのパスで、計画が循環を検出して失敗することを確かめる。
        static constexpr renderer::GraphTargetId CYCLE_A{"A"};
        static constexpr renderer::GraphTargetId CYCLE_B{"B"};
        first.AddRawPass("CycleA", [](renderer::PassBuilder& builder) { builder.Read(CYCLE_B).Write(CYCLE_A); }, [] {}, false);
        first.AddRawPass("CycleB", [](renderer::PassBuilder& builder) { builder.Read(CYCLE_A).Write(CYCLE_B); }, [] {}, false);
        renderer::GpuProfilerViewMetadata failedView;
        failedView.width = failedView.height = 16;
        const renderer::GpuViewRecording failedRecording{device, failedView, plan};
        EXPECT_FALSE(first.Execute(context, outputs, &capture, &failedRecording));
        EXPECT_EQ(first.LastGpuProfilerView().planGeneration, 0u);
        EXPECT_TRUE(capture.Passes().empty());
        resources.Release(output);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief Cube faces keep depth across rebinds and clear each selected mip.
TEST_F(GraphicsStandaloneTest, CubeFacesKeepDepthAcrossRebindsAndClearEachSelectedMip)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct DiagnosticSink : core::ILogSink {
        uint32_t failures = 0;
        DiagnosticSink() { core::Logger::AddSink(this); }
        ~DiagnosticSink() { core::Logger::RemoveSink(this); }
        void OnLog(const core::LogEntry& entry) override {
            if (entry.message.find("  [WARNING] (id=") == std::string::npos
                && entry.message.find("  [ERROR] (id=") == std::string::npos
                && entry.message.find("  [CORRUPTION] (id=") == std::string::npos) return;
            // 通常の読み戻し先にはクリア最適化用メタデータがないため、ID 820 の警告は描画結果の正否に影響しない。
            if (entry.message.find("  [WARNING] (id=820) ID3D12CommandList::ClearRenderTargetView: The application did not pass any clear value")
                != std::string::npos) return;
            ++failures;
            std::fprintf(stderr, "%s\n", entry.message.c_str());
            std::fflush(stderr);
        }
    } diagnostics;
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Cube depth regression", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 32, 32);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto cube = resources.RenderTargets().CreateCubemap(16, 2);
        const auto cubeTexture = resources.RenderTargets().GetCubemapTexture(cube);
        const auto output = resources.RenderTargets().Create(16, 16);
        const std::filesystem::path shaderRoot = FBZZ_GRAPHICS_SHADER_ROOT;
        const auto shader = resources.Shaders().Load(
            (shaderRoot / "../../Projects/Tests/Graphics/Shaders/CubeDepth.hlsl").generic_string());
        const uint32_t indices[] = {0, 1, 2};
        const auto indexBuffer = resources.Buffers().CreateIndex(indices, 3);
        const auto constants = resources.Buffers().CreateConstant(sizeof(math::Vector4) * 2);
        const auto depthOn = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        const auto depthOff = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(cube.IsValid() && cubeTexture.IsValid() && output.IsValid() && shader.IsValid()
            && indexBuffer.IsValid() && constants.IsValid() && depthOn.IsValid() && depthOff.IsValid());
        renderer::DrawCall draw;
        draw.shader = shader;
        draw.indexBuffer = indexBuffer;
        draw.indexCount = 3;
        draw.constantBuffers[0] = constants;
        const auto submitColor = [&](const math::Vector3& color, float depth) {
            const std::array<math::Vector4, 2> data{{{color.x, color.y, color.z, depth}, {}}};
            resources.Update(constants, data.data(), sizeof(data));
            device.Submit(draw, resources);
        };
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        draw.pipelineState = depthOn;
        for (uint32_t mip = 0; mip < 2; ++mip) {
            for (uint32_t face = 0; face < 6; ++face) {
                device.SetRenderTargetFace(cube, face, mip, resources);
                device.Clear({});
                // 各面の深度を順に増やし、共有深度をクリアし忘れると次の面のジオメトリが棄却されるようにする。
                const float nearDepth = 0.1f + 0.1f * static_cast<float>(face);
                const float farDepth = nearDepth + 0.05f;
                submitColor({1, 0, 0}, nearDepth);
                if (face == 0 && mip == 0) {
                    // 空の非同期コンピュートの区間を描画グラフと同じ受け渡し (QUEUE_BEGIN・QUEUE_END) で開閉し、描画の列を割る。
                    renderer::GraphBarrierCommand begin;
                    begin.kind = renderer::GraphBarrierKind::QUEUE_BEGIN;
                    begin.queue = renderer::GraphQueue::ASYNC_COMPUTE;
                    renderer::GraphBarrierCommand end = begin;
                    end.kind = renderer::GraphBarrierKind::QUEUE_END;
                    const std::array<renderer::GraphBarrierCommand, 2> emptyRun{begin, end};
                    device.SubmitGraphBarriers(emptyRun, resources);
                }
                // プレビューから戻った場合やコマンドリストを分割した場合も、それまでの深度を保持する。
                device.SetRenderTarget(output, resources);
                device.SetRenderTargetFace(cube, face, mip, resources);
                submitColor({0, 1, 0}, farDepth);
                if ((face & 1u) != 0) {
                    device.ClearDepth();
                    submitColor({0, 0, 1}, farDepth);
                }
                if (face == 5) {
                    draw.pipelineState = depthOff;
                    submitColor({1, 1, 0}, 0.95f);
                    draw.pipelineState = depthOn;
                    submitColor({1, 1, 1}, 0.9f);
                }
            }
        }
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        const std::array<math::Vector3, 6> directions{{
            {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
        draw.pipelineState = depthOff;
        draw.textures[0] = cubeTexture;
        for (uint32_t mip = 0; mip < 2; ++mip) {
            for (uint32_t face = 0; face < 6; ++face) {
                SCOPED_TRACE("face=" + std::to_string(face) + " mip=" + std::to_string(mip));
                const auto& direction = directions[face];
                const std::array<math::Vector4, 2> data{{{},
                    {direction.x, direction.y, direction.z, static_cast<float>(mip)}}};
                resources.Lifetime().AdvanceFrame();
                device.BeginFrame();
                device.SetRenderTarget(output, resources);
                device.Clear({});
                resources.Update(constants, data.data(), sizeof(data));
                device.Submit(draw, resources);
                device.SetRenderTarget({}, resources);
                device.EndFrame();
                std::vector<float> pixels;
                uint32_t width = 0, height = 0;
                ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(output, resources, pixels, width, height));
                ASSERT_EQ(pixels.size(), static_cast<size_t>(width) * height * 4);
                ASSERT_GT(pixels.size(), 0u);
                const size_t center = (static_cast<size_t>(height / 2) * width + width / 2) * 4;
                const math::Vector3 expected = face == 5 ? math::Vector3{1, 1, 0}
                    : (face & 1u) ? math::Vector3{0, 0, 1} : math::Vector3{1, 0, 0};
                EXPECT_NEAR(pixels[center], expected.x, 0.001f);
                EXPECT_NEAR(pixels[center + 1], expected.y, 0.001f);
                EXPECT_NEAR(pixels[center + 2], expected.z, 0.001f);
            }
        }
    }
    bundle.imguiRenderer.reset();
    device.Shutdown();
    EXPECT_EQ(diagnostics.failures, 0u);
}

/// @brief シーンを用意せず、Graphics に提出した描画命令から期待する画素を読み戻せることを検証する。
TEST_F(GraphicsStandaloneTest, DrawsAndReadsBackWithoutEngine)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct DiagnosticSink : core::ILogSink {
        DiagnosticSink() { core::Logger::AddSink(this); }
        ~DiagnosticSink() { core::Logger::RemoveSink(this); }
        void OnLog(const core::LogEntry& entry) override {
            std::fprintf(stderr, "%s\n", entry.message.c_str());
            std::fflush(stderr);
        }
    } diagnostics;
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Graphics standalone test", WS_POPUP,
                                      0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    // 非表示ウィンドウでも DXGI が遮蔽を検出した後に複数フレームを記録する。
    device.SetRenderWhenOccluded(true);
    const auto capabilities = device.GetCapabilities();
    EXPECT_TRUE(capabilities.bindless);
    {
        renderer::ResourceManager resources(device);
        // 頂点シェーダーが SV_VertexID から三角形の位置を作るので、メッシュや頂点バッファの準備は不要。
        const auto shader = resources.Shaders().Load(FBZZ_GRAPHICS_SMOKE_SHADER);
        const auto target = resources.RenderTargets().Create(64, 64);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        EXPECT_TRUE(shader.IsValid());
        EXPECT_TRUE(target.IsValid());
        if (shader.IsValid() && target.IsValid() && state.IsValid()) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetRenderTarget(target, resources);
            // 三角形が覆わない画素を黒で初期化し、描画後に背景が残っているかも調べる。
            device.Clear({0, 0, 0, 1});
            renderer::DrawCall draw;
            draw.shader = shader;
            draw.pipelineState = state;
            draw.vertexCount = 3;
            device.Submit(draw, resources);
            FBZZ_LOG_INFO("GraphicsStandalone: draw submitted");
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            FBZZ_LOG_INFO("GraphicsStandalone: frame ended");
            // 提出した描画の結果を、行優先の線形 RGBA として CPU へ読み戻す。
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            const bool captured = device.CaptureRenderTargetToLinearRGBA(target, resources, pixels, width, height);
            EXPECT_TRUE(captured);
            if (captured && width == 64 && height == 64 && pixels.size() == 64 * 64 * 4) {
                // 中央は三角形の内側、左上は背景。各画素は RGBA の4成分なので添字を4倍する。
                EXPECT_GT(pixels[(32 * 64 + 32) * 4], 0.9f);
                EXPECT_LT(pixels[(32 * 64 + 32) * 4 + 1], 0.1f);
                EXPECT_LT(pixels[0], 0.1f);
            } else {
                ADD_FAILURE() << "Unexpected readback dimensions: " << width << "x" << height;
            }
        }
        const auto outputA = resources.RenderTargets().Create(320, 180);
        const auto outputB = resources.RenderTargets().Create(640, 360);
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        auto& viewA = rendering.View(1);
        auto& viewB = rendering.View(2);
        renderer::RenderSettings settings;
        settings.display.renderScale = 1.0f;
        ASSERT_TRUE(rendering.PrepareView(viewA, device, outputA, settings));
        ASSERT_TRUE(rendering.PrepareView(viewB, device, outputB, settings));
        ASSERT_NE(resources.Get(viewA.gbuffer), nullptr);
        EXPECT_EQ(resources.Get(viewA.gbuffer)->GetColorCount(), renderer::GBUFFER_COLOR_COUNT);
        EXPECT_TRUE(resources.RenderTargets().GetColorTexture(viewA.gbuffer, 2).IsValid());
        EXPECT_NE(viewA.gbuffer, viewB.gbuffer);
        EXPECT_NE(viewA.exposureResult, viewB.exposureResult);
        EXPECT_NE(viewA.advancedGraphicsCB, viewB.advancedGraphicsCB);
        EXPECT_EQ(rendering.FindView(99), nullptr);
        // 構成の準備に必要な実 GPU 資源。ここではパス登録を検証し、シーンの描画は実行しない。
        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
        shared.frameCB = resources.Buffers().CreateConstant(256);
        shared.objectCB = resources.Buffers().CreateConstant(256);
        shared.lightCB = resources.Buffers().CreateConstant(256);
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(256);
        shared.defaultPSO = state;
        shared.postprocPSO = state;
        postProcessRes.compositeShader = shader;
        const auto planA = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared});
        ASSERT_TRUE(planA.IsValid());
        EXPECT_EQ(planA.requestedMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(planA.effectiveMode, renderer::RenderMode::RASTER);
        const auto planB = renderer::PrepareViewRenderPlan(resources, device, settings, viewB, {shared});
        ASSERT_TRUE(planB.IsValid());
        EXPECT_EQ(planB.requestedMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(viewA.renderPlan.requestedMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(settings.modeRequest.mode, renderer::RenderMode::RASTER);
        const auto oldGbufferA = viewA.gbuffer;
        const auto gbufferB = viewB.gbuffer;
        const auto exposureA = viewA.exposureResult;
        const auto cbA = viewA.advancedGraphicsCB;
        viewA.taa.valid = true;
        viewA.taaFrameIndex = 5;
        viewA.exposureAdapted = true;
        viewA.prevViewProjection.m[0][0] = 2.0f;
        auto resizeSettings = settings;
        resizeSettings.autoExposure.enabled = true;
        ASSERT_TRUE(rendering.PrepareView(viewA, device, outputB, resizeSettings));
        EXPECT_FALSE(viewA.renderPlan.IsValid());
        EXPECT_EQ(viewB.renderPlan.requestedMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(resources.Get(oldGbufferA), nullptr);
        EXPECT_NE(viewA.gbuffer, oldGbufferA);
        EXPECT_EQ(viewB.gbuffer, gbufferB);
        EXPECT_EQ(viewA.exposureResult, exposureA);
        EXPECT_EQ(viewA.advancedGraphicsCB, cbA);
        EXPECT_TRUE(viewA.exposureAdapted);
        EXPECT_EQ(viewA.taaFrameIndex, 5u);
        EXPECT_FALSE(viewA.taa.valid);
        EXPECT_FLOAT_EQ(viewA.prevViewProjection.m[0][0], 2.0f);

        // ホスト拡張の挿入順と露出・ポスト処理の順序は移設で変えない。
        renderer::Camera camera;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, outputB, ~0u}};
        renderer::RenderPassOutputs outputs;
        context.width = viewA.width;
        context.height = viewA.height;
        context.outputWidth = viewA.nativeWidth;
        context.outputHeight = viewA.nativeHeight;
        context.chainOutputRT = outputB;
        {
            const math::Vector3 vertices[] = {{-1, -1, 3}, {0, 1, 3}, {1, -1, 3}};
            const math::Vector4 table[] = {{1, 2, 3, 4}};
            const auto vertexBuffer = resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(math::Vector3));
            const auto gpuTable = resources.Buffers().CreateStructured(table, 1, sizeof(math::Vector4));
            ASSERT_TRUE(vertexBuffer.IsValid() && gpuTable.IsValid());
            renderer::RenderPipeline typedPipeline;
            renderer::RenderGraphResourceDesc bufferDescription;
            bufferDescription.byteSize = sizeof(vertices);
            bufferDescription.stride = sizeof(math::Vector3);
            bufferDescription.external = true;
            typedPipeline.DeclareBuffer(renderer::GraphBufferId{"Vertices"}, vertexBuffer, bufferDescription);
            auto tableDescription = bufferDescription;
            tableDescription.byteSize = sizeof(table);
            tableDescription.stride = sizeof(math::Vector4);
            typedPipeline.DeclareStructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}, gpuTable, tableDescription);
            bool typedPassRan = false;
            typedPipeline.AddRawPass("InspectTypedResources", [](renderer::PassBuilder& builder) {
                builder.Read(renderer::GraphBufferId{"Vertices"}, renderer::PassBuilder::Purpose::BUILD_INPUT)
                    .Read(renderer::GraphStructuredBufferId{"GpuTable"}, renderer::PassBuilder::Purpose::SHADER_READ);
            }, [&](renderer::PassResources& passResources) {
                typedPassRan = true;
                EXPECT_EQ(passResources.Buffer(renderer::GraphBufferId{"Vertices"}), vertexBuffer);
                EXPECT_EQ(passResources.StructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}), gpuTable);
            }, false);

            // このパスは GPU work を記録せず buffer と structured buffer の登録経路を確認する。
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            const bool typedPassSucceeded = typedPipeline.Execute(context, outputs);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            EXPECT_TRUE(typedPassSucceeded && typedPassRan);
            EXPECT_EQ(context.resourceRegistry.Buffer(renderer::GraphBufferId{"Vertices"}), vertexBuffer);
            EXPECT_EQ(context.resourceRegistry.StructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}), gpuTable);
            const auto& lifetimes = typedPipeline.LastReport().lifetimes;
            const auto declaredVertices = std::find_if(lifetimes.begin(), lifetimes.end(),
                [](const renderer::RenderGraphResourceLifetime& lifetime) { return lifetime.name == "Vertices"; });
            ASSERT_NE(declaredVertices, lifetimes.end());
            EXPECT_EQ(declaredVertices->desc.byteSize, sizeof(vertices));
            EXPECT_EQ(declaredVertices->desc.stride, sizeof(math::Vector3));
            typedPipeline.ReleaseViewResources(resources);
            resources.Release(gpuTable);
            resources.Release(vertexBuffer);
        }
        std::vector<std::string> stages;
        renderer::ViewPipelineExtensions extensions;
        extensions.depthDebug = [&]() { stages.push_back("depth"); };
        extensions.overlayDebug = [&](renderer::GraphTargetId) { stages.push_back("overlay"); };
        extensions.ui = [&]() { stages.push_back("ui"); };
        const auto preparedPlan = renderer::PrepareViewRenderPlan(
            resources, device, settings, viewA, {shared});
        ASSERT_TRUE(preparedPlan.IsValid());
        renderer::BuildViewPipeline(viewA.pipeline, context, viewA, shared, {}, extensions);
        EXPECT_EQ(stages, (std::vector<std::string>{"depth", "overlay", "ui"}));
        const auto names = viewA.pipeline.RegisteredPassNames();
        const auto position = [&](const char* name) { return std::find(names.begin(), names.end(), name); };
        const char* transparent = preparedPlan.rasterPlan.UsesDeferredLighting() ? "DeferredForwardTransparent" : "ForwardTransparent";
        EXPECT_NE(position(transparent), names.end());
        EXPECT_NE(position("WaterForward"), names.end());
        EXPECT_LT(position(transparent), position("WaterForward"));
        EXPECT_LT(position("WaterForward"), position("Composite"));
        EXPECT_LT(position("AutoExposure"), position("Bloom"));
        EXPECT_LT(position("Bloom"), position("Composite"));
        viewA.pipeline.BeginBuild();

        // 倍率を下げたとき、拡大元や filter が欠けた経路を有効な復帰先とみなさない。
        settings.display.renderScale = 0.5f;
        const auto scaledOutput = resources.RenderTargets().Create(1280, 720);
        ASSERT_TRUE(rendering.PrepareView(viewA, device, scaledOutput, settings));
        EXPECT_TRUE(viewA.needsUpscale);
        EXPECT_EQ(viewA.nativeWidth, 1280u);
        EXPECT_EQ(viewA.width, 640u);
        auto scalePlan = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared});
        EXPECT_FALSE(scalePlan.IsValid());
        shared.copyColorShader = shader;
        scalePlan = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared});
        EXPECT_TRUE(scalePlan.IsValid());
        resources.Release(viewA.upscaleSrc);
        scalePlan = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared});
        EXPECT_FALSE(scalePlan.IsValid());
        EXPECT_EQ(scalePlan.failureReason, renderer::RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE);
        renderer::BuildViewPipeline(viewA.pipeline, context, viewA, shared, {}, extensions);
        EXPECT_TRUE(viewA.pipeline.RegisteredPassNames().empty());
        ASSERT_TRUE(rendering.PrepareView(viewA, device, outputB, settings));
        ASSERT_TRUE(renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared}).IsValid());
        resources.Release(scaledOutput);

        const auto releasedGbuffer = viewA.gbuffer;
        resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().ReleaseView(1);
        EXPECT_EQ(resources.Get(releasedGbuffer), nullptr);
        EXPECT_EQ(resources.Get(exposureA), nullptr);
        EXPECT_EQ(resources.Get(cbA), nullptr);
        EXPECT_NE(resources.Get(gbufferB), nullptr);
        resources.Release(outputB);
        EXPECT_EQ(resources.Get(gbufferB), nullptr);
        EXPECT_FALSE(rendering.View(2).gbuffer.IsValid());

        renderer::ResourceManager otherResources(device);
        EXPECT_NE(&resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>(), &otherResources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>());
        resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).taa.valid = true;
        resources.Lifetime().Reset();
        EXPECT_FALSE(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).taa.valid);
        EXPECT_FALSE(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).gbuffer.IsValid());
    }
    bundle.imguiRenderer.reset();
    device.Shutdown();
    const auto shutdownCapabilities = device.GetCapabilities();
    EXPECT_FALSE(shutdownCapabilities.bindless);
}
}
}
