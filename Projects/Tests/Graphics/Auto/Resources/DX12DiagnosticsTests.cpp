/// @file    DX12DiagnosticsTests.cpp
/// @brief   実際のデバイスで、GPU を失ったときの記録と、検証メッセージの随時の出力を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note 実 DX12 デバイスが要るため、通常の CTest には含めない。検証メッセージのテストは、検証レイヤーを積む Development / Debug でだけ動く。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/LogSinks.hpp>
#include <Core/Util/FileIO.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "../../../../Graphics/src/RHI/Platform/DX12/DX12Context.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/DX12DeviceRemovedReport.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Pipeline/DX12Shader.hpp"
#include "../../../../Graphics/src/RHI/Platform/GpuValidation.hpp"
#include "../../../../Graphics/src/RHI/Platform/ValidationMessageFilter.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <thread>
#include <wrl/client.h>

namespace fbzz::tests {
namespace {
using Microsoft::WRL::ComPtr;

class DX12DiagnosticsTest : public testkit::Fixture {
protected:
    static constexpr uint32_t WINDOW_SIZE = 32;
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_window = CreateWindowExW(0, L"STATIC", L"Diagnostics", WS_POPUP,
            0, 0, WINDOW_SIZE, WINDOW_SIZE, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        ASSERT_TRUE(m_context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    }
    void TearDown() override
    {
        m_context.Shutdown();
        if (m_window) {
            DestroyWindow(m_window);
        }
        testkit::Fixture::TearDown();
    }

    /// @brief 本文に text を含むログの件数。
    std::size_t CountLogs(const std::string& text) const
    {
        return static_cast<std::size_t>(std::count_if(m_log.entries.begin(), m_log.entries.end(),
            [&text](const core::LogEntry& entry) { return entry.message.find(text) != std::string::npos; }));
    }

    /// @brief 失敗したときに見せる、エラーログの全文。
    std::string ErrorLogs() const
    {
        std::string text;
        for (const auto& entry : m_log.entries) {
            if (entry.level == core::LogLevel::LOG_ERROR) {
                text += entry.message + '\n';
            }
        }
        return text;
    }

    /// @brief 指定した回数だけ計算を繰り返すパスの部品。
    struct SpinPass {
        ComPtr<ID3D12RootSignature> signature; ///< 書き込み先と回数を受け取る。
        ComPtr<ID3D12PipelineState> pipeline; ///< 計算のシェーダー。
        ComPtr<ID3D12Resource> output; ///< 計算の結果。書き込みが無いと計算ごと省かれる。
    };

    /// @brief SpinPass を作る。
    void CreateSpinPass(SpinPass& pass)
    {
        // 前の回の結果に依存する計算にして、コンパイラーが繰り返しを省けないようにする。
        const testkit::TempDir directory{"spin-pass"};
        const auto file = directory.File("Spin.cs.hlsl");
        ASSERT_TRUE(util::file_io::WriteText(file.generic_string(),
            "RWByteAddressBuffer Output : register(u0);\n"
            "cbuffer Limits : register(b0) { uint Iterations; };\n"
            "[numthreads(64, 1, 1)]\n"
            "void CSMain(uint3 id : SV_DispatchThreadID)\n"
            "{\n"
            "    uint value = id.x + 1u;\n"
            "    [loop] for (uint step = 0u; step < Iterations; ++step) {\n"
            "        value ^= value << 13u; value ^= value >> 17u; value ^= value << 5u;\n"
            "    }\n"
            "    Output.Store((id.x % 1024u) * 4u, value);\n"
            "}\n"));
        renderer::DX12Shader shader;
        ASSERT_TRUE(shader.Init(file.generic_string()));

        // 書き込み先のバッファと回数だけを受け取るパイプラインを作る。
        ID3D12Device* const device = m_context.GetDevice();
        D3D12_ROOT_PARAMETER parameters[2]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].Constants.Num32BitValues = 1;
        D3D12_ROOT_SIGNATURE_DESC signatureDesc{};
        signatureDesc.NumParameters = 2;
        signatureDesc.pParameters = parameters;
        ComPtr<ID3DBlob> blob;
        ASSERT_TRUE(SUCCEEDED(D3D12SerializeRootSignature(&signatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)));
        ASSERT_TRUE(SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&pass.signature))));
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineDesc{};
        pipelineDesc.pRootSignature = pass.signature.Get();
        pipelineDesc.CS = shader.GetComputeBytecode();
        ASSERT_TRUE(SUCCEEDED(device->CreateComputePipelineState(&pipelineDesc, IID_PPV_ARGS(&pass.pipeline))));

