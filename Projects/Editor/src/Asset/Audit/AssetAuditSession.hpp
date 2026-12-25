/// @file    AssetAuditSession.hpp
/// @brief   検査をワーカーで走らせ、画面と操作へ同じ結果を渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include "AssetAudit.hpp"
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace fbzz::editor::assetaudit {

/// @brief 走っている検査 1 つと、最後に終わった検査の結果。
/// @note メインスレッドだけが触る。ワーカーと共有するのは、進み具合・停止要求・結果の受け渡しの 3 つだけ。
class AssetAuditSession final {
public:
    AssetAuditSession() = default;
    /// @note 走っている検査には停止だけを頼み、終わるのを待たない。
    ~AssetAuditSession();
    AssetAuditSession(const AssetAuditSession&) = delete;
    AssetAuditSession& operator=(const AssetAuditSession&) = delete;

    /// @brief 検査を始める。走っている検査があれば止めて、始め直す。前の結果は、新しい結果が届くまで残す。
    /// @param[in] projectRoot 検査するプロジェクトのルート。
    void Start(const std::string& projectRoot);
    /// @brief 走っている検査を止める。結果は届かない。
    void Cancel();
    /// @brief 終わった検査の結果を受け取る。別のプロジェクトを開いていたら、結果と走っている検査を捨てる。
    /// @param[in] projectRoot 今開いているプロジェクトのルート。
    void Update(const std::string& projectRoot);

    /// @brief 検査が走っているか。
    [[nodiscard]] bool IsRunning() const { return m_pending.valid(); }
    /// @brief 走っている検査の進み具合。走っていなければ最後の値。
    [[nodiscard]] const AuditProgress& Progress() const { return *m_progress; }
    /// @brief 最後に終わった検査の結果。まだ無ければ nullptr。
    [[nodiscard]] const AuditReport* Report() const { return m_report ? &*m_report : nullptr; }
    /// @brief Report の検査を始めた後に、素材の一覧か GUID の索引が変わったか。
    /// @note 中身だけを書き換えた保存は分からない。
    [[nodiscard]] bool IsStale() const;

private:
    /// @brief 素材の一覧と GUID の索引の版。素材を足したり動かしたりすると進む。
    struct IndexRevisions {
        std::uint64_t search = 0; ///< アセット検索の索引の版。
        std::uint64_t database = 0; ///< GUID の索引の版。
        bool operator==(const IndexRevisions&) const = default;
    };
    [[nodiscard]] static IndexRevisions CurrentRevisions();

    std::shared_ptr<AuditProgress> m_progress = std::make_shared<AuditProgress>(); ///< ワーカーが書く進み具合。検査ごとに作り直す。
    std::stop_source m_stop; ///< 走っている検査への停止要求。
    std::future<AuditReport> m_pending; ///< 走っている検査の結果の受け取り口。走っていなければ無効。
    std::string m_pendingRoot; ///< 走っている検査のプロジェクトのルート。
    IndexRevisions m_pendingRevisions; ///< 走っている検査を始めたときの版。
    std::optional<AuditReport> m_report; ///< 最後に終わった検査の結果。
    IndexRevisions m_reportRevisions; ///< m_report の検査を始めたときの版。
};

} // namespace fbzz::editor::assetaudit
