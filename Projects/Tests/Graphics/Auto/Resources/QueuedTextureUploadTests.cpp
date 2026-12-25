/// @file    QueuedTextureUploadTests.cpp
/// @brief   描画スレッドで作るテクスチャの受付・公開・取り消し・回収を、GPU なしの描画スレッドで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <semaphore>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::UploadStatus;
using TextureHandle = renderer::ResourceHandle<renderer::TextureTag>;

/// @brief 偽の描画器とテストが共有する、テクスチャの生成と破棄の記録。
struct UploadLog {
    std::mutex mutex; ///< threads を守る。
    std::vector<std::pair<char, std::thread::id>> threads; ///< 起きた順の、生成 ('c') か破棄 ('d') と、そのスレッド。
    std::atomic<UploadStatus> status{UploadStatus::COMPLETE}; ///< 描画器が答える転送の状況。
    std::atomic<bool> failCreation{false}; ///< 真なら、テクスチャの生成に失敗する。
    std::atomic<bool> supportsStaging{false}; ///< 真なら、描画器は下準備と投入を分けられる。
    std::atomic<bool> failStaging{false}; ///< 真なら、下準備に失敗する。
    std::function<void()> duringStaging; ///< 下準備の途中で呼ぶ。空なら呼ばない。預ける前に設定する。

    void Add(char kind)
    {
        std::lock_guard lock(mutex);
        threads.emplace_back(kind, std::this_thread::get_id());
    }
    /// @brief kind の回数。
    int Count(char kind)
    {
        std::lock_guard lock(mutex);
        return static_cast<int>(std::count_if(threads.begin(), threads.end(), [kind](const auto& entry) { return entry.first == kind; }));
    }
    /// @brief kind が最後に起きたスレッド。
    std::thread::id ThreadOf(char kind)
    {
        std::lock_guard lock(mutex);
        const auto last = std::find_if(threads.rbegin(), threads.rend(), [kind](const auto& entry) { return entry.first == kind; });
        return last != threads.rend() ? last->second : std::thread::id{};
    }
    /// @brief kind の回数。すべてが caller 以外のスレッドで起きたことも確かめる。
    int CountAwayFrom(char kind, std::thread::id caller)
    {
        std::lock_guard lock(mutex);
        int count = 0;
        for (const auto& [recorded, thread] : threads) {
            if (recorded == kind) {
                EXPECT_NE(thread, caller) << "描画スレッド以外で '" << kind << "' が起きた";
                ++count;
            }
        }
        return count;
    }
};

/// @brief 寸法と内容の版だけを持ち、生成と破棄を記録するテクスチャ。
class LoggedTexture final : public renderer::ITexture {
public:
    LoggedTexture(UploadLog& log, uint32_t width, uint32_t height) : m_log(log), m_width(width), m_height(height) { m_log.Add('c'); }
    ~LoggedTexture() override { m_log.Add('d'); }
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint64_t GetContentVersion() const override { return m_version; }
    void AdoptContentVersion(uint64_t previousVersion) override { m_version = previousVersion + 1; }

private:
    UploadLog& m_log; ///< 記録先。
    uint32_t m_width; ///< 横幅 [texel]。
    uint32_t m_height; ///< 縦幅 [texel]。
    uint64_t m_version = 1; ///< 内容の版。
};

/// @brief 投入を待つ実体。下準備 ('s') と、投入の後か取り消しで捨てられたこと ('x') を記録する。
class LoggedStagedTexture final : public renderer::IStagedTexture {
public:
    LoggedStagedTexture(UploadLog& log, uint32_t imageWidth, uint32_t imageHeight) : width(imageWidth), height(imageHeight), m_log(log) { m_log.Add('s'); }
    ~LoggedStagedTexture() override { m_log.Add('x'); }
    uint32_t width; ///< 横幅 [texel]。
    uint32_t height; ///< 縦幅 [texel]。

private:
    UploadLog& m_log; ///< 記録先。
};

