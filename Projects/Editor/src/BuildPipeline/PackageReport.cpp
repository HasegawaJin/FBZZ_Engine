/// @file    PackageReport.cpp
/// @brief   配布物を集計し、開発環境の絶対パスを含まない容量レポートを作成する。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#include <Editor/BuildPipeline/PackageReport.hpp>
#include <Editor/BuildPipeline/BuildSettings.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

constexpr std::size_t LARGEST_FILE_LIMIT = 10;

/// @brief 同じ拡張子の集計値。配布キャッシュは元画像とは別に数える。
struct PackageFileTotals {
    std::int64_t fileCount = 0; ///< レポートを除いた通常ファイルの数。
    std::int64_t bytes = 0; ///< ファイルサイズの合計バイト数。
};

/// @brief 容量上位のファイルとその配布先。
struct PackageFileSize {
    std::string path; ///< 配布ルートからの相対パス。区切りはスラッシュ。
    std::int64_t bytes = 0; ///< ファイルサイズのバイト数。
};

/// @brief ディレクトリの列挙順に依存しない配布物の内訳。
struct PackageInventory {
    PackageFileTotals total; ///< 配布全体のファイル数と容量。
    std::map<std::string, PackageFileTotals> byExtension; ///< 小文字の拡張子別に集計した内訳。
    std::vector<PackageFileSize> largestFiles; ///< 容量降順。同容量なら相対パス昇順。
    std::vector<std::string> scenes; ///< 配布物に実際に含まれるシーンの相対パス。
};

/// @brief ファイル単位の集計結果を加算し、容量上位の明細だけを残す。
void AccountPackageFile(PackageInventory& inventory, const std::filesystem::path& relative, std::int64_t bytes)
{
    std::string extension = util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(relative.extension()));
    if (extension.empty()) {
        extension = "(none)";
    }
    auto& group = inventory.byExtension[extension];
    ++group.fileCount;
    group.bytes += bytes;
    ++inventory.total.fileCount;
    inventory.total.bytes += bytes;

    // シーン選択が空でも、Assets から収録されたシーンをすべて列挙する。
    PackageFileSize file{ util::path_util::ToUtf8(relative), bytes };
    if (asset::ClassifyAssetPath(file.path) == asset::AssetKind::Scene) {
        inventory.scenes.push_back(file.path);
    }

    // 全ファイルのパスを保持せず、上位だけで表示順を確定する。
    auto& largest = inventory.largestFiles;
    const auto position = std::lower_bound(largest.begin(), largest.end(), file,
        [](const PackageFileSize& left, const PackageFileSize& right) {
            if (left.bytes != right.bytes) {
                return left.bytes > right.bytes;
            }
            return left.path < right.path;
        });
    if (position != largest.end() || largest.size() < LARGEST_FILE_LIMIT) {
        largest.insert(position, std::move(file));
        if (largest.size() > LARGEST_FILE_LIMIT) {
            largest.pop_back();
        }
    }
}

/// @brief 通常ファイルのサイズを取得し、合計を 64 ビット整数で正確に記録できる場合に加算する。
bool MeasurePackageFile(const std::filesystem::directory_entry& entry, const std::filesystem::path& packageRoot,
                        PackageInventory& inventory, std::string& reason)
{
    std::error_code error;
    const auto bytes = entry.file_size(error);
    if (error) {
        reason = "Could not measure package files for build-report.json: " + error.message();
        return false;
    }
    const auto remaining = std::numeric_limits<std::int64_t>::max() - inventory.total.bytes;
    if (bytes > static_cast<std::uintmax_t>(remaining)) {
        reason = "Package size exceeded the report byte limit.";
        return false;
    }
    AccountPackageFile(inventory, entry.path().lexically_relative(packageRoot), static_cast<std::int64_t>(bytes));
    return true;
}

/// @brief 設定のうち配布先の利用者に必要な項目と集計結果だけを出力する。
std::string SerializePackageReport(const PackageInventory& inventory, const BuildSettings& settings,
                                   const std::string& configuration)
{
    auto report = ai::JsonValue::MakeObject();
    report.Set("schemaVersion", 1);
    report.Set("productName", settings.productName);
    report.Set("version", settings.version);
    report.Set("configuration", configuration);
    report.Set("packageLayout", settings.packageLayout);
    report.Set("stripEditorAssets", settings.stripEditorAssets);
    report.Set("reportExcludedFromTotals", true);
    report.Set("fileCount", inventory.total.fileCount);
    report.Set("totalBytes", inventory.total.bytes);

    auto groups = ai::JsonValue::MakeObject();
    for (const auto& [extension, totals] : inventory.byExtension) {
        auto group = ai::JsonValue::MakeObject();
        group.Set("fileCount", totals.fileCount);
        group.Set("bytes", totals.bytes);
        groups.Set(extension, std::move(group));
    }
    report.Set("byExtension", std::move(groups));

    auto largest = ai::JsonValue::MakeArray();
    for (const auto& file : inventory.largestFiles) {
        auto entry = ai::JsonValue::MakeObject();
        entry.Set("path", file.path);
        entry.Set("bytes", file.bytes);
        largest.Push(std::move(entry));
    }
    report.Set("largestFiles", std::move(largest));

    auto scenes = ai::JsonValue::MakeArray();
    for (const auto& scene : inventory.scenes) {
        scenes.Push(scene);
    }
    report.Set("scenes", std::move(scenes));
    return ai::SerializeJson(report);
}

} // namespace

bool WritePackageReport(const std::filesystem::path& packageRoot, const BuildSettings& settings,
                        const std::string& configuration, std::string& reason)
{
    reason.clear();
    const auto directory = settings.packageLayout == "structured"
        ? util::package_layout::Manifest(packageRoot) : packageRoot;
    const auto destination = directory / L"build-report.json";

    // コピー予定表に含まれないランチャー、DLL、生成済みキャッシュも実際の容量に含める。
    PackageInventory inventory;
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(packageRoot, error);
    const std::filesystem::recursive_directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
        const auto status = iterator->symlink_status(error);
        if (error) {
            break;
        }
        if (std::filesystem::is_symlink(status)) {
            reason = "Package report cannot include symbolic links.";
            return false;
        }
        if (!std::filesystem::is_regular_file(status) || iterator->path() == destination) {
            continue;
        }
        if (!MeasurePackageFile(*iterator, packageRoot, inventory, reason)) {
            return false;
        }
    }
    if (error) {
        reason = "Could not measure package files for build-report.json: " + error.message();
        return false;
    }

    // 最後の 1 件まで列挙できた場合にだけ完成したレポートを書き出す。
    std::sort(inventory.scenes.begin(), inventory.scenes.end());
    if (!util::file_io::WriteText(destination, SerializePackageReport(inventory, settings, configuration))) {
        reason = "Failed to write build-report.json.";
        return false;
    }
    return true;
}

} // namespace fbzz::editor
