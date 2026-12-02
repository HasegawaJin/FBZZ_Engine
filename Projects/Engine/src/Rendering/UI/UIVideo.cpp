/// @file    UIVideo.cpp
/// @brief   Media Foundation でループ動画をデコードして UI テクスチャを更新する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#include "UIVideo.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Util/Files/FileSystem.hpp>
#include <Graphics/Renderer/Resources/OwnedResource.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

namespace fbzz::scene {
namespace {
using Microsoft::WRL::ComPtr;
using VideoClock = std::chrono::steady_clock;
constexpr int64_t MEDIA_TICKS_PER_SECOND = 10'000'000;
constexpr size_t MAX_DECODED_FRAMES = 3;
constexpr UINT32 MAX_DIMENSION = 4096;
constexpr int64_t DEFAULT_FRAME_TICKS = MEDIA_TICKS_PER_SECOND / 30;
constexpr unsigned MAX_EMPTY_SAMPLES = 120;
constexpr uint8_t OPAQUE_ALPHA = 255u;

struct DecodedUIVideoFrame {
    UINT32 width = 0; ///< 動画の幅 [px]。
    UINT32 height = 0; ///< 動画の高さ [px]。
    int64_t timestamp = 0; ///< ループ分も含めた先頭からの表示時刻 [100 ns]。
    std::vector<uint8_t> pixels; ///< 上から下へ並べた RGBA8 の画素。
};

struct UIVideoFormat {
    UINT32 width = 0; ///< デコード結果の幅 [px]。
    UINT32 height = 0; ///< デコード結果の高さ [px]。
    UINT32 displayX = 0; ///< デコード結果の左端から、有効な表示領域の左端までの距離 [px]。
    UINT32 displayY = 0; ///< デコード結果の上端から、有効な表示領域の上端までの距離 [px]。
    UINT32 displayWidth = 0; ///< 有効な表示領域の幅 [px]。
    UINT32 displayHeight = 0; ///< 有効な表示領域の高さ [px]。
    LONG stride = 0; ///< 隣り合う表示行の先頭までのバイト差。
    int64_t frameTicks = DEFAULT_FRAME_TICKS; ///< 時刻が付かない場合に用いる 1 フレームの長さ [100 ns]。
};

void ReadUIVideoAperture(IMFMediaType& type, UIVideoFormat& format)
{
    format.displayX = 0;
    format.displayY = 0;
    format.displayWidth = format.width;
    format.displayHeight = format.height;
    // H.264 の符号化単位までパディングした寸法から、表示用の整数画素領域へ戻す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/medfound/mf-mt-minimum-display-aperture-attribute MF_MT_MINIMUM_DISPLAY_APERTURE
    MFVideoArea area{};
    UINT32 bytes = 0;
    const HRESULT read = type.GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
        reinterpret_cast<UINT8*>(&area), sizeof(area), &bytes);
    if (FAILED(read) || bytes != sizeof(area) || area.OffsetX.value < 0 || area.OffsetY.value < 0
        || area.Area.cx <= 0 || area.Area.cy <= 0) {
        return;
    }
    const UINT32 x = static_cast<UINT32>(area.OffsetX.value);
    const UINT32 y = static_cast<UINT32>(area.OffsetY.value);
    const UINT32 width = static_cast<UINT32>(area.Area.cx);
    const UINT32 height = static_cast<UINT32>(area.Area.cy);
    if (x + width <= format.width && y + height <= format.height) {
        format.displayX = x;
        format.displayY = y;
        format.displayWidth = width;
        format.displayHeight = height;
    }
}

bool ReadUIVideoFormat(IMFSourceReader& reader, UIVideoFormat& format)
{
    ComPtr<IMFMediaType> type;
    GUID subtype{};
    if (FAILED(reader.GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &type))
        || FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))
        || subtype != MFVideoFormat_RGB32
        || FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &format.width, &format.height))) {
        return false;
    }
    if (!format.width || !format.height || format.width > MAX_DIMENSION || format.height > MAX_DIMENSION) {
        return false;
    }
    ReadUIVideoAperture(*type.Get(), format);

    // RGB32 では下から並ぶ連続バッファもある。符号付きの行進行量を取得する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/medfound/mf-mt-default-stride-attribute MF_MT_DEFAULT_STRIDE
    UINT32 stride = 0;
    if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) {
        format.stride = static_cast<LONG>(stride);
    } else if (FAILED(MFGetStrideForBitmapInfoHeader(subtype.Data1, format.width, &format.stride))) {
        return false;
    }
    UINT32 numerator = 0;
    UINT32 denominator = 0;
    format.frameTicks = DEFAULT_FRAME_TICKS;
    if (SUCCEEDED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &numerator, &denominator)) && numerator && denominator) {
        format.frameTicks = (std::max)(int64_t{1}, MEDIA_TICKS_PER_SECOND * denominator / numerator);
    }
    return true;
}

