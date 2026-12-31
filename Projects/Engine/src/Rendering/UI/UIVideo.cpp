/// @file    UIVideo.cpp
/// @brief   Media Foundation でループ動画をデコードして UI テクスチャを更新する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#include "UIVideo.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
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
/// @note 列挙子は符号付きの値で宣言されているが、IMFSourceReader の関数は DWORD で受け取る。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/mfreadwrite/ne-mfreadwrite-mf_source_reader_constants MF_SOURCE_READER_CONSTANTS enumeration
constexpr DWORD ALL_STREAMS = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS); ///< すべてのストリーム。
constexpr DWORD FIRST_VIDEO_STREAM = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM); ///< 最初の映像ストリーム。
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
    if (FAILED(reader.GetCurrentMediaType(FIRST_VIDEO_STREAM, &type))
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
    if (FAILED(MFCreateAttributes(&attributes, 1))
        || FAILED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE))
        || FAILED(MFCreateSourceReaderFromURL(path.c_str(), attributes.Get(), &reader))
        || FAILED(reader->SetStreamSelection(ALL_STREAMS, FALSE))
        || FAILED(reader->SetStreamSelection(FIRST_VIDEO_STREAM, TRUE))
        || FAILED(MFCreateMediaType(&type))
        || FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))
        || FAILED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32))
        || FAILED(reader->SetCurrentMediaType(FIRST_VIDEO_STREAM, nullptr, type.Get()))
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

