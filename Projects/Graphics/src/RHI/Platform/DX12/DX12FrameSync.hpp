/// @file    DX12FrameSync.hpp
/// @brief   DirectX 12 の描画・コンピュートキュー、フレームのフェンス同期、コマンドリストの記録段階、遅延解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <array>
#include <cstdint>
#include <d3d12.h>
#include <memory>
#include <string_view>
#include <vector>
#include <wrl/client.h>
#include "Commands/DX12PassMarkers.hpp"
#include "Commands/DX12PixEventStack.hpp"
#include "Commands/DX12UploadArena.hpp"

namespace fbzz::renderer {

/// @brief フレームの途中で DIRECT リストを割るときに呼ばれる受け口。
/// @note GPU の時刻は同じリストの中でしか比べられないため、GPU 計測が各リストの先頭と末尾に時刻を記録するのに使う。
class IGraphicsListObserver {
public:
    virtual ~IGraphicsListObserver() = default;
    /// @brief 今のリストを Close する直前に呼ばれる。リストへまだ命令を積める。
    virtual void OnGraphicsListClosing() = 0;
    /// @brief 続きを記録するリストの Reset に成功した直後に呼ばれる。
    virtual void OnGraphicsListReopened() = 0;
};

/// @brief GPU の仕事の「提出と完了」を一箇所で管理する。フレームの進行と資源の寿命を結ぶフェンスの持ち主。
/// @note DX12Context の部品の 1 つ。持つもの:
/// @note       DIRECT キューと、フレーム用コマンドリスト・アロケーター (FRAME_COUNT 個)、描画フェンスと同期専用フェンス。
/// @note       コンピュートキュー・コンピュートリスト・コンピュートフェンス (非同期コンピュート)。
/// @note       記録段階 (RecordingPhase)、遅延解放の台帳、PIX イベントのスタックと同じ区間の目印、パイプライン状態の世代。
/// @note PIX イベントをここに置く理由: 開閉の可否が「どのリストが記録中か」(記録段階) とリストの Reset 成功で決まり、
/// @note       SplitGraphicsList がリストの Reset と同じ箇所でスコープを閉じ開きするため、別クラスへ出すと
/// @note       記録段階とリストを両方参照する逆向きの依存になる。
/// @note コピーキューは持たない (DX12UploadQueue)。スワップチェーン・記述子ヒープも持たない。
/// @note 描画スレッド専用。
class DX12FrameSync final {
public:
    static constexpr uint32_t FRAME_COUNT = 2;  ///< 同時に飛ばせるフレーム数 (フレームインフライト数)。
    static_assert(FRAME_COUNT == DX12UploadArena::FRAME_COUNT);

    /// @brief コマンドリストの記録先。
    enum class RecordingPhase {
        IDLE, ///< フレームが開いていない。
        GRAPHICS, ///< DIRECT リストを記録中。
        ASYNC_COMPUTE, ///< コンピュートリストを記録中。
        FAILED, ///< フレームを中断した。再初期化まで記録を再開しない。
    };

    /// @note Shutdown を呼ばなくても、イベントハンドルを閉じる。
    FBZZ_GRAPHICS_API ~DX12FrameSync();

    /// @brief DIRECT キュー・フレーム用リスト・フェンス・コンピュートキューを作る。
    /// @param[in] device 作成に使うデバイス。借用し、Shutdown まで生存していること。
    /// @return 必須のもの (DIRECT キュー・リスト・フェンス) をすべて作れたら true。コンピュートキューの失敗は縮退で true。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device);
    /// @brief 記録済みの仕事の完了後に、キュー・リスト・フェンス・遅延解放の台帳を解放する。冪等。
    /// @pre 呼び出し側 (DX12Context) が Flush 済みで、他の部品が自分の GPU 資源を手放していること。
    FBZZ_GRAPHICS_API void Shutdown();
    /// @return DIRECT キューを作成済みか。
    [[nodiscard]] bool HasCommandQueue() const { return m_commandQueue != nullptr; }