        // 計算の結果を書くバッファを作る。
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = 4096;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ASSERT_TRUE(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&pass.output))));
    }

    /// @brief すぐ終わる HealthyPass と、計算を繰り返すパスを 1 フレームとして提出する。
    /// @param[in] pass CreateSpinPass で作った部品。
    /// @param[in] name 計算を繰り返すパスの名前。
    /// @param[in] iterations 1 回のディスパッチで繰り返す回数。
    /// @param[in] dispatches ディスパッチの数。前の回の終わりを待って、1 つずつ順に動く。
    void SubmitSpinPass(const SpinPass& pass, const char* name, uint32_t iterations, uint32_t dispatches = 1)
    {
        auto& sync = m_context.GetFrameSync();
        ASSERT_TRUE(m_context.BeginFrame());
        auto* const commands = sync.GetCommandList();
        sync.EndPixEvent(commands, sync.BeginPixEvent(commands, "HealthyPass"));
        const auto token = sync.BeginPixEvent(commands, name);
        commands->SetComputeRootSignature(pass.signature.Get());
        commands->SetPipelineState(pass.pipeline.Get());
        commands->SetComputeRootUnorderedAccessView(0, pass.output->GetGPUVirtualAddress());
        commands->SetComputeRoot32BitConstant(1, iterations, 0);
        for (uint32_t index = 0; index < dispatches; ++index) {
            commands->Dispatch(64, 1, 1);
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = pass.output.Get();
            commands->ResourceBarrier(1, &barrier);
        }
        sync.EndPixEvent(commands, token);
        ASSERT_NE(m_context.EndFrame(), 0u);
    }

    /// @brief パスの目印から分かる、今の進み具合。
    std::string PassProgress()
    {
        std::string text;
        for (const auto& line : renderer::dred::DescribeSources(m_context.GetDevice())) {
            text += line + '\n';
        }
        return text;
    }

    testkit::RecordingLogSink m_log; ///< 出たログ。受け口より長く生かす。
    testkit::ScopedLogSink m_sink{&m_log}; ///< m_log を Logger へ登録している間だけ生きる。
    HWND m_window = nullptr; ///< スワップチェーンを作るウィンドウ。
    renderer::DX12Context m_context; ///< 試験対象のデバイスとキュー。
};
} // namespace

/// @brief デバイスを失うと、理由と GPU の名前がログに残る。詳しい記録は、何か所で気付いても 1 回だけ出る。
/// @note 公式の試験用の呼び出しで失わせる。止まったパスの名前は RunningPassIsNamedWhenTheDeviceIsLost で確かめる。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device5-removedevice ID3D12Device5::RemoveDevice
TEST_F(DX12DiagnosticsTest, LostDeviceIsReportedOnce)
{
    ComPtr<ID3D12Device5> device;
    ASSERT_TRUE(SUCCEEDED(m_context.GetDevice()->QueryInterface(IID_PPV_ARGS(&device))));
    EXPECT_FALSE(renderer::dred::ReportIfDeviceRemoved(device.Get(), "a healthy device"));

    device->RemoveDevice();
    EXPECT_FALSE(m_context.GetFrameSync().TryFlush());

    EXPECT_EQ(CountLogs("the GPU device was lost"), 1u) << ErrorLogs();
    EXPECT_EQ(CountLogs("DXGI_ERROR_DEVICE_REMOVED"), 1u) << ErrorLogs();
    EXPECT_EQ(CountLogs("  GPU: "), 1u) << ErrorLogs();

    EXPECT_TRUE(renderer::dred::ReportIfDeviceRemoved(device.Get(), "a second check"));
    EXPECT_EQ(CountLogs("the GPU device was lost"), 1u) << "同じデバイスの記録を 2 回出している";
}

