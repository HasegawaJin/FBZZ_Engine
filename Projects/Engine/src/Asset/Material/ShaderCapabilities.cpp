/// @file    ShaderCapabilities.cpp
/// @brief   シェーダー能力宣言の検証と更新時刻単位のキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <Engine/Asset/Material/ShaderCapabilities.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <toml++/toml.hpp>
#include <cstddef>
#include <filesystem>
#include <string_view>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

struct CachedCapabilities {
    std::filesystem::file_time_type timestamp; ///< キャッシュした時点のファイルの更新時刻。変わったら読み直す。
    renderer::ShaderCapabilities value; ///< 解析したシェーダーの能力。
};

struct PreparedShaderReference {
    std::string reference; ///< 参照の文字列そのもの。
    std::string guid; ///< GUID 参照のときの GUID。
    std::string path; ///< 解決したアセットのパス。
    std::string metaPath; ///< .meta のパス。
    std::filesystem::path nativeSourcePath; ///< ネイティブ形式のソースのパス。
    std::filesystem::path nativeMetaPath; ///< ネイティブ形式の .meta のパス。
    uint64_t databaseRevision = 0; ///< 解決した時点のアセットデータベースの版番号。
    bool hasDatabaseRevision = false; ///< databaseRevision が有効か。
};

/// @note 保持するのは参照の解析とネイティブパスへの変換のみ。ファイルの存在とメタデータの更新時刻は参照解決ごとに確認する。
class PreparedShaderReferences {
public:
    PreparedShaderReference& Select(std::string_view reference)
    {
        for (auto& entry : m_entries)
            if (entry.reference == reference) {
                return entry;
            }
        PreparedShaderReference prepared;
        prepared.reference = reference;
        if (AssetDatabase::IsGuidRef(reference)) {
            prepared.guid = AssetDatabase::GuidFromRef(reference);
        }
        if (m_entries.size() < MAXIMUM_REFERENCES) {
            if (m_entries.empty()) {
                m_entries.reserve(MAXIMUM_REFERENCES);
            }
            m_entries.push_back(std::move(prepared));
            return m_entries.back();
        }
        auto& entry = m_entries[m_nextEviction];
        m_nextEviction = (m_nextEviction + 1u) % MAXIMUM_REFERENCES;
        entry = std::move(prepared);
        return entry;
    }
private:
    static constexpr size_t MAXIMUM_REFERENCES = 32; ///< 保持する参照の最大数。
    std::vector<PreparedShaderReference> m_entries; ///< 解析済みの参照。
    size_t m_nextEviction = 0; ///< 満杯のときに次に置き換える位置。順番に置き換える。
};

PreparedShaderReference& PrepareShaderReference(std::string_view reference)
{
    const bool guidReference = AssetDatabase::IsGuidRef(reference);
    // 報告コールバックが呼び出し側の入力を編集できるため、解決とキャッシュ選択より先に GUID 以外の元の入力バイト列を保持する。
    std::string ownedReference;
    std::string resolvedPath;
    if (!guidReference) {
        ownedReference.assign(reference);
        reference = ownedReference;
        resolvedPath = AssetManager::ResolveAssetPath(ownedReference);
    }
    thread_local PreparedShaderReferences preparedReferences;
    auto& prepared = preparedReferences.Select(reference);
    if (guidReference) {
        // Init や Shutdown を含め、GUID 対応付けや曖昧性の変化はすべてデータベースの版を進める。メタデータの鮮度は個別に確認する。
        const uint64_t revision = AssetDatabase::Revision();
        if (prepared.hasDatabaseRevision && prepared.databaseRevision == revision) {
            return prepared;
        }
        resolvedPath = AssetDatabase::PathFromGuid(prepared.guid);
        // PathFromGuid の前に読んだ版を記録する。対応付けが並行して変わった場合は次回に再解決する。
        prepared.databaseRevision = revision;
        prepared.hasDatabaseRevision = true;
    }
    if (prepared.path != resolvedPath) {
        prepared.path = std::move(resolvedPath);
        prepared.metaPath = MetaSidecarPath(prepared.path);
        prepared.nativeSourcePath = util::path_util::FromUtf8(prepared.path);
        prepared.nativeMetaPath.clear();
    }
    return prepared;
}

/// @brief 宣言の文字列と契約の値の対応 1 件。
template <typename Value>
struct LabelEntry {
    std::string_view label; ///< .meta に書く文字列。
    Value value; ///< 対応する契約の値。
};