/// @brief ミップ列からの非同期生成だけに応える描画器。
class UploadRenderer final : public renderer::IRenderer {
public:
    explicit UploadRenderer(UploadLog& log) : m_log(log) {}
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    UploadStatus GetUploadStatus(uint64_t) const override { return m_log.status.load(); }

private:
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override
    {
        return std::make_unique<LoggedTexture>(m_log, width, height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMipsAsync(
        const renderer::TextureMipData* mips, uint32_t, uint64_t& outUploadToken) override
    {
        if (m_log.failCreation) {
            return {};
        }
        outUploadToken = 7;
        m_log.Add('p');
        return std::make_unique<LoggedTexture>(m_log, mips[0].width, mips[0].height);
    }
    bool CanStageTextures() const override { return m_log.supportsStaging; }
    std::unique_ptr<renderer::IStagedTexture> StageNativeTexture(const renderer::TextureMipData* mips, uint32_t) override
    {
        if (m_log.duringStaging) {
            m_log.duringStaging();
        }
        return m_log.failStaging ? nullptr : std::make_unique<LoggedStagedTexture>(m_log, mips[0].width, mips[0].height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromStaged(renderer::IStagedTexture& staged, uint64_t& outUploadToken) override
    {
        const auto& prepared = static_cast<LoggedStagedTexture&>(staged);
        outUploadToken = 7;
        return std::make_unique<LoggedTexture>(m_log, prepared.width, prepared.height);
    }

    UploadLog& m_log; ///< 生成と破棄の記録先。
};

/// @brief 描画スレッド付きの構成を作るためだけの、何もしない ImGui の描画器。
class IdleGui final : public renderer::IImGuiRenderer {
public:
    void ImGuiInit(void*) override {}
    void ImGuiShutdown() override {}
    void ImGuiNewFrame() override {}
    void ImGuiRenderDrawData() override {}
    void ImGuiRenderPlatformWindows() override {}
    void* GetImTextureID(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&, int) override { return nullptr; }
    void* GetImTextureID(TextureHandle, renderer::ResourceManager&) override { return nullptr; }
};

/// @brief 単色のミップ 1 枚の画素を作る。
std::shared_ptr<const renderer::DecodedTextureMips> MakePixels(uint32_t size, uint32_t sourceSize)
{
    auto pixels = std::make_shared<renderer::DecodedTextureMips>();
    pixels->mips.push_back({size, size, std::vector<uint8_t>(static_cast<size_t>(size) * size * 4, 255)});
    pixels->sourceWidth = sourceSize;
    pixels->sourceHeight = sourceSize;
    return pixels;
}

class QueuedTextureUploadTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_bundle = renderer::EnableRenderThread({std::make_unique<UploadRenderer>(m_log), std::make_unique<IdleGui>()});
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
    }
    void TearDown() override
    {
        m_bundle.renderer->WaitForCpuFrame();
        m_bundle.renderer->CancelCpuFrame();
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        m_bundle.renderer.reset();
        testkit::Fixture::TearDown();
    }
    renderer::TextureStore& Textures() { return m_resources->Textures(); }

    /// @brief 描画スレッドを塞いだまま operation を呼び、operation が描画スレッドの完了を待ったかを返す。
    /// @note 塞いだ命令は 2 秒で諦める。待つ実装でもテストは止まらず、待ったことが分かる。
    template<typename Operation>
    bool WaitsForTheWorker(Operation operation)
    {
        std::binary_semaphore entered{0};
        std::binary_semaphore returned{0};
        bool waited = false;
        EXPECT_TRUE(m_bundle.renderer->RecordResourceUpdate([&] {
            entered.release();
            waited = !returned.try_acquire_for(std::chrono::seconds(2));
        }));
        m_bundle.renderer->EndFrame();
        entered.acquire();
        m_bundle.renderer->BeginCpuFrame(++m_serial);
        operation();
        returned.release();
        m_bundle.renderer->EndFrame();
        m_bundle.renderer->WaitForCpuFrame();
        m_bundle.renderer->BeginCpuFrame(++m_serial);
        return waited;
    }
    /// @brief 積んだ命令を最後まで実行させ、次のフレームを開く。
    void FinishFrame()
    {
        m_bundle.renderer->EndFrame();
        m_bundle.renderer->WaitForCpuFrame();
        m_bundle.renderer->BeginCpuFrame(++m_serial);
    }
    /// @brief 転送が終わるか失敗するまで、フレームを進める。
    UploadStatus RunUntilSettled(uint64_t ticket)
    {
        auto status = Textures().GetUploadStatus(ticket);
        for (int frame = 0; frame < 2000 && status == UploadStatus::PENDING; ++frame) {
            FinishFrame();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            status = Textures().GetUploadStatus(ticket);
        }
        return status;
    }
    /// @brief 1 枚を預け、完了するまで進めて番号を返す。
    uint64_t UploadToCompletion(uint32_t size)
    {
        const uint64_t ticket = Textures().QueueUpload(MakePixels(size, size));
        EXPECT_NE(ticket, 0u);
        FinishFrame();
        EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::COMPLETE);
        return ticket;
    }

    UploadLog m_log; ///< 生成と破棄の記録。
    renderer::RendererBundle m_bundle; ///< 描画スレッド付きの窓口。
    std::unique_ptr<renderer::ResourceManager> m_resources; ///< 検証対象を持つ管理者。
    uint64_t m_serial = 0; ///< 開いたフレームの番号。
    const std::thread::id m_caller = std::this_thread::get_id(); ///< テストのスレッド。
};
} // namespace

