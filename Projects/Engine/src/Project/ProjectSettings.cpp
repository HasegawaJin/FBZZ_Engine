/// @file    ProjectSettings.cpp
/// @brief   プロジェクト設定の TOML 永続化実装。
/// @author  Hasegawa Jin
/// @date    2026-05-23
/// @note タグ・レイヤーなどエディタとランタイムで共有する設定を読み書きする。失敗時は bool を返す。
#include <Engine/Project/ProjectSettings.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Input/InputActionMap.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/SettingFieldReflect.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include "../Asset/RenderSettings/HybridQualityToml.hpp"
#include "../Util/Files/TomlFloatNormalization.hpp"
#include <toml++/toml.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

namespace fbzz {

std::vector<audio::BusDesc> AudioSettings::BuildBusLayout() const
{
    std::vector<audio::BusDesc> layout =
        buses.empty() ? audio::DefaultBusLayout() : buses;
    // Master の音量はここで masterVolume に一本化する。設定 UI は Master を «全体音量» として
    // 1 本のスライダーで見せるため、バス側にも書けると、どちらが効くか読めなくなる。
    for (audio::BusDesc& desc : layout) {
        if (desc.name == audio::kMasterBusName) {
            desc.volume = masterVolume;
            break;
        }
    }
    return layout;
}

namespace {

float UnitRange(float value)
{
    return std::clamp(value, 0.0f, 1.0f);
}

/// @brief 先頭の # と 6 桁の 16 進数がそろう場合だけ、色を 0xRRGGBB に変換する。
std::optional<std::uint32_t> ParseSplashRgb(std::string_view text)
{
    constexpr std::size_t RGB_LENGTH = 7;
    if (text.size() != RGB_LENGTH || text.front() != '#') {
        return std::nullopt;
    }
    std::uint32_t rgb = 0;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data() + 1, end, rgb, 16);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::nullopt;
    }
    return rgb;
}

/// @brief プレビューと起動時の表示を揃え、壊れた設定で起動を長時間待たせない。
void SanitizeSplash(core::SplashSettings& splash)
{
    const core::SplashSettings defaults;
    if (!ParseSplashRgb(splash.backgroundColor)) {
        splash.backgroundColor = defaults.backgroundColor;
    }
    for (std::string* path : { &splash.backgroundImage, &splash.logo }) {
        if (!core::SplashSettings::IsValidImagePath(*path)) {
            path->clear();
        }
    }

    // NaN は大小比較で丸められないため、先に有限値に戻す。
    if (!std::isfinite(splash.minimumDuration)) {
        splash.minimumDuration = defaults.minimumDuration;
    }
    if (!std::isfinite(splash.fadeDuration)) {
        splash.fadeDuration = defaults.fadeDuration;
    }
    splash.minimumDuration = std::clamp(splash.minimumDuration, 0.0f, core::SplashSettings::MAX_MINIMUM_DURATION);
    splash.fadeDuration = std::clamp(splash.fadeDuration, 0.0f, core::SplashSettings::MAX_FADE_DURATION);
}