/// 1 本の動画ファイルを、専用のデコードスレッド (ワーカー) で読み進め、描画スレッドが時刻に合ったフレームを取り出して UI テクスチャへ上げる仕組み。
/// スレッドの役割分担:
///   ワーカー (m_worker, Decode / ReadLoop): Media Foundation で動画を RGBA8 の画素へ変換し、m_frames のキューへ積む。GPU 資源は触らない。
///   描画スレッド (Update): キューから表示時刻に達したフレームを取り出し、GPU テクスチャを更新する。m_texture / m_displayed / m_epoch を触るのはこのスレッドだけ。
/// 2 つのスレッドが共有するのは m_frames (キュー) だけで、m_mutex で守る。キューには上限 (MAX_DECODED_FRAMES = 3) があり、ワーカーは描画側が消費するまで待つ (先読みしすぎてメモリを使い切らないため)。
/// 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、1 つ以上が書き込みであること。C++ では未定義動作になる。
/// 用語: 偽の起床 (spurious wakeup) とは、通知が無いのに条件変数の待機から戻ってしまうこと。述語 (条件を調べるラムダ) を渡して、戻るたびに条件を確かめ直すことで防ぐ。
class UIVideoStream {
public:
    /// 呼ばれるスレッド: UI の描画を行うスレッド (ResolveUIVideoFrame から)。ここでワーカーを 1 本起動する。
    /// std::jthread は、デストラクターで自動的に stop を要求してから join する C++20 のスレッド。コンストラクターに stop_token を受けるラムダを渡すと、停止要求を受け取れる。
    /// ワーカーは起動した瞬間から m_mutex / m_changed / m_frames を触るので、これらはメンバー宣言で m_worker より前に置いてある (初期化済みのものだけをワーカーが触れる)。m_worker が最後に宣言されているのはこのため。
    /// path はラムダへ値でコピーして渡す。呼び出し元の引数の寿命に依存せず、ワーカーが走る間も有効。
    /// @see https://en.cppreference.com/w/cpp/thread/jthread std::jthread
    explicit UIVideoStream(const std::filesystem::path& path)
        : m_worker([this, path](std::stop_token stop) { Decode(stop, path); }) {}

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag> Update(renderer::ResourceManager& resources)
    {
        // 呼ばれるスレッド: UI の描画を行うスレッドだけ。1 フレームに 1 回、表示すべき最新のフレームを取り出してテクスチャへ上げる。
        // ここで取り出したフレームは、キューから move で受け取った時点で描画スレッドの手元のものになる。ワーカーはもう触らない (渡した側は触らない)。
        DecodedUIVideoFrame current;
        const auto now = VideoClock::now();
        {
            // ここから m_frames (と、それと一緒に更新する m_epoch) を触るのでロックを取る。ワーカーが同時に push_back すると deque の内部が壊れるため。
            // ロックの範囲は、キューの先頭から表示時刻に達したフレームを取り出すところまで。画素のコピー (UpdateRegion) など重い処理は範囲の外で行い、ワーカーを待たせない。
            // 時刻に達したフレームが複数あれば、最後の 1 枚だけを残して古いものは捨てる (遅れたフレームを飛ばして、表示を追いつかせる)。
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
        // 待っているワーカー (ReadLoop の m_changed.wait) を起こす。誰が待つか: ワーカー。誰が起こすか: ここ (描画スレッド)。
        // フレームを取り出してキューに空きができたので、ワーカーは続きをデコードしてよい。ロックを手放したあとに通知するのは、起きたワーカーがすぐロックを取れるようにするため。
        // notify_one なのは、待つのがワーカー 1 本だけだから。通知が遅れても、ワーカーは述語 (size < MAX) を自分で確かめるので、通知の取りこぼしで永久に眠ることは無い。
        m_changed.notify_one();

        // 描画スレッドだけが GPU 資源を触る。初回アップロードに成功するまではポスターを保持する。
        // ここから先はロックの外。m_texture / m_displayed は描画スレッドだけが触る (ワーカーは触らない) ので、ロックは要らない。
        // current は自分の手元のコピーなので、ワーカーが次のフレームを積んでいても影響を受けない。
        if (const auto* texture = resources.Get(m_texture.Get());
            texture && (texture->GetWidth() != current.width || texture->GetHeight() != current.height)) {
            m_texture.Reset({});
            m_displayed = false;
        }
        if (!resources.Get(m_texture.Get())) {
            m_texture.Reset(resources.RenderTargets().CreateDynamicTexture(current.width, current.height, renderer::DynamicTextureFormat::RGBA8));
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

    /// 停止を要求だけして、終了は待たない。呼ばれるスレッド: UI の描画を行うスレッド。
    /// 複数の動画をやめるとき、先に全部へ要求を出してから順に破棄 (join) すると、各ワーカーの ReadSample の完了待ちが重なり、描画スレッドが止まる時間は最も遅い 1 本分で済む。
    /// 1 本ずつ「要求 → join」を繰り返すと、待ち時間が足し算になる。request_stop は何度呼んでも安全 (2 回目以降は何もしない)。
    void RequestStop() { m_worker.request_stop(); }

    bool seen = false; ///< 現在の UI 描画で動画を参照した要素があるか。

private:
    void Decode(std::stop_token stop, const std::filesystem::path& path)
    {
        // 呼ばれるスレッド: m_worker が起動したデコード専用スレッド。ここがワーカーの本体で、スレッドの寿命と同じ長さ走る。
        // COM (Windows の部品呼び出しの仕組み) は、使うスレッドごとに初期化が要る。このスレッドは COINIT_MULTITHREADED (マルチスレッド・アパートメント) で参加し、終わりに CoUninitialize で対にして抜ける。
        // Media Foundation も同じく、使う側が MFStartup / MFShutdown を対で呼ぶ。描画スレッド側の初期化とは独立で、共有しない。
        // stop は停止要求の受け取り口。デストラクターが request_stop すると、ReadLoop が次の確認点で戻り、ここへ戻って後片付けをして終了する。
        // @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex CoInitializeEx
        // @see https://learn.microsoft.com/en-us/windows/win32/api/mfapi/nf-mfapi-mfstartup MFStartup
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            return;
        }
        if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            // 例外の扱い: std::jthread の本体から例外が外へ出ると std::terminate でプロセスごと落ちる (捕まえる側がほかに無い)。
            // メモリ不足 (フレームの確保失敗) や Media Foundation 周りの想定外の例外でゲーム全体を落とさないよう、ここで捕まえて「再生失敗」(ReadLoop が false を返したのと同じ状態) にする。
            // 失敗した動画は、キューが空になったあと最後に表示したフレームを保つだけで、描画スレッドの Update はそのまま動く。
            // reader (ComPtr) は ReadLoop の局所変数なので、例外で抜けても MFShutdown より前に解放される。
            bool succeeded = false;
            try {
                succeeded = ReadLoop(stop, path);
            } catch (...) {
                FBZZ_LOG_WARN("UI video decode threw an exception: %s", util::path_util::ToUtf8(path).c_str());
            }
            if (!succeeded && !stop.stop_requested()) {
                FBZZ_LOG_WARN("UI video playback stopped: %s", util::path_util::ToUtf8(path).c_str());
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

        int64_t loopStart = 0;
        int64_t loopEnd = 0;
        int64_t firstTimestamp = 0;
        bool firstFrame = true;
        unsigned emptySamples = 0;
        // デコードの本体のループ。停止要求が来るまで、1 枚読んでキューへ積むことを繰り返す。
        // 呼ばれるスレッド: ワーカーだけ。reader (Media Foundation のソースリーダー) と format、loopStart などの局所変数はワーカーだけが触るので、ロックは要らない。
        // 共有するのは m_frames だけで、触るときは必ず m_mutex を取る (待つときと積むときの 2 か所)。
        while (!stop.stop_requested()) {
            {
                // 待機: 「キューに空きがある (size < MAX_DECODED_FRAMES)」か「停止が要求された」になるまで眠る。
                // unique_lock にしているのは、待っている間は条件変数がロックを手放し、起きたら取り直すため (lock_guard ではできない)。
                // 述語 (ラムダ) を渡す形なので、通知が無いのに起きる偽の起床や、起きたときにはもう条件が崩れている場合も、条件を確かめ直して眠り直す。述語はロックを取った状態で評価される。
                // condition_variable_any の stop_token 付き wait は、停止要求が来ると自動で起こしてくれる。停止要求は誰かが notify しなくても届くので、停止時にワーカーが眠ったまま取り残されることは無い。
                // 戻り値が false (停止要求で戻った) なら、残りの動画を読まずに return true で抜ける。
                // 起こす側: 描画スレッドの Update (フレームを取り出したとき) と、デストラクターの停止要求。
                // @see https://en.cppreference.com/w/cpp/thread/condition_variable_any/wait std::condition_variable_any::wait (stop_token)
                std::unique_lock lock(m_mutex);
                if (!m_changed.wait(lock, stop, [this] { return m_frames.size() < MAX_DECODED_FRAMES; })) {
                    return true;
                }
            }
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            // ここからはロックの外。ReadSample は動画の読み込みとデコードを行う重い呼び出しで、同期して戻るまで眠る (ブロッキング)。
            // ロックを持ったまま呼ぶと、描画スレッドの Update がロックを取れず UI が止まるので、ロックは手放してある。
            // 注意: この呼び出し中は停止要求を確認できない。デストラクターの join は、ここが戻るまで待つ。
            // 同期モードの ReadSample を、別スレッドから途中で打ち切る手段は無い (Flush も同期の読み取りの完了を待つ)。そのため、停止の早さは「1 回の ReadSample が戻るまで」が下限になる。
            // 代わりに、戻った直後に停止要求を確かめ、重い画素変換 (ReadUIVideoPixels) とキューへの積み込みを省いて、すぐ抜ける。
            // @see https://learn.microsoft.com/en-us/windows/win32/api/mfreadwrite/nf-mfreadwrite-imfsourcereader-flush IMFSourceReader::Flush
            if (FAILED(reader->ReadSample(FIRST_VIDEO_STREAM, 0, nullptr, &flags, &timestamp, &sample))
                || (flags & MF_SOURCE_READERF_ERROR)) {
                return false;
            }
            if (stop.stop_requested()) {
                return true;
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
                // 変換済みのフレームをキューへ積む。画素の変換 (ReadUIVideoPixels) は終わっているので、ロックは push_back だけを囲む短い範囲にしてある。
                // frame は std::move でキューへ渡す。渡した時点から、ワーカーはこの frame に触らない (所有権は m_frames へ移り、取り出すのは描画スレッド)。
                // ここで通知はしない。描画スレッドは通知で起きるのではなく、毎フレーム自分から m_frames を見に来る (ポーリング) ので、積んだことを知らせる必要が無い。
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

    /// m_mutex が守るのは m_frames (と、描画スレッドが同じロックの中で更新する m_epoch)。
    /// 2 つのスレッドが取るロックはこの 1 つだけなので、ロックの取る順序によるデッドロックは起きない。
    std::mutex m_mutex; ///< デコード済みキューの所有を移すときだけ保持する。
    std::condition_variable_any m_changed; ///< キューの空きまたは停止をワーカーへ通知する。
    std::deque<DecodedUIVideoFrame> m_frames; ///< 時刻順に保持するデコード済みフレーム。
    VideoClock::time_point m_epoch{}; ///< 初回フレームを表示してからの実時間を測る起点。
    renderer::OwnedResource<renderer::TextureTag> m_texture; ///< 最新フレームを表示する動的テクスチャ。
    bool m_displayed = false; ///< 一度以上アップロードに成功したか。
    /// メンバーの破棄は宣言と逆順なので、最後に宣言された m_worker が最初に破棄される。デストラクターが stop を要求して join する (終了を待つ) 間、ほかのメンバー (m_mutex・m_changed・m_frames) はまだ生きている。
    /// そのため、ワーカーが破棄済みのメンバーを触ることは無い。join が戻った時点で、ワーカーは完全に終了している。
    /// 停止要求の後に残ったフレームは、そのまま m_frames のデストラクターが破棄する (ワーカーはもう動いていないので競合しない)。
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
    // 呼ばれるスレッド: UI の描画を行うスレッド (context.video をリセット・破棄するとき)。UIVideoSet を破棄すると、中の各 UIVideoStream の jthread が停止して join する。
    // つまり、動画をやめる (シーンが変わる・再生が止まる) とこの呼び出しで、ワーカーの終了を待つ。ReadSample の最中なら、その呼び出しが戻るまで描画スレッドが待たされる点に注意。
    // 待ちを短くするため、破棄の前に全ストリームへ停止要求だけを先に出す。こうすると、全ワーカーが並行して終わりへ向かい、join の待ちは最も遅い 1 本分になる。
    if (set) {
        for (auto& [path, source] : set->sources) {
            if (source) {
                source->RequestStop();
            }
        }
    }
    std::unique_ptr<UIVideoSet> owned(set);
}

void BeginUIVideoFrame(UISystemContext& context, uint64_t sceneGeneration, bool playing)
{
    // 呼ばれるスレッド: UI の描画を行うスレッド (1 フレームの最初)。BeginUIVideoFrame / EndUIVideoFrame / ResolveUIVideoFrame はすべて同じスレッドから呼ばれる前提で、UIVideoSet にロックは無い。
    // 動画の集まり (UIVideoSet) を触るのは描画スレッドだけ。スレッドをまたぐのは、各 UIVideoStream の中の m_frames だけ。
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
        // このフレームで誰にも参照されなかった動画を破棄する。破棄は UIVideoStream のデストラクター (ワーカーの停止と join) を伴う。
        // seen は描画スレッドだけが読み書きする旗なので、atomic ではない。
        // 破棄 (join) の前に、参照されなかった全ストリームへ停止要求を先に出す。こうすると、ワーカーの終了待ちが重ならず並行になり、描画スレッドの停止は最も遅い 1 本分で済む。
        for (auto& [path, source] : context.video->sources) {
            if (!source->seen) {
                source->RequestStop();
            }
        }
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
        const auto absolute = util::path_util::FromUtf8(asset::AssetManager::ResolveAssetPath(path));
        if (absolute.empty() || absolute.extension() != ".mp4") {
            context.video->sources.erase(entry);
            return {};
        }
        // ここで新しいストリームを作ると、デコードのワーカーがその場で起動する。以後このワーカーは描画スレッドと m_frames を介してだけやり取りする。
        entry->second = std::make_unique<UIVideoStream>(absolute);
    }
    entry->second->seen = true;
    return entry->second->Update(resources);
}
} // namespace fbzz::scene
