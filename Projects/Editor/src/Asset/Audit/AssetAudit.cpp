/// @file    AssetAudit.cpp
/// @brief   ファイルの一覧を作り、参照・重複・テクスチャ・LOD の順に調べる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "AssetAudit.hpp"
#include "AssetUsage.hpp"
#include "AuditInventory.hpp"
#include "DuplicateFiles.hpp"
#include "MissingLod.hpp"
#include "ReferenceResolver.hpp"
#include "TextureCosts.hpp"
#include <algorithm>

namespace fbzz::editor::assetaudit {

/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
void AuditProgress::Begin(AuditStage next, std::size_t count)
{
    // 進み具合の 3 つの値は、検査しているスレッドだけが書き、画面のスレッドが読む。
    // ほかのデータの受け渡しの合図には使わず、画面に出す数が一瞬ずれても困らないので、順序を保証しない relaxed で足りる。
    done.store(0, std::memory_order_relaxed);
    total.store(static_cast<std::uint32_t>(count), std::memory_order_relaxed);
    stage.store(next, std::memory_order_relaxed);
}

void AuditProgress::Step()
{
    done.fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t AuditReport::UnusedBytes() const
{
    std::uint64_t bytes = 0;
    for (const UnusedAsset& entry : unused) {
        bytes += entry.bytes;
    }
    return bytes;
}

std::uint64_t AuditReport::WastedBytes() const
{
    std::uint64_t bytes = 0;
    for (const DuplicateGroup& group : duplicates) {
        bytes += group.WastedBytes();
    }
    return bytes;
}

std::size_t AuditReport::CountTexturesAtLeast(std::uint64_t limitBytes) const
{
    const auto last = std::partition_point(textures.begin(), textures.end(),
        [limitBytes](const TextureCost& texture) { return texture.gpuBytes >= limitBytes; });
    return static_cast<std::size_t>(last - textures.begin());
}

std::vector<const ModelWithoutLod*> AuditReport::ModelsAtLeast(std::uint64_t triangles) const
{
    std::vector<const ModelWithoutLod*> result;
    for (const ModelWithoutLod& model : models) {
        if (model.triangles >= triangles) {
            result.push_back(&model);
        }
    }
    return result;
}

AuditReport RunAssetAudit(const std::string& projectRoot, AuditProgress& progress, const std::stop_token& stop)
{
    AuditReport report;
    report.projectRoot = projectRoot;
    progress.Begin(AuditStage::LISTING, 0);
    const AuditInventory inventory = AuditInventory::Build(projectRoot, stop);
    report.coverage.files = inventory.Files().size();

    // どの検査も、そのファイルが使われているかを結果に添えるので、参照を最初にたどる。
    ReferenceResolver resolver(inventory);
    const AssetUsage usage = TraceAssetUsage(inventory, resolver, progress, stop, report.coverage);
    report.unused = ListUnusedAssets(inventory, usage);
    report.duplicates = FindDuplicateFiles(inventory, usage, progress, stop);
    report.textures = MeasureTextures(inventory, usage, progress, stop, report.coverage);
    report.models = FindModelsWithoutLod(inventory, resolver, usage, progress, stop, report.coverage);
    report.cancelled = stop.stop_requested();
    return report;
}

} // namespace fbzz::editor::assetaudit
