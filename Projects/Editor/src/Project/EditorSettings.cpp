/// @file    EditorSettings.cpp
/// @brief   エディター設定の TOML 永続化実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include <Editor/Project/EditorSettings.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace fbzz::editor {
namespace {

/// @note 個人の作業状態を置くファイル。Library は .gitignore 済みなので、clone しても
/// @note 他人の視点位置・開いていたシーン・パネル配置が付いてこない。
/// @note projectRoot が空 (プロジェクト未確定) なら保存先を決められないので空文字列を返す。
std::string EditorLocalStatePath(const std::string& projectRoot)
{
    if (projectRoot.empty()) {
        return {};
    }
    std::string root = projectRoot;
    if (root.back() != '/' && root.back() != '\\') {
        root.push_back('/');
    }
    return root + "Library/EditorLocalState.toml";
}

/// @note 共有設定を読んだテーブルの上へ、個人状態のセクションを被せる。
/// @note セクションごと差し替える: Load 本体は `tbl["scene"]` のような参照を 250 行にわたって持つため、
/// @note ファイル分割を読み出し側へ持ち込まず読む前に 1 つのテーブルへ合流させる。旧ファイルに同じセクションが残っていても local 側が勝つ。
void OverlayEditorLocalState(const std::string& projectRoot, toml::table& tbl)
{
    const std::string localPath = EditorLocalStatePath(projectRoot);
    if (localPath.empty()) {
        return;
    }

    std::string text;
    if (!util::file_io::ReadText(localPath, text)) {
        return;
    }

    auto result = toml::parse(text);
    if (!result) {
        // 壊れていても復旧は要らない。次の保存で書き直され、失うのは作業状態だけ。
        FBZZ_LOG_WARN("EditorSettings: parse failed: %s", localPath.c_str());
        return;
    }

    for (const auto& [key, value] : result.table()) {
        if (const toml::table* section = value.as_table()) {
            tbl.insert_or_assign(key.str(), *section);
        } else if (const toml::array* array = value.as_array()) {
            tbl.insert_or_assign(key.str(), *array);
        }
    }
}

/// @note 個人状態のセクションを Library/EditorLocalState.toml へ書き出す。
bool SaveEditorLocalState(const std::string& projectRoot, const std::string& localText)
{
    const std::string localPath = EditorLocalStatePath(projectRoot);
    if (localPath.empty()) {
        return false;
    }

    std::ostringstream ss;
    ss << "# Auto-generated: editor working state of this machine. Not tracked by git (Library is already in .gitignore).\n"
          "# Camera position, open scenes, panel layout and so on change on every touch and differ per person.\n"
          "# Putting them in a shared file would make everyone on the project keep conflicting on these lines.\n\n";
    ss << localText;

    util::dir_util::EnsureDirectory(util::path_util::GetDirectory(localPath));
    if (util::file_io::WriteText(localPath, ss.str())) {
        return true;
    }
    FBZZ_LOG_WARN("EditorSettings: local state write failed: %s", localPath.c_str());
    return false;
}


/// @name 共有設定 (Assets/EditorConfig/editor_settings.toml) のセクション
/// @note テーブル名とキー名は各構造体の Reflect (EditorSettingsSections.cpp) が持つ。ここは束ねる順に呼ぶだけ。
/// @note 読み込みと書き出しは同じ関数を TomlReadReflector / TomlWriteReflector で通す。
/// @{

void ReflectImport(scene::IReflector& r, FbxImportOptions& options)
{
    util::ObjectScope scope(r, "import");
    util::IntegralField(r, "source_dcc", options.sourceDcc);
    util::IntegralField(r, "up_axis", options.upAxis);
    util::IntegralField(r, "normal_map_convention", options.normalMapConvention);
    r.Field("unit_scale_multiplier", options.unitScaleMultiplier);
    r.Field("generate_normals", options.generateNormals);
    r.Field("generate_tangents", options.generateTangents);
    r.Field("generate_tex_descriptors", options.generateTexDescriptors);
    util::IntegralField(r, "default_compression", options.defaultCompression);
}

void ReflectBuild(scene::IReflector& r, BuildSettings& build)
{
    util::ObjectScope scope(r, "build");
    r.Field("product_name", build.productName);
    r.Field("version", build.version);
    r.Field("output_dir", build.outputDirectory);
    r.Field("icon", build.iconPath);
    r.Field("development", build.developmentBuild);
    r.Field("strip_editor_assets", build.stripEditorAssets);
    r.Field("package_layout", build.packageLayout);
    r.Field("generate_build_report", build.generateBuildReport);
    util::ObjectListField(r, "scenes", build.scenes,
        [](scene::IReflector& element, SceneEntry& entry) {
            element.Field("path", entry.path);
            element.Field("enabled", entry.enabled);
        });
}

void ReflectShared(scene::IReflector& r, EditorSettings& s)
{
    s.ui.Reflect(r);
    s.sceneView.Reflect(r);
    s.snap.Reflect(r);
    s.gizmo.Reflect(r);
    s.gameView.Reflect(r);
    s.general.Reflect(r);
    s.terrainTool.Reflect(r);
    s.mapMode.Reflect(r);
    s.hierarchy.Reflect(r);
    s.hotkeys.Reflect(r);
    ReflectImport(r, s.defaultImportOptions);
    s.autosave.Reflect(r);
    s.fluidEditor.ReflectShared(r);
    s.debugOverlay.Reflect(r);
    ReflectBuild(r, s.build);
}

/// @}

/// @name 個人状態 (Library/EditorLocalState.toml) のセクション
/// @{

void ReflectLocal(scene::IReflector& r, EditorSettings& s)
{
    s.profiler.Reflect(r);
    s.panelState.Reflect(r);
    s.camera.Reflect(r);
    s.sceneFile.Reflect(r);
    s.assetBrowser.Reflect(r);
    s.console.Reflect(r);
    s.animationPreview.Reflect(r);
    s.fluidEditor.ReflectLocal(r);
    s.sfxEditor.Reflect(r);
}

/// @}

/// @brief 個人状態のセクション名。ReflectLocal が書くトップレベルのキーそのもので、別に一覧を持たない。
std::vector<std::string> LocalSectionNames()
{
    EditorSettings defaults;
    toml::table table;
    util::TomlWriteReflector writer(table);
    ReflectLocal(writer, defaults);
    std::vector<std::string> names;
    for (const auto& [key, value] : table) {
        names.emplace_back(key.str());
    }
    return names;
}

/// @name 読み込み後・書き出し前の段階
/// @note Reflect は型と鍵だけを宣言する。範囲の丸めとパス変換はここに集める (IntRange / FloatRange は Inspector の表示範囲で、TOML 読み込みで丸めると Scene の読み込みまで変わるため使わない)。
/// @{

/// @brief 範囲外・非有限の値を Fluid Editor の既定値へ戻す。丸めず捨てるのは、壊れたファイルの値を表示へ持ち込まないため。
void SanitizeFluidView(FluidEditorSettings::ViewSettings& view)
{
    const FluidEditorSettings::ViewSettings defaults;
    const auto keepInt = [](int& value, int fallback, int upper) {
        if (value < 0 || value > upper) {
            value = fallback;
        }
    };
    const auto keepFloat = [](float& value, float fallback, float lower, float upper) {
        if (!(std::isfinite(value) && value >= lower && value <= upper)) {
            value = fallback;
        }
    };
    keepInt(view.quality, defaults.quality, 2);
    keepInt(view.viewMode, defaults.viewMode, 1);
    keepInt(view.centerPlane, defaults.centerPlane, 2);
    keepInt(view.gizmo, defaults.gizmo, 2);
    keepFloat(view.zoom, defaults.zoom, 0.1f, 20.0f);
    keepFloat(view.panX, defaults.panX, -100000.0f, 100000.0f);
    keepFloat(view.panY, defaults.panY, -100000.0f, 100000.0f);
    keepFloat(view.yaw, defaults.yaw, std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
    keepFloat(view.pitch, defaults.pitch, -89.0f, 89.0f);
    keepFloat(view.outlinerWidth, defaults.outlinerWidth, 140.0f, 100000.0f);
    keepFloat(view.propertiesWidth, defaults.propertiesWidth, 220.0f, 100000.0f);
    keepFloat(view.timelineHeight, defaults.timelineHeight, 32.0f, 100000.0f);
}

void Sanitize(EditorSettings& s)
{
    s.console.detailRatio = std::clamp(s.console.detailRatio, 0.10f, 0.80f);

    AnimationPreviewSettings& preview = s.animationPreview;
    preview.labelMode   = std::clamp(preview.labelMode, 0, 2);
    preview.ghostOffset = std::clamp(preview.ghostOffset, 0.0f, 0.5f);
    preview.speed       = std::clamp(preview.speed, 0.05f, 4.0f);
    preview.cameraPitch = std::clamp(preview.cameraPitch, -1.35f, 1.35f);
    preview.background  = std::clamp(preview.background, 0, 3);
    preview.fov         = std::clamp(preview.fov, 12.0f, 90.0f);

    s.profiler.scriptGroup = std::clamp(s.profiler.scriptGroup, 0, 2);
    s.profiler.scriptMode  = std::clamp(s.profiler.scriptMode, 0, 2);
    s.profiler.scriptRange = std::clamp(s.profiler.scriptRange, 1, 240);

    SanitizeFluidView(s.fluidEditor.view);
    if (s.fluidEditor.recent.size() > static_cast<std::size_t>(FluidEditorSettings::kMaxRecent)) {
        s.fluidEditor.recent.resize(static_cast<std::size_t>(FluidEditorSettings::kMaxRecent));
    }

    // 名前の無い行は復元できないので捨てる。
    std::erase_if(s.hotkeys.overrides, [](const HotkeySettings::Override& hotkey) { return hotkey.name.empty(); });
    std::erase_if(s.panelState.visibility, [](const std::pair<std::string, bool>& panel) { return panel.first.empty(); });
    std::erase_if(s.assetBrowser.folderColors, [](const std::pair<std::string, unsigned int>& entry) { return entry.first.empty(); });
    std::erase_if(s.build.scenes, [](const SceneEntry& entry) { return entry.path.empty(); });
}

/// @brief 保存ファイルのプロジェクト相対パスを絶対パスへ戻す。
void ToAbsolutePaths(EditorSettings& s, const std::string& projectRoot)
{
    const auto toAbs = [&projectRoot](std::string& path) {
        if (projectRoot.empty() || path.empty()) {
            return;
        }
        const std::filesystem::path fp = util::path_util::FromUtf8(path);
        if (fp.is_relative()) {
            const auto abs = util::path_util::MakeAbsolute(util::path_util::FromUtf8(projectRoot) / fp);
            path = util::path_util::ToUtf8(abs);
        }
    };
    toAbs(s.sceneFile.lastPath);
    for (std::string& path : s.sceneFile.recent) {
        toAbs(path);
    }
    for (std::string& path : s.fluidEditor.recent) {
        toAbs(path);
    }
    for (AssetBrowserSettings::PanelState& panel : s.assetBrowser.panels) {
        toAbs(panel.currentFolder);
    }
    for (auto& entry : s.assetBrowser.folderColors) {
        toAbs(entry.first);
    }
}

/// @brief 絶対パスを projectRoot 相対へ変換する (プロジェクトを移動しても壊れない)。
void ToRelativePaths(EditorSettings& s, const std::string& projectRoot)
{
    const auto toRel = [&projectRoot](std::string& path) {
        if (projectRoot.empty() || path.empty()) {
            return;
        }
        const std::filesystem::path rel = util::path_util::RelativePath(
            util::path_util::FromUtf8(path), util::path_util::FromUtf8(projectRoot));
        if (!rel.empty()) {
            path = rel.generic_string();
        }
    };
    toRel(s.sceneFile.lastPath);
    for (std::string& path : s.sceneFile.recent) {
        toRel(path);
    }
    for (std::string& path : s.fluidEditor.recent) {
        toRel(path);
    }
    for (AssetBrowserSettings::PanelState& panel : s.assetBrowser.panels) {
        toRel(panel.currentFolder);
    }
    for (auto& entry : s.assetBrowser.folderColors) {
        toRel(entry.first);
    }
}

/// @}

} // namespace

bool EditorSettings::Load(const std::string& path, const std::string& projectRoot)
{
    toml::table tbl;
    bool sharedLoaded = false;

    std::string text;
    if (util::file_io::ReadText(path, text)) {
        // TOML_EXCEPTIONS=0 なので parse_result で受ける
        auto result = toml::parse(text);
        if (!result) {
            FBZZ_LOG_WARN("EditorSettings: parse failed: %s", path.c_str());
            return false;
        }
        tbl = std::move(result.table());
        // 個人状態のセクションは共有ファイルに置かない。旧ファイルに残っていても読まない (移行は Projects/DevTools/SettingsMigrate)。
        for (const std::string& name : LocalSectionNames()) {
            tbl.erase(name);
        }
        sharedLoaded = true;
    }
    // 共有設定がまだ無いプロジェクトでも読み出しは続ける。空テーブル相手なら
    // 全項目が既定値のまま素通りし、個人状態だけが拾われる。

    // 個人状態のセクションを被せる。共有側からは上で取り除いてあるので、互いに素な合流になる。
    OverlayEditorLocalState(projectRoot, tbl);

    std::ostringstream merged;
    merged << tbl;
    if (!LoadFromToml(merged.str(), projectRoot)) {
        return false;
    }

    return sharedLoaded;
}

bool EditorSettings::LoadFromToml(const std::string& text, const std::string& projectRoot)
{
    auto parsed = toml::parse(text);
    if (!parsed) {
        return false;
    }
    const toml::table& tbl = parsed.table();

    // 旧ファイルや別プロジェクトの欠落項目に、直前の個人表示設定を引き継がない。
    fluidEditor.view = FluidEditorSettings::ViewSettings{};
    sfxEditor.autoPreview = true;
    // 一覧は «キーが無ければ空» が正で、ListField は無いキーでは何もしないため先に空にする (オブジェクトの配列は読み込みが要素数を決める)。
    sceneView.hiddenSceneIcons.clear();
    assetBrowser.bookmarks.clear();
    assetBrowser.recentFolderColors.clear();
    sceneFile.recent.clear();
    fluidEditor.recent.clear();
    const std::vector<SceneEntry> previousScenes = build.scenes;

    // 旧プロジェクトには出力形式のキーが無いので、前のプロジェクトの値を引き継がない。
    const BuildSettings buildDefaults;
    build.packageLayout = buildDefaults.packageLayout;
    build.generateBuildReport = buildDefaults.generateBuildReport;

    util::TomlReadReflector reader(tbl);
    ReflectShared(reader, *this);
    ReflectLocal(reader, *this);

    // [build] 自体が無いファイルではシーン一覧を現在値のまま残す。
    if (!tbl["build"].is_table()) {
        build.scenes = previousScenes;
    }
    Sanitize(*this);
    ToAbsolutePaths(*this, projectRoot);
    // パネルが 1 枚も無いファイルでも Asset Browser は 1 枚目を既定の状態で開く。
    if (assetBrowser.panels.empty()) {
        assetBrowser.panels.emplace_back();
    }
    return true;
}

bool EditorSettings::Save(const std::string& path, const std::string& projectRoot) const
{
    std::string shared, local;
    SerializeToml(shared, local, projectRoot);
    const bool localSaved = projectRoot.empty() || SaveEditorLocalState(projectRoot, local);
    const bool sharedSaved = util::file_io::WriteText(path, shared);
    return localSaved && sharedSaved;
}

void EditorSettings::SerializeToml(std::string& shared, std::string& local, const std::string& projectRoot) const
{
    // Reflect は読み込みと共用で非 const。範囲外の値を書き出さず、パスを相対へ直した複製を書く。
    EditorSettings normalized = *this;
    Sanitize(normalized);
    ToRelativePaths(normalized, projectRoot);

    // 個人状態は Library/EditorLocalState.toml (git 管理外)。共有しても相手の役に立たず、触るたびに書き換わるので分けて置く。
    toml::table sharedRoot;
    toml::table localRoot;
    util::TomlWriteReflector sharedWriter(sharedRoot);
    util::TomlWriteReflector localWriter(localRoot);
    ReflectShared(sharedWriter, normalized);
    ReflectLocal(localWriter, normalized);

    std::ostringstream sharedStream;
    sharedStream << sharedRoot;
    shared = sharedStream.str();
    std::ostringstream localStream;
    localStream << localRoot;
    local = localStream.str();
}

std::string EditorSettings::ToToml(const std::string& projectRoot) const
{
    std::string shared, local;
    SerializeToml(shared, local, projectRoot);
    auto merged = toml::parse(shared);
    const auto state = toml::parse(local);
    if (!merged || !state) {
        return {};
    }
    for (const auto& [key, value] : state.table()) {
        if (const auto* table = value.as_table()) {
            merged.table().insert_or_assign(key.str(), *table);
        } else if (const auto* array = value.as_array()) {
            merged.table().insert_or_assign(key.str(), *array);
        }
    }
    std::ostringstream output;
    output << merged.table();
    return output.str();
}

} // namespace fbzz::editor
