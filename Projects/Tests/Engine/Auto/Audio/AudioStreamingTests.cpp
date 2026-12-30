/// @file    AudioStreamingTests.cpp
/// @brief   補助バスと長尺音声の分割読み込み・再生ライフサイクルを検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Playback/AudioStreamReader.hpp>
#include <Engine/Audio/Device/XAudio2Device.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Systems/Audio/AudioSystem.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Physics/World/World.hpp>
#include "../../../../Engine/src/Audio/Device/XAudio2PassGate.hpp"
#include <atomic>
#include <bit>
#include <chrono>
#include <fstream>
#include <thread>
#include <unordered_map>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

namespace fbzz::tests {
namespace {
class RecordingAudioDevice final : public audio::IAudioDevice {
public:
    struct Voice {
        bool playing = true;
        bool paused = false;
        bool loop = false;
        bool streaming = false;
        float volume = 1;
        float sendLevel = 0;
        audio::BusIndex bus = 0;
        audio::BusIndex send = audio::kInvalidBus;
        std::string path;
    };
    std::unordered_map<uint32_t, Voice> voices;
    uint32_t next = 1;
    bool Init() override { return true; }
    void Shutdown() override { voices.clear(); }
    bool RebuildBuses(const audio::BusDesc*, size_t) override
    {
        voices.clear();
        return true;
    }
    void SetBusVolume(audio::BusIndex, float) override {}
    void SetBusLowPass(audio::BusIndex, float) override {}
    void SetBusReverb(audio::BusIndex, float, float, float) override {}
    uint32_t PlayBuffer(const void*, size_t, const audio::WaveFormat&, bool loop, audio::BusIndex bus) override {
        const auto id = next++;
        voices[id].loop = loop;
        voices[id].bus = bus;
        return id;
    }
    uint32_t PlayStream(const std::string& path, bool loop, audio::BusIndex bus) override {
        const auto id = PlayBuffer(nullptr, 0, {}, loop, bus);
        voices[id].streaming = true;
        voices[id].path = path;
        return id;
    }
    void StopBuffer(uint32_t id) override { voices.erase(id); }
    void PauseBuffer(uint32_t id) override { voices.at(id).paused = true; }
    void ResumeBuffer(uint32_t id) override { voices.at(id).paused = false; }
    void SetVolume(uint32_t id, float value) override { voices.at(id).volume = value; }
    void SetPitch(uint32_t, float) override {}
    void SetPan(uint32_t, float) override {}
    void SetLowPass(uint32_t, float) override {}
    void SetSend(uint32_t id, audio::BusIndex bus, float level) override {
        voices.at(id).send = bus;
        voices.at(id).sendLevel = level;
    }
    bool IsPlaying(uint32_t id) const override {
        const auto it = voices.find(id);
        if (it == voices.end()) {
            return false;
        }
        return it->second.playing;
    }
    void PruneFinishedVoices() override {
        for (auto it = voices.begin(); it != voices.end();) {
            if (it->second.playing) {
                ++it;
            } else {
                it = voices.erase(it);
            }
        }
    }
};

/// @brief 音声スレッドが PCM を読んでいる瞬間を捉え、StopBuffer が戻るまでその読み取りを止めておく。
/// @note PCM を読めないページに置き、最初の読み取りで起きるアクセス違反を音声スレッドの上で受け取る。
/// @note 受け取った後はページを読めるように戻すので、音声スレッドは同じ読み取りから続きを動かす。
class HeldPcmRead {
public:
    static constexpr size_t BYTES = 64 * 1024; ///< PCM の大きさ [byte]。1 回の処理では読み切れない長さにする。