/// @brief D3D12 が進み具合を残さない失い方でも、GPU が計算していたパスの名前がログに残る。
/// @note 短い計算を何回も並べ、その途中でデバイスを失わせる。全部でも約 0.25 秒で、Windows の応答の期限 (2 秒) に届かないので、GPU は固まらない。
/// @note 1 回の長い計算では試せない。RemoveDevice が計算の終わりまで待つので、パスが終わったことになる (RTX 4070 で確認)。
TEST_F(DX12DiagnosticsTest, RunningPassIsNamedWhenTheDeviceIsLost)
{
    SpinPass spin;
    ASSERT_NO_FATAL_FAILURE(CreateSpinPass(spin));

    // GPU の速さは機械ごとに違う。1 回ぶんの時間を測り、遅い GPU では繰り返しを減らして、全体の長さをそろえる。
    constexpr uint32_t SAMPLE_ITERATIONS = 500'000;
    constexpr uint32_t DISPATCHES = 40;
    constexpr double DISPATCH_MILLISECONDS = 6.0;
    const auto sampleStart = std::chrono::steady_clock::now();
    ASSERT_NO_FATAL_FAILURE(SubmitSpinPass(spin, "SamplePass", SAMPLE_ITERATIONS));
    ASSERT_TRUE(m_context.GetFrameSync().TryFlush());
    const double sampleMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sampleStart).count();
    const auto iterations = static_cast<uint32_t>(SAMPLE_ITERATIONS * (std::min)(DISPATCH_MILLISECONDS / sampleMilliseconds, 1.0));

    // GPU が計算を始めるのを待ってから失わせる。ほかのアプリが GPU を使っていると、始まりが遅れる。
    ASSERT_NO_FATAL_FAILURE(SubmitSpinPass(spin, "RunningPass", iterations, DISPATCHES));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (PassProgress().find("stopped inside: RunningPass") == std::string::npos && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_NE(PassProgress().find("stopped inside: RunningPass"), std::string::npos) << "計算が始まっていない\n" << PassProgress();
    ComPtr<ID3D12Device5> device;
    ASSERT_TRUE(SUCCEEDED(m_context.GetDevice()->QueryInterface(IID_PPV_ARGS(&device))));
    device->RemoveDevice();
    EXPECT_FALSE(m_context.GetFrameSync().TryFlush());

    EXPECT_EQ(CountLogs("\"Graphics Queue\" stopped inside: RunningPass"), 1u) << ErrorLogs();
    EXPECT_EQ(CountLogs("last finished: HealthyPass"), 1u) << ErrorLogs();
}

/// @brief 描画リストを途中で割っても、コンピュートキューへ仕事を分けても、終わったパスは終わったと分かる。
TEST_F(DX12DiagnosticsTest, PassMarkersFollowBothQueues)
{
    auto& sync = m_context.GetFrameSync();
    ASSERT_TRUE(m_context.BeginFrame());
    auto* const graphics = sync.GetCommandList();
    const auto outer = sync.BeginPixEvent(graphics, "SplitPass");
    const uint64_t submitted = sync.SplitGraphicsList();
    ASSERT_NE(submitted, 0u);
    auto* const compute = sync.BeginComputeList(submitted);
    if (compute != nullptr) {
        sync.EndPixEvent(compute, sync.BeginPixEvent(compute, "ComputePass"));
        sync.EndComputeList();
    }
    sync.EndPixEvent(graphics, outer);
    ASSERT_NE(m_context.EndFrame(), 0u);
    ASSERT_TRUE(sync.TryFlush());

    const std::string progress = PassProgress();
    EXPECT_NE(progress.find("\"Graphics Queue\" finished every pass it had started\n    last finished: SplitPass\n"), std::string::npos) << progress;
    if (compute != nullptr) {
        EXPECT_NE(progress.find("\"Async Compute Queue\" finished every pass it had started\n    last finished: ComputePass\n"), std::string::npos) << progress;
    }
}

/// @brief 目印は環境変数で止められる。止めても描画はできる。
TEST_F(DX12DiagnosticsTest, PassMarkersCanBeTurnedOff)
{
    m_context.Shutdown();
    ASSERT_TRUE(SetEnvironmentVariableW(L"FBZZ_PASS_MARKERS", L"0"));
    const bool initialized = m_context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE);
    SetEnvironmentVariableW(L"FBZZ_PASS_MARKERS", nullptr);
    ASSERT_TRUE(initialized);

    auto& sync = m_context.GetFrameSync();
    ASSERT_TRUE(m_context.BeginFrame());
    sync.EndPixEvent(sync.GetCommandList(), sync.BeginPixEvent(sync.GetCommandList(), "UnmarkedPass"));
    ASSERT_NE(m_context.EndFrame(), 0u);
    ASSERT_TRUE(sync.TryFlush());
    EXPECT_EQ(PassProgress(), "");
}

