/// @file    DX12StateTracker.hpp
/// @brief   DirectX 12 リソース状態を追跡し、バリアを溜めてまとめて記録する。描画グラフが計画したバリアもここから出す。
/// @author  Hasegawa Jin
/// @date    2026-07-15
///
/// @note 状態の決め方は 2 通り。グラフの資源は計画の並び (QueueGraph*)、グラフの外の資源 (UI・ImGui・アップロード・グラフの外のパス) は束縛のたび (QueueTransition)。
/// @note グラフが状態を決めている資源 («保持中») には、束縛のときの自動の遷移を出さない。計画と食い違う束縛は申告漏れとして数え、保持を外してから遷移する。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>

#include <cstdint>
#include <d3d12.h>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {

class DX12StateTracker final {
public:
    /// @brief リソースを追跡対象に加える。
    /// @param[in] resource 追跡する資源。
    /// @param[in] initialState 登録時点のリソース状態。
    FBZZ_GRAPHICS_API void Register(ID3D12Resource* resource, D3D12_RESOURCE_STATES initialState);
    /// @brief リソースを追跡対象から外す。
    /// @param[in] resource 外す資源。
    FBZZ_GRAPHICS_API void Remove(ID3D12Resource* resource);

    /// @note フレーム外の読み戻しは、現在の状態から遷移して同じ状態に復帰する。
    /// @note グラフが Enhanced Barriers のレイアウトで持っている資源は、同じ使い方の従来の状態を返す。
    [[nodiscard]] bool ReadState(ID3D12Resource* resource, D3D12_RESOURCE_STATES& state) const
    {
        const auto found = m_states.find(resource);
        if (found == m_states.end()) {
            return false;
        }
        state = found->second;
        return true;
    }

    /// @brief Enhanced Barriers でグラフのバリアを出すかを決める。デバイスを作った直後に 1 回呼ぶ。
    /// @param[in] enabled true なら ID3D12GraphicsCommandList7::Barrier、false なら従来の ResourceBarrier。
    void SetEnhancedBarriers(bool enabled) { m_enhanced = enabled; }