    HeldPcmRead()
    {
        m_pcm = static_cast<uint8_t*>(VirtualAlloc(nullptr, BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS));
        m_reading = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_stopReturned = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        s_active = this;
        m_handler = AddVectoredExceptionHandler(1, &HeldPcmRead::OnException);
    }
    ~HeldPcmRead()
    {
        RemoveVectoredExceptionHandler(m_handler);
        s_active = nullptr;
        CloseHandle(m_stopReturned);
        CloseHandle(m_reading);
        VirtualFree(m_pcm, 0, MEM_RELEASE);
    }
    HeldPcmRead(const HeldPcmRead&) = delete;
    HeldPcmRead& operator=(const HeldPcmRead&) = delete;

    [[nodiscard]] bool IsReady() const { return m_pcm && m_reading && m_stopReturned && m_handler; }
    [[nodiscard]] const uint8_t* Data() const { return m_pcm; }
    /// @brief 音声スレッドが読み始めるまで待つ。
    [[nodiscard]] bool WaitUntilReading() const { return WaitForSingleObject(m_reading, READ_TIMEOUT_MS) == WAIT_OBJECT_0; }
    void NotifyStopReturned() const { SetEvent(m_stopReturned); }
    /// @brief 音声スレッドが読んでいる途中で StopBuffer が戻ったか。デバイスを破棄した後に読む。
    [[nodiscard]] bool StopReturnedWhileReading() const { return m_stopReturnedWhileReading.load(); }

private:
    static constexpr DWORD READ_TIMEOUT_MS = 5000; ///< 音声スレッドが最初に読むまでの期限 [ms]。
    static constexpr DWORD HOLD_MS = 200; ///< 読み取りを止めておく上限 [ms]。待つ側の StopBuffer はこの後に戻る。

    static LONG CALLBACK OnException(EXCEPTION_POINTERS* info)
    {
        // 呼ばれるスレッド: PCM を読んだ音声スレッド。対象のページ以外の例外は、ほかの処理へ回す。
        HeldPcmRead* const held = s_active;
        const EXCEPTION_RECORD& record = *info->ExceptionRecord;
        if (!held || record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        const ULONG_PTR address = record.ExceptionInformation[1];
        const ULONG_PTR begin = std::bit_cast<ULONG_PTR>(held->m_pcm);
        if (address < begin || address >= begin + BYTES) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        // テスト側へ知らせてから、StopBuffer が戻るか期限が来るまで、読み取りの途中のまま待つ。
        SetEvent(held->m_reading);
        const bool returned = WaitForSingleObject(held->m_stopReturned, HOLD_MS) == WAIT_OBJECT_0;
        held->m_stopReturnedWhileReading.store(returned);

        // 読めるように戻して、同じ命令からやり直させる。
        DWORD previous = 0;
        VirtualProtect(held->m_pcm, BYTES, PAGE_READONLY, &previous);
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    inline static HeldPcmRead* s_active = nullptr; ///< 例外を受け取る対象。テスト中の 1 つだけ。
    uint8_t* m_pcm = nullptr; ///< PCM を置くページ。確保した時点で 0 (無音)。
    HANDLE m_reading = nullptr; ///< 音声スレッドが読み始めたことを知らせるイベント。
    HANDLE m_stopReturned = nullptr; ///< StopBuffer が戻ったことを知らせるイベント。
    void* m_handler = nullptr; ///< 登録した例外ハンドラー。
    std::atomic<bool> m_stopReturnedWhileReading{false}; ///< 読み取りの途中で StopBuffer が戻ったか。
};

class AudioStreamingTest : public testkit::EngineFixture {
protected:
    testkit::TempDir m_temp{"AudioStreaming"};
    RecordingAudioDevice m_device;
    audio::AudioManager m_audio{m_device};
    HRESULT m_com = E_FAIL;
    void SetUp() override {
        testkit::EngineFixture::SetUp();
        m_com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_com) || m_com == RPC_E_CHANGED_MODE);
        ASSERT_TRUE(m_audio.Init());
    }
    void TearDown() override {
        m_audio.Shutdown();
        if (SUCCEEDED(m_com)) {
            CoUninitialize();
        }
        testkit::EngineFixture::TearDown();
    }
    /// @brief 使える再生エンドポイントの数を調べる。
    /// @note 出力デバイスのないランナーだけを除外し、デバイスがある環境での初期化失敗は検出する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nf-mmdeviceapi-immdeviceenumerator-enumaudioendpoints 有効な再生エンドポイントの列挙。
    static void CountOutputEndpoints(UINT& count)
    {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
        ASSERT_HRESULT_SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                                  IID_PPV_ARGS(enumerator.GetAddressOf())));
        Microsoft::WRL::ComPtr<IMMDeviceCollection> endpoints;
        ASSERT_HRESULT_SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, endpoints.GetAddressOf()));
        ASSERT_HRESULT_SUCCEEDED(endpoints->GetCount(&count));
    }
    std::string WriteWave(const std::vector<uint8_t>& pcm) {
        const auto path = m_temp.File("blocks.wav");
        std::ofstream file(path, std::ios::binary);
        const auto number = [&](uint32_t value, unsigned bytes) {
            for (unsigned i = 0; i < bytes; ++i) file.put(static_cast<char>((value >> (8 * i)) & 255));
        };
        file.write("RIFF", 4);
        number(36 + static_cast<uint32_t>(pcm.size()), 4);
        file.write("WAVEfmt ", 8);
        number(16, 4);
        number(1, 2);
        number(1, 2);
        number(48000, 4);
        number(96000, 4);
        number(2, 2);
        number(16, 2);
        file.write("data", 4);
        number(static_cast<uint32_t>(pcm.size()), 4);
        file.write(static_cast<const char*>(static_cast<const void*>(pcm.data())), static_cast<std::streamsize>(pcm.size()));
        return path.generic_string();
    }
};

