/// @file    XAudio2Stream.cpp
/// @brief   音声スレッドが 3 個の PCM バッファを循環供給する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include "XAudio2Stream.hpp"
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Logger/Logger.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace fbzz::audio {
XAudio2Stream::~XAudio2Stream()
{
    // ストリーム音声の後始末。呼ばれるスレッド: このオブジェクトを所有するスレッド (通常はメインスレッド)。
    // 共有している相手は、供給スレッド (Run を動かす自前のスレッド) と、XAudio2 の音声スレッド (OnBufferEnd などのコールバックを呼ぶ)。
    // 停止の手順: (1) 停止フラグを立てる、(2) 供給スレッドを起こす、(3) join で終了を待つ、(4) voice を破棄して音声スレッドのコールバックを止める、(5) ハンドルを閉じる。順序を変えると、動いているスレッドが解放済みのものを触る。
    // 停止要求。供給スレッドは毎周回これを読んで抜ける。順序の指定は既定 (seq_cst)。停止は 1 回きりで速度は問題にならず、他のデータの順序に頼らないので、最も単純な指定にしている (後続の SetEvent / join が実際の同期になる)。
    m_stop.store(true);
    // 供給スレッドは WaitForSingleObject(m_wake, INFINITE) で眠っていることがある。イベントを立てて起こし、停止要求を読ませる。
    // イベントは自動リセット型で、立てた後に誰も待っていなくても「立ったまま」残る。先に立てても、スレッドが後から待ちに入ればすぐ戻るので、起こし損ね (lost wakeup) は起きない。
    if (m_wake) {
        SetEvent(m_wake);
    }
    // 供給スレッドの終了を待つ。join が戻れば、スレッドはもう m_buffers や m_voice を触らない。
    if (m_thread.joinable()) {
        m_thread.join();
    }
    // DestroyVoice はコールバック完了を待つ。PCM とイベントの解放はその後。
    // DestroyVoice は、実行中のコールバック (音声スレッドの OnBufferEnd など) の完了を待ってから戻る。これ以降、音声スレッドはこのオブジェクトを呼ばない。
    // だから、コールバックが使う m_wake の解放と、XAudio2 が読んでいる PCM (m_buffers) の解放は、必ずこの後にする。
    if (m_voice) {
        m_voice->DestroyVoice();
    }
    if (m_wake) {
        CloseHandle(m_wake);
    }
    if (m_ready) {
        CloseHandle(m_ready);
    }
}

bool XAudio2Stream::Start(IXAudio2& device, IXAudio2Voice* destination, const std::string& path, bool loop)
{
    // 再生を始める。呼ばれるスレッド: 再生を要求したスレッド (メインスレッド)。
    // ファイルの読み込みと PCM の供給は、専用の供給スレッドで行う。ここでは、形式の取得と最初のブロックの投入が済むまで (または失敗するまで) だけ待つ。
    // 共有するのは m_started・m_voice・m_format で、供給スレッドが書き、このスレッドは m_ready を待った後に読む。
    // Win32 のイベントを 2 つ作る。どちらも自動リセット型 (待ちが 1 回成立すると未通知に戻る)・初期は未通知。
    // m_wake: 供給スレッドを起こす (バッファが空いた・停止要求)。m_ready: 開始の成否を Start に知らせる。
    m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_wake || !m_ready) {
        return false;
    }
    // 供給スレッドを起動する。ラムダは device・destination を参照 / コピーで持つので、device が破棄される前にこのオブジェクトを破棄する (デストラクターが join する) 前提。
    m_thread = std::thread([this, &device, destination, path, loop] { Run(device, destination, path, loop); });
    // 開始時は形式と最初のブロックのみ待つ。残りの I/O はゲームフレームから独立する。
    // 供給スレッドが SetEvent(m_ready) するまで眠る。成功でも失敗でも、スレッドは必ずどこかで m_ready を立てる (Run の各出口を参照) ので、永遠には待たない。
    // SetEvent → Wait の対が同期になり、供給スレッドが m_started などへ書いた値は、ここから先で読める (別の同期は不要)。
    WaitForSingleObject(m_ready, INFINITE);
    return m_started;
}