    /// @note 単発の遷移。QueueTransition + FlushBarriers を即座に行う (1 リソース = 1 ResourceBarrier 呼び出し)。
    FBZZ_GRAPHICS_API void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                    D3D12_RESOURCE_STATES requiredState);

    /// @brief 束縛が求める状態へ切り替える遷移を溜める (グラフの外の判断)。
    /// @param[in] resource 束縛する資源。
    /// @param[in] requiredState 束縛が求める状態。
    /// @note グラフが保持中の資源は、計画の状態で使えれば何も溜めない。計画が書く使い方で保持した資源 (そのパスが書く資源) は、パスの中の読み書きの切り替えとして遷移する。
    /// @note それ以外で使えなければ申告漏れとして数え、保持を外してから遷移する。
    /// @note Submit/Dispatch/SetRenderTarget はバインド地点ごとに複数リソースを遷移させるが、
    /// @note       1 件ずつ発行すると draw/dispatch 回数分の API 呼び出しが積み重なるため、FlushBarriers でまとめて出す。
    FBZZ_GRAPHICS_API void QueueTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES requiredState);
    /// @brief 保留中のバリアをコマンドリストへ発行して空にする。グラフの外のバリアとして数える。
    /// @param[in,out] commands 発行先のコマンドリスト。
    FBZZ_GRAPHICS_API void FlushBarriers(ID3D12GraphicsCommandList* commands);

    /// @brief Dispatch が書いた資源へ UAV バリアを 1 回の呼び出しで記録する。次の Dispatch が書き終わる前に読まないように待たせる。
    /// @param[in,out] commands 発行先のコマンドリスト。
    /// @param[in] writtenResources UAV として書いた資源。
    /// @note グラフが Enhanced Barriers のレイアウトで持っているテクスチャには、同じ意味の Enhanced Barrier を出す (同じ資源に従来のバリアを混ぜない)。
    FBZZ_GRAPHICS_API void RecordUavBarriers(ID3D12GraphicsCommandList* commands, std::span<ID3D12Resource* const> writtenResources);

    /// @brief 追跡中のリソースをすべて COMMON へ移す遷移を溜める。グラフの保持もすべて外す。
    /// @note 非同期コンピュート区間へ入る前に、描画キュー側で呼ぶ。COMPUTE キューは
    /// @note       PIXEL_SHADER_RESOURCE / RENDER_TARGET / DEPTH_* を扱えず、その状態のまま渡すと
    /// @note       コンピュート側で遷移も使用もできない。COMMON はどのキューでも合法で、そこからなら
    /// @note       UNORDERED_ACCESS / NON_PIXEL_SHADER_RESOURCE へ自由に移せる。
    /// @note 「区間が触るリソースだけ」を宣言させないのは、宣言漏れが «たまに壊れる» 形でしか
    /// @note       現れず、絵から原因に辿りつけないため。
    /// @see Docs/design/async-compute.md §3
    FBZZ_GRAPHICS_API void QueueTransitionAllToCommon();

    /// @brief ヒープへ置いた資源を、追跡対象へ «未活性» で加える。最初の QueueGraphAliasing までは、バリアも状態の変更も出さない。
    /// @param[in] resource 置いた資源。
    /// @param[in] heap 置いたヒープ。
    /// @param[in] offset ヒープ先頭からの位置 [byte]。
    /// @param[in] sizeBytes 資源が使う範囲の大きさ [byte]。
    /// @note 活性かどうかを持つのは、同じ領域を使う別の資源が使われているあいだ、こちらへバリアを出してはならないため (QueueTransitionAllToCommon が見る)。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
    FBZZ_GRAPHICS_API void RegisterPlaced(ID3D12Resource* resource, ID3D12Heap* heap, uint64_t offset, uint64_t sizeBytes);

    /// @name 描画グラフが計画したバリア
    /// @{
    /// @brief ヒープへ置いた資源の領域を、前の持ち主から引き継ぐ (aliasing)。同じ領域の他の資源は未活性になる。
    /// @param[in] resource 引き継ぐ資源。RegisterPlaced していない資源 (通常の確保へ倒れたもの) には何もしない。
    /// @note 引き継いだ直後の中身は未定義。続く QueueGraphTransition が UNDEFINED から最初の使い方へ切り替える。
    FBZZ_GRAPHICS_API void QueueGraphAliasing(ID3D12Resource* resource);
    /// @brief 資源をグラフの計画の使い方へ切り替え、保持中にする。
    /// @param[in] resource 対象の面の資源。
    /// @param[in] plane 色か深度か。
    /// @param[in] after 切り替えた後の使い方。
    /// @param[in] discard 中身を捨てて初期化するか (領域を引き継いだ描画先・深度の最初の使用)。
    /// @note 前の状態は計画ではなく、ここで追っている実際の状態から取る (非同期コンピュートやグラフ外の読み戻しが間に入っても正しく切り替える)。
    /// @note Enhanced Barriers は、資源が UNDEFINED (領域を引き継いだ直後) か Enhanced のレイアウトにあるときだけ使う。従来の状態にある資源 (取り込んだ資源) は従来のバリアで切り替え、同じ資源にバリアの種類を混ぜない。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#interop-with-legacy-resourcebarrier D3D12 Enhanced Barriers: Interop with legacy ResourceBarrier
    FBZZ_GRAPHICS_API void QueueGraphTransition(ID3D12Resource* resource, GraphResourcePlane plane, GraphResourceUse after,
        bool discard);
    /// @brief グラフの保持を外し、グラフの外へ返す。Enhanced Barriers のレイアウトで持っていた資源は COMMON へ戻す。
    /// @param[in] resource 対象の面の資源。
    FBZZ_GRAPHICS_API void QueueGraphRelease(ID3D12Resource* resource);
    /// @brief 加速構造の構築の完了を、後の読みに待たせる同期を 1 本溜める。Enhanced Barriers では全体の同期、従来のバリアでは資源を指さない UAV バリア。
    FBZZ_GRAPHICS_API void QueueAccelerationStructureSync();
    /// @brief 溜めたグラフのバリアを発行する。グラフのバリアとして数える。
    /// @param[in,out] commands 発行先のコマンドリスト。
    FBZZ_GRAPHICS_API void FlushGraphBarriers(ID3D12GraphicsCommandList* commands);
    /// @}

    /// @brief フレームのバリアの数を 0 に戻す。フレームの開始に呼ぶ。
    void ResetFrameStats() { m_stats = GpuBarrierStats{true, m_enhanced}; }
    /// @brief このフレームに出したバリアの数。
    [[nodiscard]] const GpuBarrierStats& GetFrameStats() const { return m_stats; }

    /// @brief 追跡中の状態と保留中のバリアをすべて消す。
    FBZZ_GRAPHICS_API void Clear();

