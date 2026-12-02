/// @file    SequenceMovieEncoder.cpp
/// @brief   Media Foundation の Sink Writer へ固定刻みの映像を渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#include "SequenceMovieEncoder.hpp"
#include <stb_image.h>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

namespace fbzz::editor {
using Microsoft::WRL::ComPtr;

struct SequenceMovieEncoder::Impl {
    ComPtr<IMFSinkWriter> writer; ///< H.264 を MP4 に格納するエンコーダー。
    DWORD stream = 0; ///< Writer 内で割り当てられた映像ストリームの番号。
    uint32_t width = 0; ///< 入力 PNG の幅 [px]。
    uint32_t height = 0; ///< 入力 PNG の高さ [px]。
    uint32_t fps = 0; ///< 入力と出力で共通のフレームレート。
    uint32_t frame = 0; ///< Writer へ送信済みのフレーム数。
    bool started = false; ///< MFStartup を呼んだ場合に終了時に対にする。
    ~Impl()
    {
        writer.Reset();
        if (started) {
            MFShutdown();
        }
    }
};

SequenceMovieEncoder::SequenceMovieEncoder() = default;
SequenceMovieEncoder::~SequenceMovieEncoder() = default;

bool SequenceMovieEncoder::Open(const std::filesystem::path& path, uint32_t width, uint32_t height, uint32_t fps)
{
    m_impl = std::make_unique<Impl>();
    auto& state = *m_impl;
    state.width = width;
    state.height = height;
    state.fps = fps;
    state.started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
    if (!state.started) {
        return false;
    }

    // 同じ寸法とフレームレートで、圧縮側と非圧縮側のメディア型を作る。
    /// @see https://learn.microsoft.com/en-us/windows/win32/medfound/tutorial--using-the-sink-writer-to-encode-video Using the Sink Writer to Encode Video
    ComPtr<IMFMediaType> compressed;
    ComPtr<IMFMediaType> pixels;
    if (FAILED(MFCreateSinkWriterFromURL(path.c_str(), nullptr, nullptr, &state.writer))
        || FAILED(MFCreateMediaType(&compressed)) || FAILED(MFCreateMediaType(&pixels))) {
        return false;
    }
    for (IMFMediaType* type : {compressed.Get(), pixels.Get()}) {
        if (FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))
            || FAILED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive))
            || FAILED(MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height))
            || FAILED(MFSetAttributeRatio(type, MF_MT_FRAME_RATE, fps, 1))
            || FAILED(MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1))) {
            return false;
        }
    }
    constexpr UINT32 MINIMUM_BITRATE = 2'000'000;
    const UINT32 bitrate = (std::max)(MINIMUM_BITRATE, width * height * fps / 5);
    return SUCCEEDED(compressed->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264))
        && SUCCEEDED(compressed->SetUINT32(MF_MT_AVG_BITRATE, bitrate))
        && SUCCEEDED(pixels->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32))
        && SUCCEEDED(pixels->SetUINT32(MF_MT_DEFAULT_STRIDE, width * 4u))
        && SUCCEEDED(state.writer->AddStream(compressed.Get(), &state.stream))
        && SUCCEEDED(state.writer->SetInputMediaType(state.stream, pixels.Get(), nullptr))
        && SUCCEEDED(state.writer->BeginWriting());
}

bool SequenceMovieEncoder::Append(std::span<const uint8_t> png)
{
    auto& state = *m_impl;
    int width = 0;
    int height = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{
        stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &width, &height, nullptr, STBI_rgb_alpha),
        &stbi_image_free};
    if (!pixels || width != static_cast<int>(state.width) || height != static_cast<int>(state.height)) {
        return false;
    }
    // 最終合成は全画素に不透明色を書く。透明なクリア色が残るフレームは動画に含めない。
    constexpr stbi_uc OPAQUE_ALPHA = 255u;
    const size_t firstAlpha = 3;
    const size_t centerAlpha = (static_cast<size_t>(height / 2) * width + width / 2) * 4u + firstAlpha;
    if (pixels.get()[firstAlpha] != OPAQUE_ALPHA || pixels.get()[centerAlpha] != OPAQUE_ALPHA) {
        return false;
    }

    // 正の MF_MT_DEFAULT_STRIDE に合わせ、PNG と同じ上から下の順で BGRX を格納する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/medfound/image-stride Image Stride
    const DWORD pitch = state.width * 4u;
    const DWORD bytes = pitch * state.height;
    ComPtr<IMFMediaBuffer> buffer;
    BYTE* output = nullptr;
    if (FAILED(MFCreateMemoryBuffer(bytes, &buffer)) || FAILED(buffer->Lock(&output, nullptr, nullptr))) {
        return false;
    }
    for (uint32_t row = 0; row < state.height; ++row) {
        const auto* source = pixels.get() + row * pitch;
        auto* destination = output + row * pitch;
        for (uint32_t column = 0; column < pitch; column += 4) {
            destination[column] = source[column + 2];
            destination[column + 1] = source[column + 1];
            destination[column + 2] = source[column];
            destination[column + 3] = OPAQUE_ALPHA;
        }
    }
    if (FAILED(buffer->Unlock()) || FAILED(buffer->SetCurrentLength(bytes))) {
        return false;
    }

    // 60 FPS など整数除算で割り切れない周期でも、各境界をフレーム番号から計算する。
    constexpr int64_t TICKS_PER_SECOND = 10'000'000;
    const int64_t start = state.frame * TICKS_PER_SECOND / state.fps;
    const int64_t end = (state.frame + 1u) * TICKS_PER_SECOND / state.fps;
    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))
        || FAILED(sample->AddBuffer(buffer.Get()))
        || FAILED(sample->SetSampleTime(start))
        || FAILED(sample->SetSampleDuration(end - start))
        || FAILED(state.writer->WriteSample(state.stream, sample.Get()))) {
        return false;
    }
    ++state.frame;
    return true;
}

bool SequenceMovieEncoder::Finish()
{
    const bool written = SUCCEEDED(m_impl->writer->Finalize());
    m_impl.reset();
    return written;
}
} // namespace fbzz::editor
