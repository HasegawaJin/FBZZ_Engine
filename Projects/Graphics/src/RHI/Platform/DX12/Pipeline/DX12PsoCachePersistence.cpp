/// @file    DX12PsoCachePersistence.cpp
/// @brief   作った PSO の作り方の記録 (ファイルとの読み書き・先に作る処理) を、PSO キャッシュの表とは別に扱う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12PsoCache.hpp"

#include "../DX12Context.hpp"
#include "DX12Shader.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <array>
#include <chrono>
#include <cstdio>
#include <d3dcompiler.h>
#include <initializer_list>
#include <optional>
#include <utility>

namespace fbzz::renderer {

/// 作れた PSO の作り方を記録へ残す。次の起動でファイルから読み戻し、描画より先に作る。
void DX12PsoCache::Remember(const Key& key, const GraphicsPipelineInputs& inputs, const SharedShader& shader)
{
    if (!shader) {
        return;
    }
    std::lock_guard lock(m_persistMutex);
    m_persistShaders.try_emplace(key.shaderIdentity, shader);
    PersistEntry& entry = (inputs.meshShader ? m_persistMesh : m_persistGraphics)[key];
    entry.record = DX12PersistedPipeline{key.shaderIdentity, inputs.state, inputs.topology, inputs.renderTargetFormat,
                                         inputs.renderTargetCount, inputs.reversedZ, inputs.withStencil,
                                         inputs.meshShader, 0};
    entry.used = true;
}

/// 記録にある PSO を、この起動で使ったことにする。
void DX12PsoCache::MarkUsed(const Key& key, bool meshShader)
{
    std::lock_guard lock(m_persistMutex);
    PersistMap& map = meshShader ? m_persistMesh : m_persistGraphics;
    if (const auto found = map.find(key); found != map.end()) {
        found->second.used = true;
    }
}

/// 記録のファイルを切り替える。今のファイルへ書いてから、新しいファイルを読み、載っている PSO を先に作り始める。
/// @note 記録は切り替えで捨てない。エンジンのシェーダーはプロジェクトをまたいで同じなので、この起動で作った PSO は次のファイルにも役立つ。
void DX12PsoCache::SetPersistentFile(const std::filesystem::path& path)
{
    {
        std::lock_guard lock(m_persistMutex);
        if (path == m_persistPath) {
            return;
        }
    }
    SavePersistentFile();

    // 読むのは錠の外で行う。ファイルは数 MB になり得る。
    std::optional<DX12PipelineCacheFile> file;
    if (!path.empty() && m_device) {
        file = DX12PipelineCacheFile::Read(path, m_bindlessEnabled);
    }
    std::vector<PrewarmJob> jobs;
    {
        std::lock_guard lock(m_persistMutex);
        m_persistPath = path;
        if (file) {
            jobs = MergePersistentFileLocked(*file);
        }
    }
    if (!jobs.empty()) {
        FBZZ_LOG_INFO("DX12PsoCache: precompiling %zu PSOs recorded in %s", jobs.size(),
                      path.generic_string().c_str());
    }
    Prewarm(std::move(jobs));
}

std::vector<DX12PsoCache::PrewarmJob> DX12PsoCache::MergePersistentFileLocked(const DX12PipelineCacheFile& file)
{
    // 同じ中身のシェーダーは 1 つの複製を共有する。
    for (const auto& [hash, snapshot] : file.shaders) {
        if (!m_persistShaders.contains(hash)) {
            m_persistShaders.emplace(hash, std::make_shared<const DX12ShaderSnapshot>(snapshot));
        }
    }
    std::vector<PrewarmJob> jobs;
    jobs.reserve(file.pipelines.size());
    for (const DX12PersistedPipeline& record : file.pipelines) {
        const auto shader = m_persistShaders.find(record.shaderHash);
        if (shader == m_persistShaders.end()) {
            continue;
        }
        GraphicsPipelineInputs inputs;
        inputs.state = record.state;
        inputs.topology = record.topology;
        inputs.renderTargetFormat = record.renderTargetFormat;
        inputs.renderTargetCount = record.renderTargetCount;
        inputs.reversedZ = record.reversedZ;
        inputs.withStencil = record.withStencil;
        inputs.meshShader = record.meshShader;
        const Key key = MakeKey(record.shaderHash, inputs);
        PersistMap& map = record.meshShader ? m_persistMesh : m_persistGraphics;
        // この起動で既に知っている鍵は、今の記録 (使った印) を残す。
        if (!map.try_emplace(key, PersistEntry{record, false}).second) {
            continue;
        }
        jobs.push_back(PrewarmJob{key, inputs, shader->second});
    }
    return jobs;
}

void DX12PsoCache::Prewarm(std::vector<PrewarmJob> jobs)
{
    for (PrewarmJob& job : jobs) {
        m_workers.EnqueueBackground([this, job = std::move(job)] {
            // 予約は実行が始まってから取る。先に描画が同じ鍵を予約していれば、そちらに任せる。
            Table& table = TableFor(job.inputs.meshShader);
            if (m_cancelPrewarm || !table.Reserve(job.key)) {
                return;
            }
            PipelineHandle created;
            const bool succeeded = BuildPipeline(*job.shader, job.inputs, created);
            table.Complete(job.key, succeeded, std::move(created));
        });
    }
}

/// 記録をファイルへ書く。シェーダーの中身の複製は錠の中で写し、書き出しは錠の外で行う。
bool DX12PsoCache::SavePersistentFile()
{
    std::filesystem::path path;
    DX12PipelineCacheFile file;
    {
        std::lock_guard lock(m_persistMutex);
        if (m_persistPath.empty()) {
            return false;
        }
        path = m_persistPath;
        file = BuildPersistentFileLocked();
    }
    if (!file.Write(path)) {
        FBZZ_LOG_WARN("DX12PsoCache: cannot write the PSO record to %s", path.generic_string().c_str());
        return false;
    }
    FBZZ_LOG_DEBUG("DX12PsoCache: wrote %zu PSOs (%zu shaders) to %s", file.pipelines.size(), file.shaders.size(),
                   path.generic_string().c_str());
    return true;
}

DX12PipelineCacheFile DX12PsoCache::BuildPersistentFileLocked() const
{
    DX12PipelineCacheFile file;
    file.bindlessEnabled = m_bindlessEnabled;
    for (const PersistMap* map : {&m_persistGraphics, &m_persistMesh}) {
        for (const auto& [key, entry] : *map) {
            // 使われた PSO は数え直し、使われなかった PSO は 1 進める。上限を超えたもの (消えたシェーダーなど) は残さない。
            DX12PersistedPipeline record = entry.record;
            record.unusedSessions = entry.used ? 0 : record.unusedSessions + 1;
            if (record.unusedSessions > DX12PipelineCacheFile::MAX_UNUSED_SESSIONS) {
                continue;
            }
            const auto shader = m_persistShaders.find(record.shaderHash);
            if (shader == m_persistShaders.end()) {
                continue;
            }
            file.shaders.try_emplace(record.shaderHash, *shader->second);
            file.pipelines.push_back(record);
        }
    }
    return file;
}


} // namespace fbzz::renderer