bool OpenUIVideo(const std::filesystem::path& path, IMFSourceReader** result, UIVideoFormat& format)
{
    // 音声は選択せず、ソフトウェアで RGB32 に変換して描画スレッドへ渡す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/medfound/mf-source-reader-enable-video-processing MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING
    ComPtr<IMFAttributes> attributes;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    constexpr DWORD VIDEO = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    if (FAILED(MFCreateAttributes(&attributes, 1))
        || FAILED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE))
        || FAILED(MFCreateSourceReaderFromURL(path.c_str(), attributes.Get(), &reader))
        || FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE))
        || FAILED(reader->SetStreamSelection(VIDEO, TRUE))
        || FAILED(MFCreateMediaType(&type))
        || FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))
        || FAILED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32))
        || FAILED(reader->SetCurrentMediaType(VIDEO, nullptr, type.Get()))
        || !ReadUIVideoFormat(*reader.Get(), format)) {
        return false;
    }
    *result = reader.Detach();
    return true;
}

void CopyUIVideoPixels(const BYTE* first, LONG stride, DecodedUIVideoFrame& frame)
{
    const size_t rowBytes = static_cast<size_t>(frame.width) * 4;
    frame.pixels.resize(rowBytes * frame.height);
    for (UINT32 row = 0; row < frame.height; ++row) {
        const auto* from = first + static_cast<ptrdiff_t>(row) * stride;
        auto* to = frame.pixels.data() + row * rowBytes;
        for (size_t column = 0; column < rowBytes; column += 4) {
            to[column] = from[column + 2];
            to[column + 1] = from[column + 1];
            to[column + 2] = from[column];
            to[column + 3] = OPAQUE_ALPHA;
        }
    }
}

bool ReadUIVideoPixels(IMFSample& sample, const UIVideoFormat& format, DecodedUIVideoFrame& frame)
{
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample.ConvertToContiguousBuffer(&buffer))) {
        return false;
    }
    // 2D バッファの先頭は表示上の先頭行。通常の Lock では負の stride から先頭表示行を求める。
    frame.width = format.displayWidth;
    frame.height = format.displayHeight;
    ComPtr<IMF2DBuffer> image;
    BYTE* bytes = nullptr;
    LONG stride = 0;
    if (SUCCEEDED(buffer.As(&image)) && SUCCEEDED(image->Lock2D(&bytes, &stride))) {
        const bool valid = std::abs(static_cast<int64_t>(stride)) >= (format.displayX + frame.width) * 4u;
        if (valid) {
            CopyUIVideoPixels(bytes + static_cast<ptrdiff_t>(format.displayY) * stride + format.displayX * 4u, stride, frame);
        }
        image->Unlock2D();
        return valid;
    }
    DWORD length = 0;
    if (FAILED(buffer->Lock(&bytes, nullptr, &length))) {
        return false;
    }
    const int64_t pitch = std::abs(static_cast<int64_t>(format.stride));
    const int64_t storedRows = pitch ? (std::min)(static_cast<int64_t>(length) / pitch, static_cast<int64_t>(format.height)) : 0;
    const bool valid = pitch >= (format.displayX + frame.width) * 4u && storedRows >= format.displayY + frame.height;
    if (valid) {
        const auto* first = format.stride < 0 ? bytes + pitch * (storedRows - 1) : bytes;
        const auto* visible = first + static_cast<ptrdiff_t>(format.displayY) * format.stride + format.displayX * 4u;
        CopyUIVideoPixels(visible, format.stride, frame);
    }
    buffer->Unlock();
    return valid;
}