/// @brief 受付と状況の確認は、描画スレッドが忙しくても待たない。実体は描画スレッドで作られ、1 枚につき 1 回だけ。
TEST_F(QueuedTextureUploadTest, CreatesTheTextureOnTheRenderThreadWithoutWaiting)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    m_log.status = UploadStatus::PENDING;
    uint64_t ticket = 0;
    const bool waited = WaitsForTheWorker([&] {
        ticket = Textures().QueueUpload(MakePixels(8, 32));
        EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::PENDING);
        EXPECT_FALSE(Textures().CanPublishWithoutWaiting());
        Textures().SubmitQueuedUploads();
    });
    EXPECT_FALSE(waited);
    EXPECT_NE(ticket, 0u);

    // GPU の転送が終わるまでは完了にならない。聞き直すたびに作り直すこともない。
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::PENDING);
    FinishFrame();
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::PENDING);
    m_log.status = UploadStatus::COMPLETE;
    FinishFrame();
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.CountAwayFrom('c', m_caller), 1);

    bool adopted = false;
    const auto handle = Textures().PublishQueued(ticket, TextureHandle::Null(), "Textures/a.png", false, adopted);
    ASSERT_NE(m_resources->Get(handle), nullptr);
    EXPECT_TRUE(adopted);
    EXPECT_EQ(m_resources->Get(handle)->GetWidth(), 8u);
    EXPECT_EQ(m_resources->Get(handle)->GetSourceWidth(), 32u);
    EXPECT_EQ(Textures().FindCached("Textures/a.png"), handle);
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::FAILED) << "公開した番号は、もう引けない";
}

/// @brief 差し替えはハンドルを保ち、内容の版を続ける。前の実体は、先に積んだ命令が終わるまで残り、描画スレッドで壊れる。
TEST_F(QueuedTextureUploadTest, ReplacingKeepsTheHandleAndDestroysTheOldTextureAfterRecordedCommands)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    bool adopted = false;
    const auto handle = Textures().PublishQueued(UploadToCompletion(4), TextureHandle::Null(), "Textures/a.png", false, adopted);
    ASSERT_NE(m_resources->Get(handle), nullptr);
    const uint64_t version = m_resources->Get(handle)->GetContentVersion();
    const uint64_t ticket = UploadToCompletion(16);

    // 差し替える前に積んだ命令が、古い実体をまだ使える。
    int destroyedBeforeTheCommand = -1;
    ASSERT_TRUE(m_bundle.renderer->RecordResourceUpdate([&] { destroyedBeforeTheCommand = m_log.CountAwayFrom('d', m_caller); }));
    EXPECT_EQ(Textures().PublishQueued(ticket, handle, "Textures/a.png", false, adopted), handle);
    EXPECT_TRUE(adopted);
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 0);
    EXPECT_EQ(m_resources->Get(handle)->GetWidth(), 16u);
    EXPECT_EQ(m_resources->Get(handle)->GetContentVersion(), version + 1);

    FinishFrame();
    EXPECT_EQ(destroyedBeforeTheCommand, 0);
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 1);
}