    /// @name フレームの開始・終了 (DX12Context が他の部品と順序を組んで呼ぶ)
    /// @{
    /// @brief フレームを開始できる状態か。
    [[nodiscard]] bool IsIdle() const { return m_recordingPhase == RecordingPhase::IDLE; }
    /// @brief 現在のスロットの前回の提出が GPU で終わるまで待つ。
    [[nodiscard]] FBZZ_GRAPHICS_API bool WaitForFrameSlot();
    /// @brief アロケーターと DIRECT リストを Reset し、フレーム内の状態を初期化する。
    /// @return Reset に失敗したら false。
    /// @pre WaitForFrameSlot が成功し、完了済みの遅延解放を回収済みであること。
    [[nodiscard]] FBZZ_GRAPHICS_API bool BeginRecording();
    /// @brief 描画の記録を始めたことにし、PIX の論理スコープを開き直す。
    FBZZ_GRAPHICS_API void EnterGraphicsPhase();
    /// @brief DIRECT リストを閉じて提出し、フレームの描画フェンスを Signal する。
    /// @return Signal に成功したフェンス値。閉じる・Signal の失敗では記録を中断 (FAILED) して 0。
    /// @note Query Resolve を含む最後の描画提出の値になる。成功したら記録段階は IDLE へ戻る。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t SubmitFrame();
    /// @brief コンピュートの記録が閉じていないままフレームが終わった場合の後始末。記録を中断し、積んだ待機をフェンスで回収する。
    FBZZ_GRAPHICS_API void AbortUnfinishedCompute();
    /// @brief 次のフレームスロットへ進む。
    void AdvanceFrame() { m_frameIndex = (m_frameIndex + 1) % FRAME_COUNT; }
    /// @brief 開いている PIX の論理スコープを閉じて捨てる。リストを手放す前に呼ぶ。
    FBZZ_GRAPHICS_API void DiscardPixEvents();
    /// @}

    /// @name 提出と待機
    /// @{
    /// @brief 提出済みの仕事の完了を待つ。失敗したフレームでも投入済みのコンピュートを回収する。
    FBZZ_GRAPHICS_API void Flush();
    /// @brief Flush の結果を返す版。描画キューに投入済みの仕事を待ち、資源を再利用できるかを返す。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TryFlush();
    /// @brief 提出済みの DIRECT キューの処理を待つ。記録中のフレームに予約した退役フェンス値は完了させない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Fences: one progress timeline per fence.
    [[nodiscard]] FBZZ_GRAPHICS_API bool WaitForSynchronousQueue();
    /// @brief 次に使うフェンス値を 1 つ消費して DIRECT キューへ Signal する (フレーム外の転送の退役用)。
    /// @param[out] outValue 消費した値。Signal に失敗しても設定する (呼び出し側が資源を保持するため)。
    /// @param[in] operation 失敗ログに出す操作名。
    /// @return Signal に成功したら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool SignalNextFence(uint64_t& outValue, const char* operation);
    /// @return 次の Signal に使うフェンス値。記録中のフレームの資源はこの値の通過まで GPU が読み得る。
    [[nodiscard]] uint64_t GetPendingFenceValue() const { return m_nextFenceValue; }
    /// @return 資源の解放を許すフェンス値。フレーム記録中は次に Signal される値、フレーム外は最後に Signal 済みの値。
    /// @note DeferRelease と bindless 枠の返却が同じ寿命規則を共有するための値。
    [[nodiscard]] uint64_t GetRetirementFenceValue() const
    {
        if (IsFrameOpen()) {
            return m_nextFenceValue;
        }
        return m_nextFenceValue > 0 ? m_nextFenceValue - 1 : 0;
    }
    [[nodiscard]] uint64_t GetCompletedFenceValue() const { return m_fence ? m_fence->GetCompletedValue() : 0; }
    [[nodiscard]] uint32_t GetFrameIndex() const { return m_frameIndex; }
    /// @}

    /// @name 遅延解放
    /// @{
    /// @brief リソースを、GPU が参照し終える描画フェンスの通過まで保持する。
    /// @param[in,out] resource 所有権を渡す資源。空にする。
    FBZZ_GRAPHICS_API void DeferRelease(Microsoft::WRL::ComPtr<ID3D12Resource>& resource);
    /// @brief ヒープ (配置リソースの置き場) を、GPU が参照し終える描画フェンスの通過まで保持する。
    /// @param[in,out] heap 所有権を渡すヒープ。空にする。
    FBZZ_GRAPHICS_API void DeferRelease(Microsoft::WRL::ComPtr<ID3D12Heap>& heap);
    /// @brief 描画フェンスを通過した遅延解放を回収する。
    FBZZ_GRAPHICS_API void CollectDeferredReleases();
    /// @}