constexpr LabelEntry<renderer::ShaderVertexContract> VERTEX_LABELS[] = {
    { "standard_surface_v1", renderer::ShaderVertexContract::STANDARD_SURFACE },
    { "standard_skinned_v1", renderer::ShaderVertexContract::STANDARD_SKINNED },
    { "water_surface_v1", renderer::ShaderVertexContract::WATER_SURFACE },
    { "fiber_shell_v1", renderer::ShaderVertexContract::FIBER_SHELL },
    { "fiber_fin_v1", renderer::ShaderVertexContract::FIBER_FIN },
    { "fiber_blade_v1", renderer::ShaderVertexContract::FIBER_BLADE },
};
constexpr LabelEntry<renderer::ShaderSurfaceContract> SURFACE_LABELS[] = {
    { "metallic_roughness_v1", renderer::ShaderSurfaceContract::STANDARD_PBR },
    { "lambert_v1", renderer::ShaderSurfaceContract::LAMBERT },
    { "unlit_v1", renderer::ShaderSurfaceContract::UNLIT },
    { "water_v1", renderer::ShaderSurfaceContract::WATER },
    { "terrain_v1", renderer::ShaderSurfaceContract::TERRAIN },
};
constexpr LabelEntry<renderer::ShaderOpacityContract> OPACITY_LABELS[] = {
    { "alpha_clip_v1", renderer::ShaderOpacityContract::ALPHA_CLIP },
    { "opaque_v1", renderer::ShaderOpacityContract::OPAQUE_OUTPUT },
};
constexpr LabelEntry<renderer::ShaderVariantSet> VARIANT_LABELS[] = {
    { "standard_surface_v1", renderer::ShaderVariantSet::STANDARD_SURFACE },
    { "standard_skinned_v1", renderer::ShaderVariantSet::STANDARD_SKINNED },
    { "fiber_blade_instanced_v1", renderer::ShaderVariantSet::FIBER_BLADE_INSTANCED },
    { "resident_forward_v1", renderer::ShaderVariantSet::RESIDENT_FORWARD },
};
constexpr LabelEntry<renderer::ShaderPreviewKind> PREVIEW_LABELS[] = {
    { "surface", renderer::ShaderPreviewKind::SURFACE },
    { "skinned", renderer::ShaderPreviewKind::SKINNED },
    { "water", renderer::ShaderPreviewKind::WATER },
    { "terrain", renderer::ShaderPreviewKind::TERRAIN },
    { "ui", renderer::ShaderPreviewKind::UI },
    { "particle", renderer::ShaderPreviewKind::PARTICLE },
    { "trail", renderer::ShaderPreviewKind::TRAIL },
    { "decal", renderer::ShaderPreviewKind::DECAL },
    { "post_process", renderer::ShaderPreviewKind::POST_PROCESS },
    { "mesh_trail", renderer::ShaderPreviewKind::MESH_TRAIL },
    { "gpu_particle", renderer::ShaderPreviewKind::GPU_PARTICLE },
    { "fiber_shell", renderer::ShaderPreviewKind::FIBER_SHELL },
    { "fiber_fin", renderer::ShaderPreviewKind::FIBER_FIN },
    { "fiber_blade", renderer::ShaderPreviewKind::FIBER_BLADE },
};

/// @brief 宣言の文字列を表から引いて out へ書く。
/// @param[in] name 宣言の文字列。
/// @param[in] entries 文字列と値の表。
/// @param[in] defaultLabel 既定を表す文字列。これなら out を変えずに成功する (空なら既定の文字列は無い)。
/// @param[out] out 見つかった値の書き込み先。
/// @return 表か既定に一致したら true。知らない文字列は false。
template <typename Value, std::size_t COUNT>
bool ParseLabel(std::string_view name, const LabelEntry<Value> (&entries)[COUNT], std::string_view defaultLabel, Value& out)
{
    for (const LabelEntry<Value>& entry : entries) {
        if (entry.label == name) {
            out = entry.value;
            return true;
        }
    }
    return !defaultLabel.empty() && name == defaultLabel;
}