/// @brief 描画スレッドが忙しい間の公開は、処理中の命令が終わるまで待ってから書き換える。
TEST_F(QueuedTextureUploadTest, PublishingWaitsUntilTheRenderThreadStops)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = UploadToCompletion(4);
    TextureHandle handle;
    const bool waited = WaitsForTheWorker([&] {
        bool adopted = false;
        handle = Textures().PublishQueued(ticket, TextureHandle::Null(), "Textures/a.png", false, adopted);
    });
    EXPECT_TRUE(waited);
    EXPECT_NE(m_resources->Get(handle), nullptr);
}

/// @brief 転送の間に同じ画像が載っていれば、先に配られた方を使い、作った実体は描画スレッドで壊す。
TEST_F(QueuedTextureUploadTest, PublishingPrefersTheTextureThatWasLoadedInTheMeantime)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = UploadToCompletion(4);
    const uint8_t white[4] = {255, 255, 255, 255};
    const auto loaded = Textures().Publish("Textures/a.png", Textures().Create(white, 1, 1));

    bool adopted = true;
    EXPECT_EQ(Textures().PublishQueued(ticket, TextureHandle::Null(), "Textures/a.png", false, adopted), loaded);
    EXPECT_FALSE(adopted);
    FinishFrame();
    EXPECT_EQ(m_resources->Get(loaded)->GetWidth(), 1u);
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 1);
}

/// @brief 取り消した転送は、作る命令がまだ実行されていなくても、描画スレッドで片付く。
TEST_F(QueuedTextureUploadTest, CanceledUploadsAreDestroyedOnTheRenderThread)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t finished = UploadToCompletion(4);
    const uint64_t pending = Textures().QueueUpload(MakePixels(4, 4));
    Textures().CancelQueued(finished);
    Textures().CancelQueued(pending);
    Textures().CancelQueued(pending);
    EXPECT_EQ(Textures().GetUploadStatus(pending), UploadStatus::FAILED);
    FinishFrame();
    EXPECT_EQ(m_log.CountAwayFrom('c', m_caller), 2);
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 2);

    bool adopted = true;
    EXPECT_FALSE(Textures().PublishQueued(finished, TextureHandle::Null(), "Textures/a.png", false, adopted).IsValid());
    EXPECT_FALSE(adopted);
}

/// @brief 作れなかった転送は失敗として伝わり、公開できない。
TEST_F(QueuedTextureUploadTest, FailedCreationIsReported)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    m_log.failCreation = true;
    const uint64_t ticket = Textures().QueueUpload(MakePixels(4, 4));
    FinishFrame();
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::FAILED);
    bool adopted = true;
    EXPECT_FALSE(Textures().PublishQueued(ticket, TextureHandle::Null(), "Textures/a.png", false, adopted).IsValid());
    Textures().CancelQueued(ticket);
    EXPECT_EQ(Textures().QueueUpload(nullptr), 0u);
}

/// @brief 預けた命令がフレームごと捨てられても、次に状況を聞いたときに預け直す。
TEST_F(QueuedTextureUploadTest, UploadContinuesAfterItsFrameWasCanceled)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = Textures().QueueUpload(MakePixels(4, 4));
    m_bundle.renderer->CancelCpuFrame();
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::PENDING);
    FinishFrame();
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.CountAwayFrom('c', m_caller), 1);
}