/// @brief Decodes bounded blocks without losing samples and rewinds.
TEST_F(AudioStreamingTest, DecodesBoundedBlocksWithoutLosingSamplesAndRewinds)
{
    constexpr size_t blockBytes = audio::AudioStreamReader::BLOCK_BYTES;
    std::vector<uint8_t> expected(blockBytes * 5 + 246);
    for (size_t i = 0; i < expected.size(); ++i)
        expected[i] = static_cast<uint8_t>((i * 17 + 9 + i / blockBytes) % 256);
    audio::AudioStreamReader reader;
    ASSERT_TRUE(reader.Open(WriteWave(expected)));
    EXPECT_EQ(reader.Format().sampleRate, 48000u);
    EXPECT_EQ(reader.Format().channels, 1u);
    EXPECT_EQ(reader.Format().bitsPerSample, 16u);
    std::vector<uint8_t> actual, block;
    while (actual.size() < expected.size()) {
        ASSERT_TRUE(reader.Read(block));
        ASSERT_FALSE(block.empty());
        ASSERT_LE(block.size(), blockBytes);
        ASSERT_LE(block.size(), expected.size() - actual.size());
        EXPECT_EQ(block.size() % 2u, 0u);
        actual.insert(actual.end(), block.begin(), block.end());
    }
    EXPECT_EQ(actual, expected);
    ASSERT_TRUE(reader.Read(block));
    EXPECT_TRUE(block.empty());
    ASSERT_TRUE(reader.Rewind());
    ASSERT_TRUE(reader.Read(block));
    ASSERT_FALSE(block.empty());
    ASSERT_LE(block.size(), blockBytes);
    EXPECT_EQ(block.size() % 2u, 0u);
    EXPECT_EQ(block, (std::vector<uint8_t>(expected.begin(), expected.begin() + block.size())));
}

/// @brief Rejects missing and non audio files.
TEST_F(AudioStreamingTest, RejectsMissingAndNonAudioFiles)
{
    audio::AudioStreamReader reader;
    EXPECT_FALSE(reader.Open(m_temp.File("missing.wav").generic_string()));
    std::ofstream(m_temp.File("broken.wav"), std::ios::binary) << "not a wave";
    EXPECT_FALSE(reader.Open(m_temp.File("broken.wav").generic_string()));
}

