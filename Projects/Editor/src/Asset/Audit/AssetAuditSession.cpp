/// @file    AssetAuditSession.cpp
/// @brief   検査をワーカーへ渡し、終わった結果をメインスレッドで受け取る。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "AssetAuditSession.hpp"
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Util/PathUtil.hpp>
#include <chrono>
#include <utility>

namespace fbzz::editor::assetaudit {

AssetAuditSession::~AssetAuditSession()
{
    // ワーカーはこのオブジェクトを参照しない (値の写しと shared_ptr だけを持つ) ので、先に破棄されても壊れない。
    // 停止を頼んでおけば、ワーカーはファイル 1 つの区切りで気づいて終わる。
    Cancel();
}

void AssetAuditSession::Start(const std::string& projectRoot)
{
    // メインスレッドから呼ぶ。検査の本体は TaskSystem のワーカーで走り、結果は future で戻ってくる。
    Cancel();
    // 検索の索引がまだ無ければ先に作る。後から作られると、素材が変わっていないのに結果が古いと判定される。
    AssetSearch::SetProjectRoot(projectRoot);
    m_pendingRevisions = CurrentRevisions();
    m_pendingRoot = projectRoot;
    // 進み具合と停止要求は、検査ごとに作り直す。止めた検査がまだ動いていても、新しい検査の値を書き換えない。
    m_progress = std::make_shared<AuditProgress>();
    m_stop = std::stop_source{};
    m_pending = TaskSystem::Submit([projectRoot, progress = m_progress, stop = m_stop.get_token()] {
        return RunAssetAudit(projectRoot, *progress, stop);
    });
}

void AssetAuditSession::Cancel()
{
    m_stop.request_stop();
    // future を手放しても、ワーカーの終わりは待たない。止めた検査の結果は、誰にも渡らずに消える。
    m_pending = {};
}

void AssetAuditSession::Update(const std::string& projectRoot)
{
    if (m_pending.valid() && !util::path_util::SamePathText(m_pendingRoot, projectRoot)) {
        Cancel();
    }
    if (m_report && !util::path_util::SamePathText(m_report->projectRoot, projectRoot)) {
        m_report.reset();
    }
    // wait_for(0 秒) は、終わったかを調べるだけで待たない。終わっていれば get() はすぐに結果を返す。
    if (!m_pending.valid() || m_pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    m_report = m_pending.get();
    m_reportRevisions = m_pendingRevisions;
}

bool AssetAuditSession::IsStale() const
{
    return m_reportRevisions != CurrentRevisions();
}

AssetAuditSession::IndexRevisions AssetAuditSession::CurrentRevisions()
{
    return {AssetSearch::Revision(), asset::AssetDatabase::Revision()};
}

} // namespace fbzz::editor::assetaudit