/// @brief キャッシュから外した実体は、記録済みの命令の後に描画スレッドで壊れる。
TEST_F(QueuedTextureUploadTest, EvictedTexturesAreDestroyedOnTheRenderThread)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    bool adopted = false;
    const auto streamed = Textures().PublishQueued(UploadToCompletion(4), TextureHandle::Null(), "Textures/a.png", false, adopted);
    const auto folder = Textures().PublishQueued(UploadToCompletion(4), TextureHandle::Null(), "Folder/b.png", false, adopted);
    ASSERT_TRUE(m_resources->IsLive(streamed) && m_resources->IsLive(folder));

    EXPECT_TRUE(Textures().EvictStreamed("Textures/a.png"));
    EXPECT_EQ(Textures().Evict("Folder"), 1u);
    EXPECT_FALSE(m_resources->IsLive(streamed));
    EXPECT_FALSE(m_resources->IsLive(folder));
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 0);
    FinishFrame();
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 2);
}

/// @brief 全体のリセットは、預けたままの転送も一緒に手放す。古い番号は失敗として伝わる。
TEST_F(QueuedTextureUploadTest, ResetDropsQueuedUploads)
{
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = UploadToCompletion(4);
    m_resources->Lifetime().Reset();
    EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::FAILED);
    EXPECT_EQ(m_log.CountAwayFrom('d', m_caller), 1);
}

/// @brief 下準備はゲームでも描画でもないスレッドで行い、描画スレッドは投入だけをする。画素からの作り直しはしない。
TEST_F(QueuedTextureUploadTest, StagesTheTextureAwayFromTheGameAndTheRenderThread)
{
    m_log.supportsStaging = true;
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = Textures().QueueUpload(MakePixels(8, 32));
    ASSERT_NE(ticket, 0u);
    ASSERT_EQ(RunUntilSettled(ticket), UploadStatus::COMPLETE);

    EXPECT_EQ(m_log.CountAwayFrom('s', m_caller), 1);
    EXPECT_EQ(m_log.CountAwayFrom('c', m_caller), 1);
    EXPECT_NE(m_log.ThreadOf('s'), m_log.ThreadOf('c')) << "描画スレッドで下準備をした";
    EXPECT_EQ(m_log.Count('x'), 1) << "投入した後も、下準備の実体が残っている";
    EXPECT_EQ(m_log.Count('p'), 0);

    bool adopted = false;
    const auto handle = Textures().PublishQueued(ticket, TextureHandle::Null(), "Textures/a.png", false, adopted);
    ASSERT_NE(m_resources->Get(handle), nullptr);
    EXPECT_EQ(m_resources->Get(handle)->GetWidth(), 8u);
    EXPECT_EQ(m_resources->Get(handle)->GetSourceWidth(), 32u);
}

/// @brief 下準備が長引いても、受付・状況の確認・フレームは止まらない。描画スレッドは、終わるまで何もしない。
TEST_F(QueuedTextureUploadTest, FramesContinueWhileTheTextureIsBeingStaged)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_log.supportsStaging = true;
    m_log.duringStaging = [&] {
        entered.release();
        resume.acquire();
    };
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t ticket = Textures().QueueUpload(MakePixels(4, 4));
    entered.acquire();
    for (int frame = 0; frame < 3; ++frame) {
        Textures().SubmitQueuedUploads();
        EXPECT_EQ(Textures().GetUploadStatus(ticket), UploadStatus::PENDING);
        FinishFrame();
    }
    EXPECT_EQ(m_log.Count('c'), 0);
    resume.release();
    EXPECT_EQ(RunUntilSettled(ticket), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.Count('c'), 1);
}