    /// @name キューとリストの参照
    /// @{
    [[nodiscard]] ID3D12CommandQueue* GetCommandQueue() const { return m_commandQueue.Get(); }
    [[nodiscard]] ID3D12CommandQueue* GetComputeCommandQueue() const { return m_computeQueue.Get(); }
    [[nodiscard]] ID3D12Fence* GetFrameRetirementFence() const { return m_fence.Get(); }
    [[nodiscard]] ID3D12GraphicsCommandList* GetCommandList() const { return m_commandList.Get(); }
    /// @note GPU timestamp の区間が同一 DIRECT command list 内にあるか検証する Reset 世代。
    [[nodiscard]] uint64_t GetGraphicsCommandListSerial() const { return m_graphicsCommandListSerial; }
    /// @brief DIRECT リストを割る前後の通知先を設定する。
    /// @param[in] observer 借用する通知先。解除するまで生存していること。nullptr で解除する。
    void SetGraphicsListObserver(IGraphicsListObserver* observer) { m_graphicsListObserver = observer; }
    /// @}

    /// @name 記録段階
    /// @{
    [[nodiscard]] bool IsFailed() const { return m_recordingPhase == RecordingPhase::FAILED; }
    [[nodiscard]] bool IsComputeListOpen() const { return m_recordingPhase == RecordingPhase::ASYNC_COMPUTE; }
    [[nodiscard]] bool IsFrameOpen() const
    {
        return m_recordingPhase == RecordingPhase::GRAPHICS || IsComputeListOpen();
    }
    /// @}

    /// @name 非同期コンピュート
    /// @see Docs/design/async-compute.md
    /// @{
    /// @brief コンピュートキューが使えるか。作れない機械や無効化した構成では false。
    [[nodiscard]] bool SupportsAsyncCompute() const { return m_computeQueue && m_useAsyncCompute; }
    void SetUseAsyncCompute(bool enabled) { m_useAsyncCompute = enabled; }

    /// @brief 記録中の描画リストをここで閉じて投入し、同じアロケーターで開き直す。
    /// @return 投入した仕事が終わると通過する描画フェンスの値。割れなければ 0。
    /// @pre フレームが開いていること。
    /// @warning Reset でパイプライン状態が全部落ちる。呼び出し側は描画先・ビューポート・
    /// @note          ルート引数の記憶を捨て直すこと (DX12RootBindingCache)。
    /// @note アロケーターはフレーム末まで Reset しない。投入済みリストが参照する記録メモリを
    /// @note       生かしたまま、同じアロケーターへ追記していく。
    FBZZ_GRAPHICS_API uint64_t SplitGraphicsList();

    /// @brief コンピュートリストを開く。waitGraphicsFenceValue まで描画キューを待ってから走る。
    /// @return 記録先。使えないときは nullptr (呼び出し側は描画キューのまま続けてよい)。
    FBZZ_GRAPHICS_API ID3D12GraphicsCommandList* BeginComputeList(uint64_t waitGraphicsFenceValue);

    /// @brief コンピュートリストを閉じて投入し、コンピュートのフェンスを進める。描画キューはまだ待たない。
    /// @note 結果を使う描画の前に WaitForSubmittedCompute を呼ぶ。呼ばなくても、フレームの提出 (SubmitFrame) が描画フェンスの前で待つ。
    FBZZ_GRAPHICS_API void EndComputeList();
    /// @brief 提出済みのコンピュートの完了を、描画キューに待たせる。ここまでの描画は先に投入し、待たずに走らせる。
    /// @return 待つものが無いか、待ちを積めたら true。投入や待ちに失敗したら記録を中断して false。
    /// @warning 描画の列を割るので、Reset でパイプライン状態が全部落ちる (SplitGraphicsList と同じ後始末が要る)。
    [[nodiscard]] FBZZ_GRAPHICS_API bool WaitForSubmittedCompute();
    [[nodiscard]] ID3D12GraphicsCommandList* GetComputeList() const { return m_computeList.Get(); }
    /// @}