class UIVideoStream {
public:
    explicit UIVideoStream(const std::filesystem::path& path)
        : m_worker([this, path](std::stop_token stop) { Decode(stop, path); }) {}

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag> Update(renderer::ResourceManager& resources)
    {
        DecodedUIVideoFrame current;
        const auto now = VideoClock::now();
        {
            std::lock_guard lock(m_mutex);
            if (m_frames.empty()) {
                return m_displayed ? m_texture.Get() : renderer::ResourceHandle<renderer::TextureTag>{};
            }
            if (m_epoch == VideoClock::time_point{}) {
                m_epoch = now;
            }
            const auto time = std::chrono::duration_cast<std::chrono::nanoseconds>(now - m_epoch).count() / 100;
            while (!m_frames.empty() && m_frames.front().timestamp <= time) {
                current = std::move(m_frames.front());
                m_frames.pop_front();
            }
        }
        if (!current.width) {
            return m_displayed ? m_texture.Get() : renderer::ResourceHandle<renderer::TextureTag>{};
        }
        m_changed.notify_one();

        // 描画スレッドだけが GPU 資源を触る。初回アップロードに成功するまではポスターを保持する。
        if (const auto* texture = resources.Get(m_texture.Get());
            texture && (texture->GetWidth() != current.width || texture->GetHeight() != current.height)) {
            m_texture.Reset({});
            m_displayed = false;
        }
        if (!resources.Get(m_texture.Get())) {
            m_texture.Reset(resources.CreateDynamicTexture(current.width, current.height, renderer::DynamicTextureFormat::RGBA8));
        }
        if (auto* texture = resources.Get(m_texture.Get())) {
            const bool uploaded = texture->UpdateRegion(0, 0, current.width, current.height,
                current.pixels.data(), current.width * 4u);
            if (uploaded && !m_displayed) {
                FBZZ_LOG_INFO("UI video first frame uploaded (%u x %u)", current.width, current.height);
            }
            m_displayed = uploaded || m_displayed;
        }
        return m_displayed ? m_texture.Get() : renderer::ResourceHandle<renderer::TextureTag>{};
    }