/// @brief 下準備に失敗しても、画素から描画スレッドで作り直す。
TEST_F(QueuedTextureUploadTest, FailedStagingFallsBackToTheRenderThread)
{
    m_log.supportsStaging = true;
    m_log.failStaging = true;
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    EXPECT_EQ(RunUntilSettled(Textures().QueueUpload(MakePixels(4, 4))), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.CountAwayFrom('p', m_caller), 1);

    // 下準備の途中の例外も、その 1 枚の失敗として扱う。次の 1 枚は、また下準備から始まる。
    m_log.failStaging = false;
    int calls = 0;
    m_log.duringStaging = [&] {
        if (++calls == 1) {
            (void)std::vector<int>{}.at(0);
        }
    };
    EXPECT_EQ(RunUntilSettled(Textures().QueueUpload(MakePixels(4, 4))), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.Count('p'), 2);
    EXPECT_EQ(RunUntilSettled(Textures().QueueUpload(MakePixels(4, 4))), UploadStatus::COMPLETE);
    EXPECT_EQ(m_log.Count('p'), 2);
    EXPECT_EQ(m_log.Count('s'), 1);
}

/// @brief 下準備の途中で取り消すと、出来た実体は投入せずに捨てる。始めていない下準備は、始めない。
TEST_F(QueuedTextureUploadTest, CancelingDuringStagingSubmitsNothing)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    std::atomic<int> started{0};
    m_log.supportsStaging = true;
    m_log.duringStaging = [&] {
        if (++started == 1) {
            entered.release();
            resume.acquire();
        }
    };
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t staging = Textures().QueueUpload(MakePixels(4, 4));
    const uint64_t waiting = Textures().QueueUpload(MakePixels(4, 4));
    entered.acquire();
    Textures().CancelQueued(staging);
    Textures().CancelQueued(waiting);
    EXPECT_EQ(Textures().GetUploadStatus(staging), UploadStatus::FAILED);
    FinishFrame();
    resume.release();

    // 後から預けた 1 枚が終われば、前の 2 枚の仕事も終わっている。
    EXPECT_EQ(RunUntilSettled(Textures().QueueUpload(MakePixels(4, 4))), UploadStatus::COMPLETE);
    EXPECT_EQ(started, 2) << "取り消した転送の下準備を始めた";
    EXPECT_EQ(m_log.Count('s'), 2);
    EXPECT_EQ(m_log.Count('x'), 2);
    EXPECT_EQ(m_log.Count('c'), 1);
}

/// @brief 全体のリセットは、途中の下準備が終わるのを待ち、始めていない分は捨てる。戻った後に、下準備の実体は残らない。
TEST_F(QueuedTextureUploadTest, ResetWaitsForTheStagingInProgress)
{
    std::binary_semaphore entered{0};
    std::atomic<bool> finished{false};
    m_log.supportsStaging = true;
    m_log.duringStaging = [&] {
        entered.release();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        finished = true;
    };
    m_bundle.renderer->BeginCpuFrame(++m_serial);
    const uint64_t staging = Textures().QueueUpload(MakePixels(4, 4));
    const uint64_t waiting = Textures().QueueUpload(MakePixels(4, 4));
    entered.acquire();
    m_resources->Lifetime().Reset();
    EXPECT_TRUE(finished);
    EXPECT_EQ(Textures().GetUploadStatus(staging), UploadStatus::FAILED);
    EXPECT_EQ(Textures().GetUploadStatus(waiting), UploadStatus::FAILED);
    EXPECT_EQ(m_log.Count('s'), 1);
    EXPECT_EQ(m_log.Count('x'), 1);
    EXPECT_EQ(m_log.Count('c'), 0);
}

/// @brief 描画スレッドの無い構成では受け付けない。呼び出し側は BeginUpload を使う。
TEST_F(QueuedTextureUploadTest, RendererWithoutARenderThreadRefusesQueuedUploads)
{
    m_log.supportsStaging = true;
    UploadRenderer native(m_log);
    renderer::ResourceManager resources(native);
    EXPECT_EQ(resources.Textures().QueueUpload(MakePixels(4, 4)), 0u);
    EXPECT_TRUE(resources.Textures().CanPublishWithoutWaiting());
    resources.Textures().SubmitQueuedUploads();
}

} // namespace fbzz::tests