renderer::ShaderCapabilities ReadCapabilities(const std::string& path)
{
    using namespace renderer;
    std::string text;
    if (!util::file_io::ReadText(path, text)) {
        return {};
    }
    auto parsed = toml::parse(text);
    if (!parsed) {
        return {};
    }
    const auto* declaration = parsed.table()["shader"].as_table();
    if (!declaration) {
        return {};
    }
    const auto& table = *declaration;
    if (!table["version"].is_integer() || table["version"].value_or(int64_t{0}) != 1) {
        return {};
    }
    if (table["preview"] && !table["preview"].is_string()) {
        return {};
    }
    ShaderCapabilities result;
    const std::string vertex = table["vertex"].value_or(std::string{});
    const std::string surface = table["surface"].value_or(std::string{});
    const std::string opacity = table["opacity"].value_or(std::string{});
    const std::string variants = table["variants"].value_or(std::string{});
    if (!ParseLabel(vertex, VERTEX_LABELS, "custom", result.vertex)
        || !ParseLabel(surface, SURFACE_LABELS, "custom", result.surface)
        || !ParseLabel(opacity, OPACITY_LABELS, "custom", result.opacity)
        || !ParseLabel(variants, VARIANT_LABELS, "none", result.variants)) {
        return {};
    }
    if (result.variants != ShaderVariantSet::NONE && !result.HasStandardVariants()
        && !result.SupportsInstancedFiberBlade() && !result.SupportsResidentForward()) {
        return {};
    }
    const std::string preview = table["preview"].value_or(std::string{});
    if (preview.empty()) {
        if (result.surface == ShaderSurfaceContract::WATER) {
            result.preview = ShaderPreviewKind::WATER;
        } else if (result.surface == ShaderSurfaceContract::TERRAIN) {
            result.preview = ShaderPreviewKind::TERRAIN;
        } else if (result.vertex == ShaderVertexContract::STANDARD_SKINNED) {
            result.preview = ShaderPreviewKind::SKINNED;
        } else if (result.vertex == ShaderVertexContract::STANDARD_SURFACE) {
            result.preview = ShaderPreviewKind::SURFACE;
        }
    } else {
        const std::string_view noDefault = {};
        if (!ParseLabel(preview, PREVIEW_LABELS, noDefault, result.preview)) {
            return {};
        }
    }
    return result;
}

} // namespace

renderer::ShaderCapabilities ResolveShaderCapabilities(std::string_view shaderReference)
{
    if (shaderReference.empty()) {
        return {};
    }
    auto& prepared = PrepareShaderReference(shaderReference);
    // ネイティブパスのオーバーロードでも、入力のシンボリックリンクを含め GetFileAttributesW と同じ存在確認の契約を使う。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfileattributesw GetFileAttributesW のシンボリックリンクに対する挙動。
    if (prepared.path.empty() || !util::file_io::Exists(prepared.nativeSourcePath)) {
        return {};
    }
    // 入力が存在しない場合も変換順を保つ。ネイティブのメタデータパスが空なら、まだ変換していないことだけを表す。
    if (prepared.nativeMetaPath.empty()) {
        prepared.nativeMetaPath = util::path_util::FromUtf8(prepared.metaPath);
    }
    std::error_code error;
    // 更新日時と共有違反は標準ライブラリの扱いに従う。変換済み参照のキャッシュにはファイルシステムの結果を入れない。
    /// @see https://github.com/microsoft/STL/blob/main/stl/src/filesystem.cpp __std_fs_get_stats の再解析ポイントの追跡と共有違反の処理。
    const auto timestamp = std::filesystem::last_write_time(prepared.nativeMetaPath, error);
    if (error) {
        return {};
    }
    // シェーダーの .meta から読んだ機能情報のキャッシュ。呼び出し元のスレッドは限定されない (描画準備・エディターのプレビューなど複数の箇所から呼ばれる) ので、どのスレッドから来てもよいよう全体を cacheMutex で守る。
    // 関数内 static の初期化は C++11 以降スレッドセーフ (最初に呼んだ 1 つのスレッドだけが初期化し、他は待つ)。
    // 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、少なくとも 1 つが書き込みであること。C++ では未定義動作になる。
    static std::unordered_map<std::string, CachedCapabilities> cache;
    static std::mutex cacheMutex;
    // cache の find と insert_or_assign を 1 つのまとまりにするためのロック。find と insert の間に別スレッドが割り込むと、同じ .meta を 2 度読んだり、unordered_map を同時に書き換えて壊したりする。
    // ReadCapabilities (ファイル読み込み) もロックの中で行うので、他のスレッドは読み込み完了まで待つ。呼び出し回数が少なく、同じ読み込みを重複して行うより単純さを優先した。
    // ロックは 1 つだけで、他のロックを取らないので取る順序の問題は無い。
    const std::lock_guard lock(cacheMutex);
    const auto found = cache.find(prepared.metaPath);
    if (found != cache.end() && found->second.timestamp == timestamp) {
        return found->second.value;
    }
    const auto capabilities = ReadCapabilities(prepared.metaPath);
    cache.insert_or_assign(prepared.metaPath, CachedCapabilities{timestamp, capabilities});
    return capabilities;
}

} // namespace fbzz::asset