/// @brief 保存名のある列挙値・範囲外の値を読み込み後・書き出し前に整える。
/// @note Reflect は型と鍵だけを宣言し、値の範囲はここ 1 か所に集める。IReflector の IntRange / FloatRange は Inspector の表示範囲として他の Component が使っており、TOML 読み込みで丸めると Scene の読み込みまで変わるため使わない。
void Sanitize(ProjectSettings& settings)
{
    settings.physics.hz       = std::clamp(settings.physics.hz, 1, 1000);
    settings.physics.substeps = std::clamp(settings.physics.substeps, 1, 32);

    settings.render.clustered.manyLightSamples = std::clamp(settings.render.clustered.manyLightSamples,
        renderer::MIN_MANY_LIGHT_SAMPLES, renderer::MAX_MANY_LIGHT_SAMPLES);

    // 何も変えていない行と名前の無い行は表に残さない。
    std::vector<renderer::RenderPassOverride> overrides;
    for (renderer::RenderPassOverride& entry : settings.render.graph.passOverrides) {
        std::erase_if(entry.extraReads, [](const std::string& read) { return read.empty(); });
        if (entry.name.empty() || entry.IsDefault()) {
            continue;
        }
        overrides.push_back(std::move(entry));
    }
    settings.render.graph.passOverrides = std::move(overrides);

    settings.audio.masterVolume = UnitRange(settings.audio.masterVolume);
    settings.audio.voiceLimit   = (std::max)(settings.audio.voiceLimit, 4);
    std::vector<audio::BusDesc> buses;
    for (audio::BusDesc& desc : settings.audio.buses) {
        if (desc.name.empty()) {
            continue;
        }
        desc.volume        = UnitRange(desc.volume);
        desc.lowPassCutoff = UnitRange(desc.lowPassCutoff);
        buses.push_back(std::move(desc));
    }
    if (buses.empty()) {
        buses = audio::DefaultBusLayout();
    }
    settings.audio.buses = std::move(buses);

    settings.screen.width  = (std::max)(settings.screen.width, 1);
    settings.screen.height = (std::max)(settings.screen.height, 1);
    settings.app.targetFps = (std::max)(settings.app.targetFps, 0);
    settings.window.width  = (std::max)(settings.window.width, 1);
    settings.window.height = (std::max)(settings.window.height, 1);
    SanitizeSplash(settings.splash);
}

void ReflectGame(scene::IReflector& r, GameProjectConfig& game)
{
    r.BeginObject("project");
    r.Field("name", game.project.name);
    r.Field("default_scene", game.project.defaultScene);
    r.EndObject();

    r.BeginObject("runtime");
    r.Field("start_scene", game.runtime.startScene);
    r.EndObject();

    r.BeginObject("tags");
    r.ListField("list", game.tags);
    r.EndObject();

    // 固定長 32 本。ファイルが短くても足りない分は既定名のまま残す。
    r.BeginObject("layers");
    std::vector<std::string> names(game.layerNames.begin(), game.layerNames.end());
    r.ListField("names", names);
    for (std::size_t i = 0; i < names.size() && i < game.layerNames.size(); ++i) {
        game.layerNames[i] = names[i];
    }
    r.EndObject();
}

void ReflectPhysics(scene::IReflector& r, PhysicsSettings& physics)
{
    r.BeginObject("physics");
    r.Field("hz", physics.hz);
    r.Field("substeps", physics.substeps);
    r.Field("gravity", physics.gravity);
    // ignoreCollisions (整数ペアの配列) は Reflect で表せないため ReadIgnoreCollisions / WriteIgnoreCollisions が持つ。
    r.EndObject();
}

/// @brief RT 要求の真偽値を、TOML の真偽値だけから読み直す。
/// @param[in] renderTable [render] 節。
/// @param[out] request 読み直す RT 要求。真偽値でない値・キーが無い項目は false になる。
/// @note TOML の整数 1 などを bool へ変換して RT を有効化しないため、Reflect の読み込みの後で厳密に読み直す。キーは項目一覧の projectKey。
void ApplyStrictRayRequests(const toml::table& renderTable, renderer::RenderModeRequest& request)
{
    renderer::ForEachSettingField(renderer::RENDER_MODE_REQUEST_FIELDS, [&](const auto& field) {
        if constexpr (std::is_same_v<typename std::remove_cvref_t<decltype(field)>::ValueType, bool>) {
            const auto* value = renderTable.get_as<bool>(field.projectKey);
            request.*(field.member) = value && value->get();
        }
    });
}

void ReflectPassOverrides(scene::IReflector& r, std::vector<renderer::RenderPassOverride>& overrides)
{
    const std::size_t count = r.BeginObjectList("passOverride", overrides.size());
    overrides.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        r.BeginObjectElement(i);
        r.Field("name", overrides[i].name);
        r.Field("enabled", overrides[i].enabled);
        r.Field("allowCulling", overrides[i].allowCulling);
        r.ListField("extraReads", overrides[i].extraReads);
        r.EndObjectElement();
    }
    (void)r.EndObjectList();
}