void XAudio2Stream::OnBufferEnd(void*)
{
    // XAudio2 が 1 つのバッファを再生し終えたときに呼ぶコールバック。呼ばれるスレッド: XAudio2 の音声スレッド (リアルタイムなので重い処理・ロック待ち・メモリ確保をしない)。
    // ここでは供給スレッドを起こすだけ。デコードや I/O は供給スレッドに任せ、音声スレッドを止めない。
    SetEvent(m_wake);
}
void XAudio2Stream::OnVoiceError(void*, HRESULT)
{
    // 音声スレッドが voice のエラーを通知してきたときのコールバック。失敗の印と停止要求を立て、供給スレッドを起こして終わらせる。
    // Failed() を読む別のスレッド (デバイス側) へ、失敗を atomic で伝える。
    m_failed.store(true);
    m_stop.store(true);
    SetEvent(m_wake);
}

void XAudio2Stream::Run(IXAudio2& device, IXAudio2Voice* destination, const std::string& path, bool loop)
{
    // 供給スレッドの本体。呼ばれるスレッド: Start が作った専用スレッド (1 ストリームに 1 本)。
    // 再生が終わるか止められるまで、PCM を 3 つのバッファへ順にデコードして、XAudio2 のキューへ投入し続ける。
    // 共有する相手: Start (メインスレッド) と、XAudio2 の音声スレッド。メインスレッドとの受け渡しは m_ready、音声スレッドとの受け渡しは m_wake と、XAudio2 のキューが担う。
    // このスレッドが TaskSystem のプール外のワーカーであることを統計に登録する。スコープを抜けると登録が外れる (数えるだけで、スケジュールには影響しない)。
    TaskSystem::ExternalWorkerScope workerScope(TaskSystem::ExternalWorkerCategory::Audio);
    // このスレッドで COM を初期化する (メディアの読み込みなどが COM を使うため)。COM はスレッドごとに初期化が要る。
    // 失敗したら、開始失敗を Start へ知らせ (m_ready) てすぐ終わる。Start を永遠に待たせないため、必ず立てる。
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) {
        SetEvent(m_ready);
        return;
    }
    {
        // ファイルのデコーダー。このスレッドだけが使う (他のスレッドと共有しない) ので、ロックは要らない。
        AudioStreamReader reader;
        // 実際の供給処理。途中のどの失敗も return / break でここを抜け、あとの後始末 (m_finished や m_ready) を 1 か所にまとめるため、ラムダに切り出している。
        const auto pump = [&]() {
            // ファイルを開き、最初のブロックを m_buffers[0] へ読む。ここで失敗するか、空なら再生できないので終了する。
            if (!reader.Open(path) || !reader.Read(m_buffers[0]) || m_buffers[0].empty()) {
                return;
            }
            // 形式 (チャンネル数・サンプルレート・ビット数) を保存する。メインスレッドは Start の後でこれを読む (m_ready で同期済み)。
            m_format = reader.Format();
            // XAudio2 へ渡す PCM の形式。nBlockAlign は 1 サンプル時刻ぶんのバイト数 (チャンネル数 × 1 サンプルのバイト数)、nAvgBytesPerSec は 1 秒あたりのバイト数。
            WAVEFORMATEX format{};
            format.wFormatTag = WAVE_FORMAT_PCM;
            format.nChannels = m_format.channels;
            format.nSamplesPerSec = m_format.sampleRate;
            format.wBitsPerSample = m_format.bitsPerSample;
            format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
            format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
            // この voice の出力先 (サブミックス / マスター) を指定する。
            XAUDIO2_SEND_DESCRIPTOR descriptor{0, destination};
            XAUDIO2_VOICE_SENDS sends{1, &descriptor};
            // 再生用の voice を作る。this をコールバックとして渡すので、以後 OnBufferEnd / OnVoiceError が音声スレッドから呼ばれる。
            // USEFILTER は音量とは別に、ローパス等のフィルターを voice で使えるようにする指定。
            if (FAILED(device.CreateSourceVoice(&m_voice, &format, XAUDIO2_VOICE_USEFILTER,
                       XAUDIO2_MAX_FREQ_RATIO, this, &sends))) {
                return;
            }
            // 次に使うバッファ (0〜2)。3 本を順に使い回す。
            size_t index = 0;
            // 供給ループ。停止要求が立つまで、キューが空くのを待ってはデコードして投入する。
            while (!m_stop.load()) {
                XAUDIO2_VOICE_STATE state{};
                // XAudio2 のキューに積まれているバッファ数を読む。NOSAMPLESPLAYED は再生位置の計算を省いて軽くする指定。
                m_voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
                // 3 本とも再生待ちなら、空いているバッファが無い。XAudio2 が読んでいる最中の PCM を上書きするとノイズになるので、1 本消費されるまで待つ。
                // 待つ相手は OnBufferEnd (音声スレッド) の SetEvent。起きたら、条件 (BuffersQueued) を必ず見直す: イベントは複数の通知が 1 つにまとまったり、停止要求のために立ったりするので、起きた = 空いた、とは限らないため。
                if (state.BuffersQueued >= 3) {
                    WaitForSingleObject(m_wake, INFINITE);
                    continue;
                }
                // バッファの所有権: キューへ投入する前はこのスレッドだけが書ける。投入後 (BuffersQueued に数えられている間) は XAudio2 が読むので触らない。次に同じ index を使うのは、必ず 3 本のキューが 1 本以上空いた (= 最も古いバッファが再生済みになった) 後。
                auto& pcm = m_buffers[index];
                // 最初の 1 本はすでに読んである (開始時に形式のために読んだ) ので、2 本目以降だけ読む。
                if (m_started) {
                    if (!reader.Read(pcm)) {
                        FBZZ_LOG_ERROR("Audio stream decode failed: %s", path.c_str());
                        break;
                    }
                    // 読み終えた。ループ再生なら先頭へ戻して読み直し、そうでなければ供給を終える。
                    if (pcm.empty()) {
                        if (!loop) {
                            break;
                        }
                        if (!reader.Rewind() || !reader.Read(pcm) || pcm.empty()) {
                            break;
                        }
                    }
                }
                // XAudio2 へ渡すバッファの説明。PCM 本体はコピーされず、pAudioData がこちらのバッファを指す (だから投入後に触れない)。
                XAUDIO2_BUFFER buffer{};
                buffer.AudioBytes = static_cast<UINT32>(pcm.size());
                buffer.pAudioData = pcm.data();
                /// @see https://learn.microsoft.com/en-us/windows/win32/xaudio2/how-to--stream-a-sound-from-disk 消費完了後だけ循環バッファを再利用する。
                // 再生キューへ末尾に追加する。
                if (FAILED(m_voice->SubmitSourceBuffer(&buffer))) {
                    break;
                }
                // 最初のバッファを投入できたので再生を開始し、Start (メインスレッド) へ成功を知らせる。m_started を書いてから SetEvent するので、Start が起きたときは必ず true が見える。
                if (!m_started) {
                    if (FAILED(m_voice->Start())) {
                        break;
                    }
                    m_started = true;
                    SetEvent(m_ready);
                }
                index = (index + 1) % 3;
            }
        };
        // 供給の本体を実行する。戻ったら再生を始められなかった・終端に達した・停止要求のいずれか。
        pump();
        // 供給が終わった印。Finished() を別のスレッドが読むための atomic。注意: キューに残ったバッファはまだ再生中のことがあり、「供給の終了」であって「音が鳴り終わった」ではない。
        m_finished.store(true);
        // 開始に成功しないまま抜けたとき (ファイルが開けない・デコード失敗など) は、Start が永遠に待たないよう、必ずここで m_ready を立てる。
        if (!m_started) {
            FBZZ_LOG_ERROR("Audio stream could not start: %s", path.c_str());
            SetEvent(m_ready);
        }
    }
    // COM の初期化を対で解除する (スコープ内の reader などを先に破棄するため、波括弧を閉じた後に呼んでいる)。
    CoUninitialize();
}
}