    /// @name 共有コマンドリストのパイプライン状態の世代
    /// @{
    /// @note フレーム用コマンドリストは DX12Renderer 以外 (ImGui/IblBaker) も記録に使い、そこで
    /// @note       ルートシグネチャ・PSO・ディスクリプタヒープを勝手に差し替える。DX12Renderer::Submit
    /// @note       (DX12RootBindingCache) は「直前に何を束縛したか」を覚えて冗長設定を弾くため、外部が状態を触ったら
    /// @note       この世代を上げて知らせる契約にする (ルートシグネチャの再設定は全ルート引数を無効化するため、
    /// @note       黙って踏むと描画が壊れる)。
    /// @note 外部記録は描画先を追跡できないため、バックバッファへの書き込みも保守的に扱う。
    void MarkPipelineStateDirty()
    {
        ++m_pipelineStateGeneration;
        MarkBackBufferWritten();
    }
    [[nodiscard]] uint64_t GetPipelineStateGeneration() const { return m_pipelineStateGeneration; }
    /// @brief このフレームの記録がバックバッファへ書いた (かもしれない) ことを記録する。画面外出力で Present を省く判断に使う。
    void MarkBackBufferWritten() { m_backBufferWritten = true; }
    [[nodiscard]] bool WasBackBufferWritten() const { return m_backBufferWritten; }
    /// @}

    /// @name PIX イベント
    /// @{
    /// @note 各スコープは記録中のリストに属する。分割後の Reset が成功したときだけ開き直す。
    /// @note 同じ場所で GPU に目印も書かせる (DX12PassMarkers)。GPU が落ちたとき、ここで付けた名前がログに出る。
    /// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ Official SDK GPU event overloads.
    /// @return 終了に使うトークン。記録中でないリストでは 0。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t BeginPixEvent(ID3D12GraphicsCommandList* commands,
        std::string_view name, uint64_t color = 0xff4d9de0u);
    FBZZ_GRAPHICS_API void EndPixEvent(ID3D12GraphicsCommandList* commands, uint64_t token);
    /// @}

private:
    /// @brief フレームスロットごとの記録メモリと、そのスロットで最後に Signal できたフェンス値。
    struct FrameResource {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator; ///< このスロットの DIRECT リストの記録メモリ。
        uint64_t fenceValue = 0; ///< このスロットで最後に Signal できた描画フェンス値。
    };
    /// @brief フェンス通過まで解放を保留しているリソース。
    struct DeferredResource {
        Microsoft::WRL::ComPtr<ID3D12Pageable> resource; ///< 保留中の資源またはヒープ (どちらも ID3D12Pageable)。
        uint64_t fenceValue = 0; ///< この値を描画フェンスが通過したら解放してよい。
    };

    /// @brief 現在のスロットに、描画キューの投入とキュー間待機を含むフェンスを記録する。
    /// @return Signal に成功したフェンス値。失敗時は既存の値を保ち 0 を返す。
    [[nodiscard]] uint64_t SignalFrameFence();
    /// @brief 投入済みのコンピュートの完了を、描画キューに待たせる (これ以降に投入する描画と描画フェンスが待つ)。
    /// @return 未同期の投入がないか、描画キューに待機を積めた場合は true。
    [[nodiscard]] bool JoinSubmittedCompute();
    /// @brief 破棄するリストの資源状態を次のフレームで使わないよう、記録を停止する。
    void AbortFrameRecording();
    /// @brief 描画フェンスが指定値に到達したことを確認する。
    /// @param[in] value Signal に成功した値。0 はこのスロットに投入がないことを表す。
    /// @return デバイスが有効で、待機が完了した場合は true。
    [[nodiscard]] bool WaitForFence(uint64_t value);
    /// @brief コンピュートキュー・フェンス・リストを作る。作れなければ縮退 (コンピュートなし) にする。
    void CreateComputeQueue();