/// @note [render] はシーンをまたいでも変わらない構成 (パイプライン・シャドウ品質・デバッグ表示・パーティクル予算) だけを持つ。Bloom/SSR 等の «ルック» は PostProcessVolume + PostProcessProfile (.fzdata) の所有。
/// @note render.hybrid は HybridQualityToml (.fzdata と共有) が読み書きするため、ここには含めない。
void ReflectRender(scene::IReflector& r, ProjectSettings& settings)
{
    renderer::RenderSettings& render = settings.render;
    r.BeginObject("render");

    // 項目一覧を持つ節 (パイプライン・RT 要求・影・クラスタリング・ジオメトリ・パーティクル・選択・グラフ) は、キーの綴りも含めて一覧が決める。
    util::ReflectSettingSections(r, render, util::SettingFormat::Project);

    // 読み込み側は GUID 参照のまま保持し、AssetManager の初期化後に解決する。
    const std::string encodedAsset = asset::EncodeGuidRef(settings.renderPipelineAssetPath);
    std::string pipelineAsset = encodedAsset;
    r.Field("pipelineAsset", pipelineAsset);
    if (pipelineAsset != encodedAsset) {
        settings.renderPipelineAssetPath = std::move(pipelineAsset);
    }

    // デバッグ表示の鍵は [render] のまま。保存先を RenderSettings から DebugViewSettings へ移しただけで形式は変えない。
    r.Field("showColliders", settings.debugView.showColliders);
    r.Field("showUIRects", settings.debugView.showUIRects);
    r.Field("showDecalBounds", settings.debugView.showDecalBounds);

    // パスの上書きは要素の追加・削除を伴うリストなので、項目一覧の外で宣言する。
    ReflectPassOverrides(r, render.graph.passOverrides);

    r.EndObject();
}

void ReflectAudio(scene::IReflector& r, AudioSettings& audio)
{
    r.BeginObject("audio");
    r.Field("masterVolume", audio.masterVolume);
    r.Field("voiceLimit", audio.voiceLimit);
    const std::size_t count = r.BeginObjectList("bus", audio.buses.size());
    audio.buses.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        r.BeginObjectElement(i);
        r.Field("name", audio.buses[i].name);
        r.Field("parent", audio.buses[i].parent);
        r.Field("volume", audio.buses[i].volume);
        r.Field("lowPassCutoff", audio.buses[i].lowPassCutoff);
        r.Field("reverb", audio.buses[i].reverb);
        r.EndObjectElement();
    }
    (void)r.EndObjectList();
    r.EndObject();
}

void ReflectApp(scene::IReflector& r, AppSettings& app)
{
    r.BeginObject("app");
    r.Field("targetFps", app.targetFps);
    util::NamedEnumField(r, "renderer", app.rendererBackend,
        [](renderer::RendererBackend backend) { return renderer::ToString(backend); },
        [](std::string_view text) {
            // 終了済みトークンを黙って DX12 へ倒すと、利用者は設定が効いていると誤解したまま動いてしまう。
            if (renderer::IsRetiredBackendToken(text)) {
                FBZZ_LOG_WARN("ProjectSettings: renderer=\"%s\" is no longer supported as of v1.0. "
                              "Starting with DirectX 12 (Docs/design/dx11-removal.md).",
                              std::string(text).c_str());
            }
            return renderer::BackendFromString(text);
        });
    r.EndObject();
}

/// @brief アセットの初期化より前に読むため、画像は GUID に置き換えずパスのまま保存する。
void ReflectSplash(scene::IReflector& r, core::SplashSettings& splash)
{
    using Indicator = core::SplashIndicator;
    r.BeginObject("splash");
    r.Field("enabled", splash.enabled);
    r.Field("background_color", splash.backgroundColor);
    r.Field("background_image", splash.backgroundImage);
    r.Field("logo", splash.logo);
    r.Field("show_engine_logo", splash.showEngineLogo);
    util::NamedEnumField(r, "indicator", splash.indicator,
        [](Indicator indicator) {
            if (indicator == Indicator::NONE) {
                return "none";
            }
            if (indicator == Indicator::BAR) {
                return "bar";
            }
            return "spinner";
        },
        [](std::string_view text) {
            if (text == "none") {
                return Indicator::NONE;
            }
            if (text == "bar") {
                return Indicator::BAR;
            }
            return Indicator::SPINNER;
        });
    r.Field("minimum_duration", splash.minimumDuration);
    r.Field("fade_duration", splash.fadeDuration);
    r.EndObject();
}