/// @brief Native stream stops while paused and rebuilds buses without keeping buffers.
TEST_F(AudioStreamingTest, NativeStreamStopsWhilePausedAndRebuildsBusesWithoutKeepingBuffers)
{
    UINT endpointCount = 0;
    ASSERT_NO_FATAL_FAILURE(CountOutputEndpoints(endpointCount));
    if (endpointCount == 0) {
        GTEST_SKIP() << "No active audio output endpoint is available";
    }

    audio::XAudio2Device device;
    ASSERT_TRUE(device.Init());
    const auto path = WriteWave(std::vector<uint8_t>(48000 * 2 * 4, 0));
    const auto voice = device.PlayStream(path, true, 1);
    ASSERT_NE(voice, 0u);
    device.PauseBuffer(voice);
    EXPECT_TRUE(device.IsPlaying(voice));
    device.SetSend(voice, 2, 0.25f);
    device.SetPan(voice, -0.5f);
    device.SetSend(voice, 1, 0.5f);
    device.SetSend(voice, audio::kInvalidBus, 0.0f);
    device.ResumeBuffer(voice);
    EXPECT_TRUE(device.IsPlaying(voice));
    device.PauseBuffer(voice);
    device.StopBuffer(voice);
    EXPECT_FALSE(device.IsPlaying(voice));
    const auto second = device.PlayStream(path, true, 1);
    ASSERT_NE(second, 0u);
    device.PauseBuffer(second);
    const auto layout = audio::DefaultBusLayout();
    ASSERT_TRUE(device.RebuildBuses(layout.data(), layout.size()));
    EXPECT_FALSE(device.IsPlaying(second));
    EXPECT_EQ(device.PlayStream(m_temp.File("missing.wav").generic_string(), false, 0), 0u);
}