    bool seen = false; ///< 現在の UI 描画で動画を参照した要素があるか。

private:
    void Decode(std::stop_token stop, const std::filesystem::path& path)
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            return;
        }
        if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            if (!ReadLoop(stop, path) && !stop.stop_requested()) {
                FBZZ_LOG_WARN("UI video playback stopped: %s", util::FileSystem::PathToUtf8(path).c_str());
            }
            MFShutdown();
        }
        CoUninitialize();
    }

    bool ReadLoop(std::stop_token stop, const std::filesystem::path& path)
    {
        UIVideoFormat format;
        ComPtr<IMFSourceReader> reader;
        if (!OpenUIVideo(path, &reader, format)) {
            return false;
        }

        constexpr DWORD VIDEO = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        int64_t loopStart = 0;
        int64_t loopEnd = 0;
        int64_t firstTimestamp = 0;
        bool firstFrame = true;
        unsigned emptySamples = 0;
        while (!stop.stop_requested()) {
            {
                std::unique_lock lock(m_mutex);
                if (!m_changed.wait(lock, stop, [this] { return m_frames.size() < MAX_DECODED_FRAMES; })) {
                    return true;
                }
            }
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(reader->ReadSample(VIDEO, 0, nullptr, &flags, &timestamp, &sample))
                || (flags & MF_SOURCE_READERF_ERROR)) {
                return false;
            }
            // 圧縮ストリームは最初のサンプルと一緒に出力形式の確定を通知することがある。
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !ReadUIVideoFormat(*reader.Get(), format)) {
                return false;
            }
            if (sample) {
                DecodedUIVideoFrame frame;
                if (firstFrame) {
                    firstTimestamp = timestamp;
                    firstFrame = false;
                }
                frame.timestamp = loopStart + (std::max)(timestamp - firstTimestamp, int64_t{0});
                LONGLONG duration = format.frameTicks;
                const bool hasDuration = SUCCEEDED(sample->GetSampleDuration(&duration)) && duration > 0;
                loopEnd = (std::max)(loopEnd, frame.timestamp + (hasDuration ? duration : format.frameTicks));
                if (!ReadUIVideoPixels(*sample.Get(), format, frame)) {
                    return false;
                }
                std::lock_guard lock(m_mutex);
                m_frames.push_back(std::move(frame));
                emptySamples = 0;
            } else if (++emptySamples > MAX_EMPTY_SAMPLES) {
                return false;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                PROPVARIANT beginning{};
                beginning.vt = VT_I8;
                if (loopEnd <= loopStart || FAILED(reader->SetCurrentPosition(GUID_NULL, beginning))) {
                    return false;
                }
                loopStart = loopEnd;
                firstFrame = true;
            }
        }
        return true;
    }

    std::mutex m_mutex; ///< デコード済みキューの所有を移すときだけ保持する。
    std::condition_variable_any m_changed; ///< キューの空きまたは停止をワーカーへ通知する。
    std::deque<DecodedUIVideoFrame> m_frames; ///< 時刻順に保持するデコード済みフレーム。
    VideoClock::time_point m_epoch{}; ///< 初回フレームを表示してからの実時間を測る起点。
    renderer::OwnedResource<renderer::TextureTag> m_texture; ///< 最新フレームを表示する動的テクスチャ。
    bool m_displayed = false; ///< 一度以上アップロードに成功したか。
    std::jthread m_worker; ///< 破棄時は他のメンバーの破棄前に停止して同期するデコーダー。
};
} // namespace

class UIVideoSet {
public:
    uint64_t sceneGeneration = 0; ///< 現在再生しているシーンの世代。
    std::unordered_map<std::string, std::unique_ptr<UIVideoStream>> sources; ///< パスごとに共有するビュー内のストリーム。
};

void UIVideoSetDeleter::operator()(UIVideoSet* set) const
{
    std::unique_ptr<UIVideoSet> owned(set);
}

void BeginUIVideoFrame(UISystemContext& context, uint64_t sceneGeneration, bool playing)
{
    if (!playing || (context.video && context.video->sceneGeneration != sceneGeneration)) {
        context.video.reset();
    }
    if (context.video) {
        for (auto& [path, source] : context.video->sources) {
            if (source) {
                source->seen = false;
            }
        }
    }
    context.videoSceneGeneration = playing ? sceneGeneration : 0;
}

void EndUIVideoFrame(UISystemContext& context)
{
    if (context.video) {
        std::erase_if(context.video->sources, [](const auto& entry) { return !entry.second->seen; });
    }
}

renderer::ResourceHandle<renderer::TextureTag> ResolveUIVideoFrame(
    UISystemContext& context, renderer::ResourceManager& resources, const std::string& path)
{
    if (!context.videoSceneGeneration || path.empty()) {
        return {};
    }
    if (!context.video) {
        context.video.reset(std::make_unique<UIVideoSet>().release());
        context.video->sceneGeneration = context.videoSceneGeneration;
    }
    auto [entry, inserted] = context.video->sources.try_emplace(path);
    if (inserted) {
        const auto absolute = util::FileSystem::PathFromUtf8(asset::AssetManager::ResolveAssetPath(path));
        if (absolute.empty() || absolute.extension() != ".mp4") {
            context.video->sources.erase(entry);
            return {};
        }
        entry->second = std::make_unique<UIVideoStream>(absolute);
    }
    entry->second->seen = true;
    return entry->second->Update(resources);
}
} // namespace fbzz::scene