void ReflectWindowAndScreen(scene::IReflector& r, ProjectSettings& settings)
{
    r.BeginObject("screen");
    r.Field("width", settings.screen.width);
    r.Field("height", settings.screen.height);
    r.EndObject();

    ReflectApp(r, settings.app);

    r.BeginObject("window");
    r.Field("title", settings.window.title);
    r.Field("width", settings.window.width);
    r.Field("height", settings.window.height);
    r.Field("fullscreen", settings.window.fullscreen);
    r.EndObject();
}

/// @note 旧 [cursor] の lock_mode / visible は持たない。拘束と表示はスクリプトが持つランタイム状態で、設定ファイルは «絵» だけを持つ (CursorAppearance を参照)。
void ReflectCursor(scene::IReflector& r, CursorAppearance& cursor)
{
    r.BeginObject("cursor");
    r.Field("hardware", cursor.hardwareCursor);
    r.BeginObject("shapes");
    for (std::size_t i = 0; i < core::kCursorShapeCount; ++i) {
        CursorAppearance::ShapeImage& entry = cursor.shapes[i];
        r.BeginObject(core::ToString(static_cast<core::CursorShape>(i)));
        r.Field("image", entry.path);
        math::Vector2 hotspot{ entry.hotspotX, entry.hotspotY };
        r.Field("hotspot", hotspot);
        entry.hotspotX = hotspot.x;
        entry.hotspotY = hotspot.y;
        r.EndObject();
    }
    r.EndObject();
    r.EndObject();
}

/// @brief 衝突行列の «ぶつからない組» を読む。
/// @note 32x32 = 1024 個の true を並べても読めないうえ、レイヤーを 1 つ足すたびに差分が全面になるため、無視する組だけを [a, b] の整数ペアで持つ。整数ペアの配列は Reflect で表せない。
void ReadIgnoreCollisions(const toml::table& physicsTable, LayerCollisionMatrix& matrix)
{
    matrix = LayerCollisionMatrix{};
    const toml::array* ignoreArray = physicsTable["ignoreCollisions"].as_array();
    if (!ignoreArray) {
        return;
    }
    for (const auto& entry : *ignoreArray) {
        const toml::array* pair = entry.as_array();
        if (!pair || pair->size() < 2) {
            continue;
        }
        const auto a = (*pair)[0].value<int64_t>();
        const auto b = (*pair)[1].value<int64_t>();
        if (!a || !b) {
            continue;
        }
        matrix.Set(static_cast<int>(*a), static_cast<int>(*b), false);
    }
}

/// @note 対称行列なので下三角 (a <= b) だけ書く。両方書くと、手で片方を消したときに «消したのに効いている» が起きる。
void WriteIgnoreCollisions(const LayerCollisionMatrix& matrix, toml::table& physicsTable)
{
    toml::array ignoreArray;
    for (int a = 0; a < 32; ++a) {
        for (int b = a; b < 32; ++b) {
            if (matrix.CanCollide(a, b)) {
                continue;
            }
            ignoreArray.push_back(toml::array{ static_cast<int64_t>(a), static_cast<int64_t>(b) });
        }
    }
    physicsTable.insert_or_assign("ignoreCollisions", std::move(ignoreArray));
}

} // namespace

bool core::SplashSettings::IsValidImagePath(const std::string& path)
{
    if (path.empty()) {
        return true;
    }
    if (asset::ClassifyAssetPath(path) != asset::AssetKind::Texture) {
        return false;
    }

    // Windows では「\」も区切り。絶対パス、別ドライブ、親階層と末尾の空白・ドットを除く。
    const std::string normalized = util::path_util::NormalizePathSeparators(path, false);
    if (!normalized.starts_with("Assets/") || normalized.find(':') != std::string::npos) {
        return false;
    }
    if (normalized.find('\0') != std::string::npos) {
        return false;
    }
    for (const std::filesystem::path& part : util::path_util::FromUtf8(normalized)) {
        if (part.native().ends_with('.') || part.native().ends_with(' ')) {
            return false;
        }
    }
    return true;
}