/// @brief 繰り返すバッファは止めるまで再生中のままで、繰り返さないバッファは使い切ると終わる。
TEST_F(AudioStreamingTest, NativeLoopingBufferPlaysUntilStoppedWhileAOneShotEndsByItself)
{
    UINT endpointCount = 0;
    ASSERT_NO_FATAL_FAILURE(CountOutputEndpoints(endpointCount));
    if (endpointCount == 0) {
        GTEST_SKIP() << "No active audio output endpoint is available";
    }

    // 10 ms の無音。繰り返さない方は、すぐに使い切る。
    constexpr uint32_t SAMPLE_RATE = 48000;
    const audio::WaveFormat format{SAMPLE_RATE, 1, 16};
    const std::vector<uint8_t> silence(SAMPLE_RATE / 100 * sizeof(int16_t), 0);
    audio::XAudio2Device device;
    ASSERT_TRUE(device.Init());
    const auto looping = device.PlayBuffer(silence.data(), silence.size(), format, true, 1);
    const auto oneShot = device.PlayBuffer(silence.data(), silence.size(), format, false, 1);
    ASSERT_NE(looping, 0u);
    ASSERT_NE(oneShot, 0u);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (device.IsPlaying(oneShot) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_FALSE(device.IsPlaying(oneShot));
    EXPECT_TRUE(device.IsPlaying(looping));

    device.PruneFinishedVoices();
    device.PauseBuffer(looping);
    EXPECT_TRUE(device.IsPlaying(looping));
    device.ResumeBuffer(looping);
    EXPECT_TRUE(device.IsPlaying(looping));
    device.StopBuffer(looping);
    EXPECT_FALSE(device.IsPlaying(looping));
}

/// @brief 処理が途中で失敗して終わりの通知が来なくても、voice を止める側は待ち続けない。
/// @note 音声デバイスの異常では、XAudio2 は OnProcessingPassEnd を呼ばずに OnCriticalError を呼ぶ。
TEST_F(AudioStreamingTest, PassGateDoesNotKeepWaitingAfterAFailedPass)
{
    audio::XAudio2PassGate gate;
    gate.WaitForRunningPass();

    gate.OnProcessingPassStart();
    gate.OnCriticalError(E_FAIL);
    gate.WaitForRunningPass();

    // 終わりの通知が抜けたまま次の処理が始まっても、数え方はずれない。
    gate.OnProcessingPassStart();
    gate.OnProcessingPassStart();
    gate.OnProcessingPassEnd();
    gate.WaitForRunningPass();

    // エラーの後に終わりの通知が重なっても、処理中とは数えない。
    gate.OnProcessingPassStart();
    gate.OnCriticalError(E_FAIL);
    gate.OnProcessingPassEnd();
    gate.WaitForRunningPass();
}

/// @brief StopBuffer は、音声スレッドがその音を処理し終えてから戻る。
/// @note 戻った後は、呼び出し側が PCM を解放し、デバイスが voice の状態を消して使い回す。処理と重なると XAudio2 の中で落ちる。
TEST_F(AudioStreamingTest, NativeStopBufferReturnsAfterTheAudioThreadFinishesWithTheVoice)
{
    UINT endpointCount = 0;
    ASSERT_NO_FATAL_FAILURE(CountOutputEndpoints(endpointCount));
    if (endpointCount == 0) {
        GTEST_SKIP() << "No active audio output endpoint is available";
    }

    // 44.1 kHz のモノラル。一般的な出力の 48 kHz と違うので、読み取り位置を持つ周波数変換を通る。
    constexpr uint32_t SAMPLE_RATE = 44100;
    const audio::WaveFormat format{SAMPLE_RATE, 1, 16};
    const std::vector<uint8_t> silence(SAMPLE_RATE / 100 * sizeof(int16_t), 0);
    HeldPcmRead pcm;
    ASSERT_TRUE(pcm.IsReady());
    {
        audio::XAudio2Device device;
        ASSERT_TRUE(device.Init());
        const auto looping = device.PlayBuffer(pcm.Data(), HeldPcmRead::BYTES, format, true, 1);
        ASSERT_NE(looping, 0u);
        ASSERT_TRUE(pcm.WaitUntilReading());
        device.StopBuffer(looping);
        pcm.NotifyStopReturned();
        EXPECT_FALSE(device.IsPlaying(looping));

        // 止めた voice は使い回される。続けて鳴らした音が最後まで進むことも確かめる。
        const auto next = device.PlayBuffer(silence.data(), silence.size(), format, false, 1);
        ASSERT_NE(next, 0u);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (device.IsPlaying(next) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_FALSE(device.IsPlaying(next));
    }
    EXPECT_FALSE(pcm.StopReturnedWhileReading())
        << "StopBuffer returned while the audio thread was still reading the PCM";
}

/// @brief Bgm streams and retains pause fade and stop lifecycle.
TEST_F(AudioStreamingTest, BgmStreamsAndRetainsPauseFadeAndStopLifecycle)
{
    m_audio.PlayBGM("long.wav", true, 1.0f);
    ASSERT_EQ(m_device.voices.size(), 1u);
    const auto first = m_device.voices.begin()->first;
    EXPECT_TRUE(m_device.voices.at(first).streaming);
    EXPECT_TRUE(m_device.voices.at(first).loop);
    EXPECT_EQ(m_device.voices.at(first).bus, m_audio.FindBus("BGM"));
    EXPECT_FLOAT_EQ(m_device.voices.at(first).volume, 0.0f);
    m_audio.Update(0.5f);
    EXPECT_FLOAT_EQ(m_device.voices.at(first).volume, 0.5f);
    m_audio.PauseVoice(first);
    EXPECT_TRUE(m_device.voices.at(first).paused);
    EXPECT_TRUE(m_audio.IsVoicePlaying(first));
    m_audio.ResumeVoice(first);
    EXPECT_FALSE(m_device.voices.at(first).paused);
    m_audio.PlayBGM("next.wav", false, 1.0f);
    EXPECT_EQ(m_device.voices.size(), 2u);
    m_audio.Update(1.0f);
    EXPECT_EQ(m_device.voices.count(first), 0u);
    m_audio.ApplyBusLayout(audio::DefaultBusLayout());
    EXPECT_TRUE(m_device.voices.empty());
    EXPECT_EQ(m_audio.ActiveVoiceCount(), 0u);
}

/// @brief Mixer send uses named bus without reducing dry volume and can be removed.
TEST_F(AudioStreamingTest, MixerSendUsesNamedBusWithoutReducingDryVolumeAndCanBeRemoved)
{
    scene::Scene scene;
    physics::World world;
    auto& go = scene.CreateGameObject("Audio");
    scene::AudioSourceComponent source;
    source.clipPath = "stream.wav";
    source.streaming = true;
    source.playOnAwake = true;
    source.volume = 0.8f;
    go.AddComponent<scene::AudioSourceComponent>(source);
    scene::AudioMixerSendComponent send;
    send.busName = "UI";
    send.sendLevel = 0.25f;
    go.AddComponent<scene::AudioMixerSendComponent>(send);
    SystemContext context{scene, world, nullptr, &m_audio, 0.01f, 0.01f, true, true};
    scene::AudioSystem system;
    system.Update(context);
    ASSERT_EQ(m_device.voices.size(), 1u);
    const auto id = m_device.voices.begin()->first;
    EXPECT_FLOAT_EQ(m_device.voices.at(id).volume, 0.8f);
    EXPECT_EQ(m_device.voices.at(id).bus, m_audio.FindBus("SE"));
    EXPECT_EQ(m_device.voices.at(id).send, m_audio.FindBus("UI"));
    EXPECT_FLOAT_EQ(m_device.voices.at(id).sendLevel, 0.25f);
    go.GetComponent<scene::AudioMixerSendComponent>()->enabled = false;
    system.Update(context);
    EXPECT_EQ(m_device.voices.at(id).send, audio::kInvalidBus);
    EXPECT_FLOAT_EQ(m_device.voices.at(id).volume, 0.8f);
    m_audio.SetVoiceSend(id, "missing", 1.0f);
    EXPECT_EQ(m_device.voices.at(id).send, audio::kInvalidBus);
    m_audio.SetVoiceSend(id, "bgm", 4.0f);
    EXPECT_EQ(m_device.voices.at(id).send, m_audio.FindBus("BGM"));
    EXPECT_FLOAT_EQ(m_device.voices.at(id).sendLevel, 1.0f);
}

/// @brief Streaming and send settings survive scene serialization.
TEST_F(AudioStreamingTest, StreamingAndSendSettingsSurviveSceneSerialization)
{
    scene::Scene source;
    auto& go = source.CreateGameObject("Audio");
    scene::AudioSourceComponent audioSource;
    audioSource.streaming = true;
    go.AddComponent<scene::AudioSourceComponent>(audioSource);
    scene::AudioMixerSendComponent send;
    send.busName = "Voice";
    send.sendLevel = 0.3f;
    go.AddComponent<scene::AudioMixerSendComponent>(send);
    const auto path = m_temp.File("audio.scene").generic_string();
    ASSERT_TRUE(scene::SceneSerializer::Save(source, path));
    auto loaded = scene::SceneSerializer::Load(path, nullptr);
    ASSERT_NE(loaded, nullptr);
    const auto entities = loaded->GetEntities<scene::AudioSourceComponent>();
    ASSERT_EQ(entities.size(), 1u);
    EXPECT_TRUE(loaded->GetComponent<scene::AudioSourceComponent>(entities[0])->streaming);
    const auto* restored = loaded->GetComponent<scene::AudioMixerSendComponent>(entities[0]);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->busName, "Voice");
    EXPECT_FLOAT_EQ(restored->sendLevel, 0.3f);
}
}
}
