/// @file    MemoryLeakDiff.hpp
/// @brief   Renderer リソース台帳を「基準時点」と突き合わせ、増えた発生位置だけを取り出す差分器。
/// @author  Hasegawa Jin
/// @date    2026-09-02
///
/// Analysis パネルの Memory タブと Play/Stop の後始末から使う。
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::editor {

/// 発生位置 1 つぶんの «今» の本数。
struct MemoryLeakGroup {
    std::string origin;              ///< "file:line"
    std::string allocatorName; ///< 確保したアロケーター名。
    std::size_t count = 0; ///< 生存しているリソース数。
    std::size_t bytes = 0; ///< 生存しているリソースの合計バイト数。
};

/// 発生位置 1 つぶんの増減。
struct MemoryLeakRow {
    std::string    origin;              ///< "file:line"
    std::string    allocatorName; ///< 確保したアロケーター名。
    std::size_t    baseCount  = 0; ///< 基準時点のリソース数。
    std::size_t    nowCount   = 0; ///< 現在のリソース数。
    std::ptrdiff_t countDelta = 0; ///< リソース数の増減 (現在 - 基準)。
    std::ptrdiff_t bytesDelta = 0; ///< バイト数の増減 (現在 - 基準)。
};

/// 基準時点から今までの増減。
struct MemoryLeakReport {
    bool                      valid           = false; ///< 基準があり、比較できた結果なら true。
    std::string               label;          ///< 基準を取った文脈 ("Play" / "Manual")
    std::vector<MemoryLeakRow> rows;          ///< 増えた発生位置のみ。bytesDelta 降順
    /// 減った発生位置のみ。bytesDelta 昇順 (いちばん大きく減った行が先頭)。
    /// @note 合計は増減の和なので増えた行だけでは符号が食い違う。RT は
    ///       `SizedRenderTarget::Ensure` が Release してから作り直すため、
    ///       ビューポートを縮めるだけで数十 MB がここへ落ちる。
    std::vector<MemoryLeakRow> shrunkRows;
    std::ptrdiff_t            totalBytesDelta = 0; ///< 全体のバイト数の増減 (増えた行と減った行の合計)。
    std::ptrdiff_t            totalCountDelta = 0; ///< 全体のリソース数の増減。正ならリークを疑う。
    std::size_t               liveCount       = 0; ///< 比較時点の生存リソース総数。

    /// リークを疑うべきか。
    ///
    /// rows が空でないことを条件にしてはいけない。rows は増えた origin だけを載せるので、
    /// 「A が 3 増えて B が 3 減った」= 本数が元に戻った往復でも空にならない。
    /// バイト数だけの増減はバッファの張り直しで起きるため、本数で判断する。
    [[nodiscard]] bool Grew() const { return totalCountDelta > 0; }
};

/// 生存中の Renderer リソースを「発生位置ごとの本数」に畳んで基準と比べる。
/// @note 個体 (allocationId) でなく発生位置で比べる。Play/Stop はシーンを作り直すため
///       同じ役目でも id が変わり、個体単位では作り直しただけでリークに見えてしまう。
class MemoryLeakDiff {
public:
    /// @brief 現在の生存リソースを基準として記録する。
    /// @param[in] resources 生存リソースを持つマネージャー。
    /// @param[in] label 基準を取った文脈の名前。
    void CaptureBaseline(const renderer::ResourceManager& resources, std::string label);
    /// @brief 基準を破棄する。
    void ClearBaseline();
    [[nodiscard]] bool HasBaseline() const { return m_hasBaseline; }
    [[nodiscard]] const std::string& GetBaselineLabel() const { return m_baselineLabel; }
    [[nodiscard]] std::size_t GetBaselineCount() const { return m_baselineCount; }

    /// 基準と今を比べる。基準が無ければ valid == false の結果を返す。
    [[nodiscard]] MemoryLeakReport Compare(const renderer::ResourceManager& resources) const;

    /// Play→Stop のように「後から読み返したい」結果を保持する。
    [[nodiscard]] const MemoryLeakReport& GetPinnedReport() const { return m_pinned; }

    /// @name セッション基準 (最初の Play からの累計)
    /// @note キャッシュ (Textures().Load / Shaders().Load / .mat 解決) は初回の Play で 1 度だけ増える。
    ///       1 往復ぶんの差分ではリークと同じ «+N» に見えるため、最初の Play を基準に
    ///       累計を並べ、往復のたびに比例して伸びるものだけを見る。
    ///@{
    void CaptureSessionBaselineIfAbsent(const renderer::ResourceManager& resources);
    [[nodiscard]] bool HasSessionBaseline() const { return m_hasSession; }
    [[nodiscard]] int  GetCycleCount() const { return m_cycleCount; }

    /// 直近 1 往復ぶんの増減 (前の往復の累計との差)。
    /// @note 累計 ÷ 往復回数にしない。平均には初回だけの充填と RT の張り直しが混ざり、
    ///       一度きりの -90 MB を 3 で割ると「毎回 -30 MB」という無い傾向が出る。
    [[nodiscard]] std::ptrdiff_t GetLastCycleCountDelta() const { return m_lastCycleCountDelta; }
    [[nodiscard]] std::ptrdiff_t GetLastCycleBytesDelta() const { return m_lastCycleBytesDelta; }
    void ClearSessionBaseline();
    /// セッション基準との差分。基準が無ければ valid == false。
    [[nodiscard]] MemoryLeakReport CompareSession(const renderer::ResourceManager& resources) const;
    ///@}

    /// frames フレーム後に比較し、結果を保持してログへ出す。
    /// @note 即座に比べない。解放はフレーム境界をまたぐ (復元直後のシーンはまだ描画中の
    ///       リソースを掴み、DX12 の実解放はフェンス待ちの後) ため、落ち着いてから数える。
    void ScheduleCompare(int frames, std::string label);
    /// 毎フレーム呼ぶ。予約が満了したフレームで比較する。@return 比較したら true。
    bool Tick(const renderer::ResourceManager& resources);

    /// Console へ 1 行サマリ + 上位行を出す。
    static void LogReport(const MemoryLeakReport& report, std::size_t maxRows = 8);

private:
    struct Bucket {
        std::size_t count = 0; ///< 同じ発生位置で生存しているリソース数。
        std::size_t bytes = 0; ///< 同じ発生位置のリソースの合計バイト数。
        std::string origin; ///< 発生位置 ("file:line")。
        std::string allocatorName; ///< 確保したアロケーター名。
    };
    using Buckets = std::map<std::string, Bucket>;

    /// @brief 生存リソースを発生位置ごとに畳む。
    /// @param[in] resources 生存リソースを持つマネージャー。
    static Buckets Collect(const renderer::ResourceManager& resources);
    [[nodiscard]] static MemoryLeakReport CompareTo(const Buckets& baseline,
                                                    const renderer::ResourceManager& resources);

    Buckets        m_session; ///< セッション基準 (最初の Play 時点) の本数。
    bool           m_hasSession = false; ///< セッション基準を取得済みなら true。
    int            m_cycleCount = 0; ///< セッション基準から数えた Play / Stop の往復回数。
    std::ptrdiff_t m_prevCycleCountDelta = 0; ///< 一つ前の往復までの累計リソース数の増減。
    std::ptrdiff_t m_prevCycleBytesDelta = 0; ///< 一つ前の往復までの累計バイト数の増減。
    std::ptrdiff_t m_lastCycleCountDelta = 0; ///< 直近 1 往復分のリソース数の増減。
    std::ptrdiff_t m_lastCycleBytesDelta = 0; ///< 直近 1 往復分のバイト数の増減。

    Buckets     m_baseline; ///< 基準時点の発生位置ごとの本数。
    std::string m_baselineLabel; ///< 基準を取った文脈の名前。
    std::size_t m_baselineCount = 0; ///< 基準時点の生存リソース総数。
    bool        m_hasBaseline   = false; ///< 基準を取得済みなら true。
    MemoryLeakReport m_pinned; ///< ScheduleCompare で得て保持している比較結果。
    int         m_pendingFrames = 0; ///< 予約した比較までの残りフレーム数。0 なら予約なし。
    std::string m_pendingLabel; ///< 予約した比較のラベル。
};

/// 生存中の Renderer リソースを発生位置ごとに畳んだ一覧 (本数の多い順)。
[[nodiscard]] std::vector<MemoryLeakGroup> SummarizeLiveResources(
    const renderer::ResourceManager& resources);

/// 貼り付け用のテキスト一式 (合計・発生位置ごとの一覧・基準からの差分)。
/// @note リークの相談は «どの発生位置が何本» が揃って初めて始まる。パネルの表を
///       人が読んで書き写すと、いちばん要る行が落ちる。
[[nodiscard]] std::string FormatMemoryReport(const renderer::ResourceManager& resources,
                                             const MemoryLeakDiff& diff);

} // namespace fbzz::editor