std::uint32_t core::SplashSettings::BackgroundRgb() const
{
    return ParseSplashRgb(backgroundColor).value_or(0x0B0E13u);
}

void CursorAppearance::Apply(const std::string& projectRoot) const
{
    // 先に全部畳む。前のプロジェクト / 前の Play で読んだ絵が «設定を空にしても
    // 残り続ける» のを防ぐ。
    core::Cursor::ClearShapeImages();
    if (!hardwareCursor) {
        return;
    }

    const std::filesystem::path root(projectRoot);
    for (std::size_t i = 0; i < core::kCursorShapeCount; ++i) {
        const ShapeImage& entry = shapes[i];
        if (entry.path.empty()) {
            continue;
        }

        std::filesystem::path full(entry.path);
        if (full.is_relative() && !root.empty()) {
            full = root / full;
        }
        core::Cursor::SetShapeImage(static_cast<core::CursorShape>(i),
                                    full.string().c_str(), entry.hotspotX, entry.hotspotY);
    }
}

ProjectSettings ProjectSettings::Default()
{
    ProjectSettings ps;
    ps.game.project.defaultScene = "Assets/Scenes/Main.scene";
    ps.game.runtime.startScene   = "Assets/Scenes/Main.scene";
    ps.game.tags = { "Untagged", "Respawn", "Finish", "EditorOnly",
                     "MainCamera", "Player", "GameController" };
    ps.game.layerNames = {
        "Default", "TransparentFX", "Ignore Raycast", "", "Water", "UI",
        "", "", "", "", "", "", "", "", "", "",
        "", "", "", "", "", "", "", "", "", "",
        "", "", "", "", "", ""
    };
    ps.physics.hz       = 60;
    ps.physics.substeps = 1;
    ps.physics.gravity  = { 0.0f, -9.81f, 0.0f };
    return ps;
}

bool ProjectSettings::Load(const std::string& path)
{
    std::string text;
    if (!util::file_io::ReadText(path, text)) {
        // Load 失敗時に既存設定を代入で破棄すると、呼び出し側が保持していた設定や UI 参照まで巻き戻る。
        // 失敗は bool で伝え、現在の設定はそのまま残す。
        FBZZ_LOG_WARN("ProjectSettings: read failed: %s", path.c_str());
        return false;
    }

    if (!LoadFromToml(text)) {
        return false;
    }

    // 入力バインド
    // ProjectSettings.toml と同じディレクトリの Input.inputactions を読む。別ファイルなのは、
    // バインド定義の配列が深く混ぜると読みにくいのと、プレイヤーが実行時に書き換える対象で
    // 開発者向け設定とは更新頻度も責務も違うため。
    // 読めなくても Load 全体は失敗させない。入力ファイルは無くて当然 (既定バインドで動く) で、
    // ここで false を返すとプロジェクト設定自体が読めなかった扱いになる。
    {
        const std::filesystem::path settingsPath = util::path_util::FromUtf8(path);
        const std::filesystem::path inputPath =
            settingsPath.has_parent_path()
                ? settingsPath.parent_path() / "Input.inputactions"
                : std::filesystem::path("Input.inputactions");
        // 既定バインドは Move/Look/Jump/Attack/Dodge/Interact/Pause のみで、メニューが使う
        // Submit/Cancel が無い。このファイルが配布物から抜けると «UI だけ反応しない» のに
        // 記録が残らないため、無いことを名指しで警告する。
        std::error_code ec;
        if (!std::filesystem::exists(inputPath, ec)) {
            FBZZ_LOG_WARN("ProjectSettings: %s was not found. "
                          "Input falls back to the default bindings (Submit / Cancel are not in the defaults, "
                          "so menu confirm and back stop working)",
                          util::path_util::ToUtf8(inputPath).c_str());
        } else {
            (void)input::InputActionMap::LoadFromFile(util::path_util::ToUtf8(inputPath));
        }
    }

    return true;
}

void ProjectSettings::Reflect(scene::IReflector& reflector)
{
    ReflectGame(reflector, game);
    ReflectPhysics(reflector, physics);
    ReflectRender(reflector, *this);
    ReflectAudio(reflector, audio);
    ReflectWindowAndScreen(reflector, *this);
    ReflectSplash(reflector, splash);
    ReflectCursor(reflector, cursor);

    reflector.BeginObject("ui");
    reflector.Field("default_font", ui.defaultFontPath);
    reflector.EndObject();
}