private:
    /// @brief ヒープへ置いた資源の位置と、いま使える状態か。
    struct PlacedInfo {
        ID3D12Heap* heap = nullptr; ///< 置いたヒープ。
        uint64_t begin = 0; ///< 使う範囲の先頭 [byte]。
        uint64_t end = 0; ///< 使う範囲の末尾 (含まない) [byte]。
        bool active = false; ///< 使える状態か。未活性の資源へ遷移バリアを出してはならない。
    };

    /// @brief グラフが状態を決めている資源 1 つの、今の使い方。
    struct GraphHold {
        GraphResourceUse use = GraphResourceUse::EXTERNAL; ///< 計画の最後の使い方。
        GraphResourcePlane plane = GraphResourcePlane::COLOR; ///< 色か深度か。
        bool enhanced = false; ///< Enhanced Barriers のレイアウトで持っているか。false は従来の状態 (m_states)。
        bool passWrites = false; ///< 計画が書く使い方で保持したか。次の計画のバリアまで、パスの中での読み書きの切り替えを認める。
    };

    /// @brief まだ発行していないバリア。発行の順は、全体の同期 → Enhanced のテクスチャ → 従来のバリア → 中身の破棄。
    struct PendingBarriers {
        std::vector<D3D12_RESOURCE_BARRIER> legacy; ///< 従来のバリア (遷移・aliasing・UAV)。
        std::vector<D3D12_TEXTURE_BARRIER> textures; ///< Enhanced Barriers のテクスチャのバリア。
        std::vector<ID3D12Resource*> discards; ///< 従来のバリアのとき、遷移のあとに中身を捨てる描画先・深度。
        bool aliasingSync = false; ///< Enhanced Barriers のとき、領域の引き継ぎの前に全体の同期を出すか。
        bool accelerationSync = false; ///< Enhanced Barriers のとき、加速構造の構築の完了を待つ全体の同期を出すか。

        /// @return 何も溜まっていないか。
        [[nodiscard]] bool Empty() const
        {
            return legacy.empty() && textures.empty() && discards.empty() && !aliasingSync && !accelerationSync;
        }
    };

    /// @brief 従来の遷移を 1 本溜める。同じ資源の遷移が溜まっていれば、最初の前の状態から最後の後の状態への 1 本に畳む。
    void QueueLegacyTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES current, D3D12_RESOURCE_STATES required);
    /// @brief パスが書くと申告した資源を、パスの中で求められた状態へ切り替え、保持を続ける。
    /// @return 求められた状態を計画の使い方へ読み替えられず、切り替えなかったら false。
    bool SwitchWithinPass(ID3D12Resource* resource, GraphHold& hold, D3D12_RESOURCE_STATES required);
    /// @brief 保持を外す。Enhanced Barriers のレイアウトで持っていれば COMMON へ戻すバリアを溜める。
    void ReleaseHold(ID3D12Resource* resource, const GraphHold& hold);
    /// @brief 計画と違う使い方の束縛を数え、資源ごとに 1 度だけ記録に残す。
    void ReportUndeclaredUse(ID3D12Resource* resource, const GraphHold& hold, D3D12_RESOURCE_STATES required);
    /// @brief 溜めたバリアを発行し、tally へ数える。
    void Flush(ID3D12GraphicsCommandList* commands, GpuBarrierTally& tally);
    /// @brief 溜めた Enhanced Barriers を 1 回の Barrier で発行する。
    void FlushEnhanced(ID3D12GraphicsCommandList* commands, GpuBarrierTally& tally);

    std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> m_states;  ///< リソースごとの現在のリソース状態。Enhanced で持つ資源は同じ使い方の従来の状態。
    std::unordered_map<ID3D12Resource*, PlacedInfo> m_placed;  ///< ヒープへ置いた資源の位置と活性。通常の資源は載らない。
    std::unordered_map<ID3D12Resource*, GraphHold> m_holds;  ///< グラフが状態を決めている資源。束縛のときの自動の遷移を出さない。
    std::unordered_set<ID3D12Resource*> m_reportedUndeclared;  ///< 申告漏れを記録に残した資源。同じ資源を毎フレーム記録しない。
    PendingBarriers m_pending;  ///< まだ発行していないバリア。
    GpuBarrierStats m_stats;  ///< このフレームに出したバリアの数。
    bool m_enhanced = false;  ///< グラフのバリアを Enhanced Barriers で出すか。
};

} // namespace fbzz::renderer