    ID3D12Device* m_device = nullptr; ///< 借用したデバイス。所有は DX12Context。
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_commandQueue; ///< 描画 (DIRECT) キュー。スワップチェーンとコピー後の遷移もここへ提出する。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_commandList; ///< フレーム用の DIRECT リスト。ImGui・ベイカーも記録に使う。
    Microsoft::WRL::ComPtr<ID3D12Fence> m_fence; ///< 描画フェンス。フレームの退役と資源の遅延解放の基準。
    /// @note アップロード待機では、未提出フレームの DeferRelease 用に予約したフェンス値を通知しない。
    Microsoft::WRL::ComPtr<ID3D12Fence> m_synchronousFence; ///< 同期待機専用のフェンス。
    std::array<FrameResource, FRAME_COUNT> m_frames; ///< フレームスロットごとの記録メモリ。
    HANDLE m_fenceEvent = nullptr; ///< 描画フェンスの待機に使うイベント。
    HANDLE m_synchronousFenceEvent = nullptr; ///< 同期専用フェンスの待機に使うイベント。
    uint64_t m_nextFenceValue = 1; ///< 次に Signal する描画フェンス値。
    uint64_t m_nextSynchronousFenceValue = 1; ///< 次に Signal する同期専用フェンス値。
    uint32_t m_frameIndex = 0; ///< 記録中 (または次に記録する) フレームスロット。
    /// @note 画面空間 Compute をジオメトリ描画と重ねるためのキュー。作れない機械では null。
    /// @see Docs/design/async-compute.md
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_computeQueue; ///< コンピュートキュー。作れなければ null。
    Microsoft::WRL::ComPtr<ID3D12Fence> m_computeFence; ///< コンピュートキューの完了を描画キューへ伝えるフェンス。
    /// @note フレームごとのコンピュート用アロケーター。Reset は BeginFrame で 1 回だけ行う。
    /// @note 区間ごとに Reset すると、同じフレームで先に投入した区間の記録メモリを踏む。
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, FRAME_COUNT> m_computeAllocators; ///< フレームスロットごとのコンピュート用アロケーター。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_computeList; ///< コンピュートキュー用のリスト。
    uint64_t m_nextComputeFenceValue = 1; ///< 次に Signal するコンピュートフェンス値。
    uint64_t m_pendingComputeFenceValue = 0; ///< 最後に投入したコンピュートの完了で進むフェンス値。描画キューがまだ待っていなければ JoinSubmittedCompute がこれを待つ。
    /// @note 機械が持っているか (作れたか + 強制停止していないか)。«使うか» は RenderSettings。
    bool m_useAsyncCompute = true; ///< 非同期 Compute を使える状態か。
    RecordingPhase m_recordingPhase = RecordingPhase::IDLE; ///< 次の記録先。中断後は再初期化まで FAILED を保つ。
    bool m_computeSubmissionPending = false; ///< 投入済みで、描画キューに完了待機を積めていないコンピュートがあるか (区間の後、結果を使う描画の前まで true)。
    bool m_backBufferWritten = false; ///< このフレームの記録がバックバッファへ書いたか。BeginRecording で false に戻る。
    DX12PixEventStack m_graphicsPixEvents; ///< DIRECT リスト側の PIX の論理スコープ。
    DX12PixEventStack m_computePixEvents; ///< コンピュートリスト側の PIX の論理スコープ。
    DX12PassMarkers m_graphicsMarkers; ///< DIRECT リストのスコープの始まりと終わりを GPU に書かせる目印。
    DX12PassMarkers m_computeMarkers; ///< コンピュートリストのスコープの始まりと終わりを GPU に書かせる目印。
    IGraphicsListObserver* m_graphicsListObserver = nullptr; ///< DIRECT リストを割る前後の通知先。借用。無ければ nullptr。
    uint64_t m_graphicsCommandListSerial = 0; ///< DIRECT リストを Reset するたびに進める世代。
    uint64_t m_pipelineStateGeneration = 0; ///< 外部記録がパイプライン状態を触るたびに進める世代。
    std::vector<DeferredResource> m_deferredResources; ///< フェンス通過待ちの資源。
};

/// @note コンテキストのトークンで管理し、リスト分割、Reset 失敗、Shutdown 時にスコープを安全に閉じられるようにする。
class DX12ScopedPixEvent final {
public:
    DX12ScopedPixEvent(DX12FrameSync& frameSync, ID3D12GraphicsCommandList* commands,
        std::string_view name, uint64_t color = 0xff4d9de0u)
        : m_frameSync(frameSync), m_commands(commands), m_token(frameSync.BeginPixEvent(commands, name, color)) {}
    ~DX12ScopedPixEvent() { m_frameSync.EndPixEvent(m_commands, m_token); }
    DX12ScopedPixEvent(const DX12ScopedPixEvent&) = delete;
    DX12ScopedPixEvent& operator=(const DX12ScopedPixEvent&) = delete;
private:
    DX12FrameSync& m_frameSync; ///< スコープを開閉する記録元。
    ID3D12GraphicsCommandList* m_commands = nullptr; ///< スコープを記録するリスト。nullptr ならイベントなし。
    uint64_t m_token = 0; ///< 終了に使うトークン。0 は開けなかったことを表す。
};

} // namespace fbzz::renderer