bool ProjectSettings::LoadFromToml(std::string_view text)
{
    const std::string path = "<memory>";
    auto result = toml::parse(text);
    if (!result) {
        FBZZ_LOG_WARN("ProjectSettings: parse failed: %s", path.c_str());
        return false;
    }
    const toml::table& tbl = result.table();

    // 型が壊れたファイルは何も適用せず失敗にする。Reflect は失敗を返せないため、適用の前に調べる。
    renderer::HybridQualitySettings hybridQuality;
    if (const auto* node = tbl["render"]["hybrid"].node()) {
        const auto* quality = node->as_table();
        if (!quality || !asset::LoadHybridQuality(*quality, hybridQuality)) {
            FBZZ_LOG_WARN("ProjectSettings: invalid render.hybrid quality: %s", path.c_str());
            return false;
        }
    }
    if (const auto* node = tbl["render"]["pipelineAsset"].node()) {
        if (!node->as_string()) {
            FBZZ_LOG_WARN("ProjectSettings: render.pipelineAsset must be a string: %s", path.c_str());
            return false;
        }
    }

    // キーが無いときに現在値を引き継がない項目。別プロジェクトの RT 要求やパイプライン指定を持ち越さない。
    renderPipelineAssetPath.clear();
    render.modeRequest   = {};
    render.hybridQuality = hybridQuality;
    splash = {};
    const toml::table* renderTable = tbl["render"].as_table();
    if (renderTable) {
        render.plan.pipeline         = renderer::RenderingPipeline::Forward;
        render.geometry.drawMode = renderer::GeometryDrawMode::CPU;
        render.graph.schedulePolicy   = renderer::RenderGraphSchedulePolicy::RegistrationOrder;
    }
    if (const toml::table* physicsTable = tbl["physics"].as_table()) {
        ReadIgnoreCollisions(*physicsTable, physics.collisionMatrix);
    }

    // 一覧は «セクションごと無い» ときに空へ置き換わる。ファイルに無いセクションは現在値を残す。
    const std::vector<audio::BusDesc> previousBuses = audio.buses;
    const std::vector<renderer::RenderPassOverride> previousOverrides = render.graph.passOverrides;

    util::TomlReadReflector reader(tbl);
    Reflect(reader);

    if (!tbl["audio"].is_table()) {
        audio.buses = previousBuses;
    }
    if (!renderTable) {
        render.graph.passOverrides = previousOverrides;
    }
    else {
        ApplyStrictRayRequests(*renderTable, render.modeRequest);
    }

    Sanitize(*this);
    return true;
}

bool ProjectSettings::Save(const std::string& path) const
{
    if (!renderer::IsHybridQualityValid(render.hybridQuality)) {
        FBZZ_LOG_WARN("ProjectSettings: invalid Hybrid quality cannot be saved: %s", path.c_str());
        return false;
    }
    return util::file_io::WriteText(path, ToToml());
}

std::string ProjectSettings::ToToml() const
{
    // Reflect は読み込みと共用で非 const。範囲外の値を書き出さないよう、整えた複製を書く。
    ProjectSettings normalized = *this;
    Sanitize(normalized);

    toml::table root;
    util::TomlWriteReflector writer(root);
    normalized.Reflect(writer);

    // Reflect で表せない 2 項目。ignoreCollisions は整数ペア、hybrid は .fzdata と共有の ReflectHybridQuality。
    if (toml::table* physicsTable = root["physics"].as_table()) {
        WriteIgnoreCollisions(normalized.physics.collisionMatrix, *physicsTable);
    }
    if (toml::table* renderTable = root["render"].as_table()) {
        toml::table hybridQuality;
        asset::SaveHybridQuality(normalized.render.hybridQuality, hybridQuality);
        renderTable->insert_or_assign("hybrid", std::move(hybridQuality));
    }

    util::NormalizeTomlFloats(root);

    std::ostringstream ss;
    ss << root;
    return ss.str();
}

} // namespace fbzz