/// @brief 終わらないパスで GPU が応答しなくなると、そのパスとキューの名前がログに残る。
/// @note 本物の GPU を固めるので、画面が数秒から 20 秒ほど止まり、ほかのアプリが落ちることもある。FBZZ_TEST_ALLOW_GPU_HANG=1 を渡したときだけ動く。
/// @note 2026-12-30 の開発機 (RTX 4070 / ドライバー 610.88) では、理由が DEVICE_RESET になり、D3D12 の記録は空だった。確かめるのは自前の目印だけにする。
/// @note 固めずに同じ行を確かめる試験は RunningPassIsNamedWhenTheDeviceIsLost。
/// @see https://learn.microsoft.com/en-us/windows-hardware/drivers/display/timeout-detection-and-recovery Timeout detection and recovery (TDR)
TEST_F(DX12DiagnosticsTest, HungPassIsNamedInTheReport)
{
    wchar_t allowed[2]{};
    if (GetEnvironmentVariableW(L"FBZZ_TEST_ALLOW_GPU_HANG", allowed, 2) != 1 || allowed[0] != L'1') {
        GTEST_SKIP() << "GPU を固めるため、FBZZ_TEST_ALLOW_GPU_HANG=1 を渡したときだけ動く";
    }
    SpinPass spin;
    ASSERT_NO_FATAL_FAILURE(CreateSpinPass(spin));

    // Windows の応答の期限 (2 秒) を大きく超える計算をする。回数に限りがあるので、期限が働かなくてもいつかは終わる。
    constexpr uint32_t ENDLESS_ITERATIONS = 0xFFFFFFF0u;
    ASSERT_NO_FATAL_FAILURE(SubmitSpinPass(spin, "HungPass", ENDLESS_ITERATIONS));
    EXPECT_FALSE(m_context.GetFrameSync().TryFlush());

    // 応答の期限を超えたときの理由は、HUNG と RESET のどちらにもなる。
    EXPECT_EQ(CountLogs("DXGI_ERROR_DEVICE_HUNG") + CountLogs("DXGI_ERROR_DEVICE_RESET"), 1u) << ErrorLogs();
    EXPECT_EQ(CountLogs("\"Graphics Queue\" stopped inside: HungPass"), 1u) << ErrorLogs();
    EXPECT_EQ(CountLogs("last finished: HealthyPass"), 1u) << ErrorLogs();
}

/// @brief 誤った呼び出しは、終了を待たずその場でログに出る。繰り返しは間引かれ、保管庫が満杯になった後の別の誤りも出る。
TEST_F(DX12DiagnosticsTest, ValidationMessagesAppearImmediately)
{
    if (!renderer::gpuvalidation::IsActive()) {
        GTEST_SKIP() << "検証レイヤーが有効でない (Development では FBZZ_GPU_VALIDATION=1 が要る)";
    }
    // 大きさ 0 のバッファは作れない。呼び出しが失敗し、検証レイヤーがエラーを 1 件出す。
    const auto createEmptyBuffer = [this] {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> resource;
        return m_context.GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource));
    };
    ASSERT_EQ(CountLogs("  [ERROR] (id="), 0u) << "試験の前に、別の誤りが出ている";

    ASSERT_TRUE(FAILED(createEmptyBuffer()));
    EXPECT_EQ(CountLogs("  [ERROR] (id="), 1u) << "起きた瞬間に出ていない";

    // 保管庫の上限を超えるまで繰り返す。
    for (std::uint64_t index = 0; index < renderer::gpuvalidation::kMaxStoredMessages + 16; ++index) {
        (void)createEmptyBuffer();
    }
    EXPECT_EQ(CountLogs("  [ERROR] (id="), renderer::ValidationMessageFilter::SAME_TEXT_LIMIT);
    EXPECT_EQ(CountLogs("are only counted"), 1u);

    // 種類の違う誤り: 描画先のディスクリプターヒープは、シェーダーから見える設定では作れない。
    D3D12_DESCRIPTOR_HEAP_DESC visibleRtvHeap{};
    visibleRtvHeap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    visibleRtvHeap.NumDescriptors = 1;
    visibleRtvHeap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    ASSERT_TRUE(FAILED(m_context.GetDevice()->CreateDescriptorHeap(&visibleRtvHeap, IID_PPV_ARGS(&heap))));
    EXPECT_EQ(CountLogs("  [ERROR] (id="), renderer::ValidationMessageFilter::SAME_TEXT_LIMIT + 1u) << "保管庫が満杯になると、届かなくなっている";

    m_context.Shutdown();
    EXPECT_EQ(CountLogs("times; 3 were written to the log"), 1u) << "間引いた件数が出ていない";
}

} // namespace fbzz::tests
