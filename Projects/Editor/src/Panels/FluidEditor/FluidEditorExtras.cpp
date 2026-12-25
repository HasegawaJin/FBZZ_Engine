/// @file    FluidEditorExtras.cpp
/// @brief   テンプレート一覧・Baked タブ・自動保存の実装 (状態はこの翻訳単位に閉じる)
/// @author  Hasegawa Jin
/// @date    2026-09-12
///
/// @note 焼き上がりはディスクから読み直す。Atlas を引き取れるのは «id を知っている 1 人» だけ
/// @note (TakeBakedVolumeFlipbook は 1 度きり) なので、Volume Flipbook Baker パネルと同時に開くと
/// @note どちらかが空を掴む。隣に残る PNG を読めば誰が焼いても同じ絵が出る。
#include "FluidEditorExtras.hpp"

#include "FluidEditorInternal.hpp"

#include "VolumeFlipbookComparePreview.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Editor/Fluid/Authoring/FluidRecipeWidgets.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Fluid/Baking/FluidBaker.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Fluid/Solver/FluidSolver.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/VFX/Textures/SixWayLighting.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/VFX/ParticleSimulationRuntime.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Physics/World/World.hpp>
#include <imgui.h>

#include <DirectXTex.h>
#include <Editor/Util/ComScope.hpp>
#include <Editor/UI/Localization.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::fluideditor {
namespace {

/// @note 名前を長く取るのは、Editor が Unity ビルド (複数の .cpp が 1 翻訳単位へ入る) で
/// @note 無名名前空間の名前が隣のファイルと衝突しうるため。
constexpr const char* kFluidGalleryPopupId  = "New Fluid from Template##fluid_template_gallery";
constexpr const char* kFluidSaveAsPopupId   = "Save Fluid As##fluid_save_as";
constexpr const char* kFluidTemplateFolder  = "Assets/Templates/Fluid";
/// @note 守るのは Fluid だけではない。Templates の下は «作り始めの原本» という約束で置いてある。
constexpr const char* kFluidTemplateRoot    = "Assets/Templates";
constexpr const char* kFluidExtension       = ".fluid";

/// @note サムネイルは «どんな絵が出るか» が分かれば足りる。焼きと同じ格子で解くと 1 枚で数秒かかる。
constexpr int   kFluidThumbGrid      = 40;
constexpr int   kFluidThumbImage     = 72;
constexpr int   kFluidThumbSteps     = 6;
constexpr float kFluidThumbWarmupCap = 0.4f;
constexpr int   kFluidThumbParticles = 1200;
constexpr int   kFluidGalleryMaxThumbs = 48;

constexpr float kFluidAutoSaveDelay = 3.0f;

std::string FluidExtrasTrim(const std::string& text)
{
    std::size_t first = 0;
    while (first < text.size() && (text[first] == ' ' || text[first] == '\t')) {
        ++first;
    }
    std::size_t last = text.size();
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t')) {
        --last;
    }
    return text.substr(first, last - first);
}

/// @name 焼いた Atlas の読み直し

struct FluidExtrasImage {
    std::vector<std::uint8_t> rgba; ///< RGBA8 のピクセル列。行優先で width * height * 4 バイト。
    std::uint32_t width = 0; ///< 画像の幅 [px]。
    std::uint32_t height = 0; ///< 画像の高さ [px]。

    [[nodiscard]] bool Valid() const { return width > 0 && height > 0 && !rgba.empty(); }
};

/// @note PNG / DDS を RGBA8 で読む。DDS は BC を展開する。読めなければ false。
bool FluidExtrasLoadRgba8(const std::filesystem::path& file, FluidExtrasImage& out)
{
    if (!util::file_io::Exists(util::path_util::ToUtf8(file))) {
        return false;
    }

    const ComScope com;
    const std::wstring native = file.wstring();
    const std::string extension = util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(file.extension()));
    DirectX::ScratchImage loaded;
    DirectX::TexMetadata metadata{};
    const HRESULT hr = asset::ClassifyAssetExtension(extension) == asset::AssetKind::CompressedTexture
        ? DirectX::LoadFromDDSFile(native.c_str(), DirectX::DDS_FLAGS_NONE, &metadata, loaded)
        : DirectX::LoadFromWICFile(native.c_str(), DirectX::WIC_FLAGS_NONE, &metadata, loaded);
    if (FAILED(hr)) {
        return false;
    }

    const DirectX::Image* image = loaded.GetImage(0, 0, 0);
    if (image == nullptr) {
        return false;
    }
    DirectX::ScratchImage converted;
    if (DirectX::IsCompressed(image->format)) {
        if (FAILED(DirectX::Decompress(*image, DXGI_FORMAT_R8G8B8A8_UNORM, converted))) {
            return false;
        }
        image = converted.GetImage(0, 0, 0);
    } else if (image->format != DXGI_FORMAT_R8G8B8A8_UNORM) {
        if (FAILED(DirectX::Convert(*image, DXGI_FORMAT_R8G8B8A8_UNORM, DirectX::TEX_FILTER_DEFAULT,
                                    DirectX::TEX_THRESHOLD_DEFAULT, converted))) {
            return false;
        }
        image = converted.GetImage(0, 0, 0);
    }
    if (image == nullptr || image->pixels == nullptr) {
        return false;
    }

    out.width = static_cast<std::uint32_t>(image->width);
    out.height = static_cast<std::uint32_t>(image->height);
    const std::size_t rowBytes = static_cast<std::size_t>(out.width) * 4;
    out.rgba.resize(rowBytes * out.height);
    // 行の間隔は 4·幅 とは限らない (DirectXTex はアライメントを取る)。
    for (std::uint32_t y = 0; y < out.height; ++y)
        std::memcpy(out.rgba.data() + static_cast<std::size_t>(y) * rowBytes,
                    image->pixels + static_cast<std::size_t>(y) * image->rowPitch, rowBytes);
    return true;
}

/// @note 候補を順に試して最初に読めたものを返す (PNG が «直せる原本»、DDS が実行時のもの)。
bool FluidExtrasLoadFirst(const std::vector<std::filesystem::path>& candidates, FluidExtrasImage& out,
                          std::string& outPath)
{
    for (const std::filesystem::path& file : candidates) {
        if (!FluidExtrasLoadRgba8(file, out)) {
            continue;
        }
        outPath = util::path_util::ToUtf8(file);
        return true;
    }
    return false;
}

/// @name サムネイル (プリセットを数コマだけ解く)

struct FluidThumbResult {
    int index = 0; ///< ギャラリー entries 内の対応する添字。
    asset::FluidFrameImage image; ///< ワーカーが生成したサムネイル画像。
    fluid::FluidShading shading = fluid::FluidShading::Smoke; ///< サムネイルを描いたシェーディング種別。
};

/// @brief ギャラリーのサムネイル生成 (ワーカー) とメインスレッドの連絡口。
/// @note スレッド構成: ワーカーが 1 本、プリセットを順に数コマだけ解いて絵を作り、Push で積む。メインは毎フレーム Take で受け取り、GPU へ上げる (GPU の操作はメインだけ)。
/// @note 用語: データ競合とは、2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態で、C++ では未定義動作になる。以下の atomic と mutex はこれを避けるために使う。
struct FluidThumbChannel {
    /// @note メインが true にし、ワーカーが 1 件ごとに読む「中止の合図」。メモリオーダー (書き込みが他スレッドからいつ見えるかの約束) は relaxed: 気づくのが少し遅れても害が無く、他のデータの受け渡しに使わないため。
    std::atomic<bool> cancel{ false };
    /// @note ワーカーが最後に release で true にし、メインが acquire で読む。true と見えたら、ワーカーがそれ以前に Push した結果が全て見える。true を見たメインは worker を join してよい (ワーカーはもう共有データを触らない)。
    std::atomic<bool> done{ false };
    /// @note mutex が守るのは ready だけ。ワーカーの Push とメインの Take (swap) が同時に vector を変更して壊れるのを防ぐ。ロックは 1 本で、保持中に重い処理 (解く・描く) はしない。ロック順の決まりは無い。
    std::mutex mutex; ///< ready を守るミューテックス。
    std::vector<FluidThumbResult> ready; ///< 完成してメインスレッドが未回収のサムネイル。

    [[nodiscard]] bool Cancelled() const { return cancel.load(std::memory_order_relaxed); }

    void Push(FluidThumbResult&& item)
    {
        // Push: ワーカーから呼ばれ、できたサムネイルを箱へ積む。ロックの中では vector への追加だけを行う。
        std::lock_guard<std::mutex> lock(mutex);
        ready.push_back(std::move(item));
    }

    [[nodiscard]] std::vector<FluidThumbResult> Take()
    {
        // Take: メインスレッドから呼ばれ、溜まった結果を全部取り出す。ロックの中では swap だけを行い、取り出した後の処理 (画像の取り込み) はロックの外で行う (長く持つとワーカーの Push が待たされる)。
        std::vector<FluidThumbResult> taken;
        std::lock_guard<std::mutex> lock(mutex);
        taken.swap(ready);
        return taken;
    }
};

struct FluidThumbRequest {
    int index = 0; ///< 結果の書き込み先になる entries の添字。
    fluid::FluidRecipe recipe; ///< サムネイル用に縮小したレシピ。
};

fluid::FluidRecipe FluidExtrasThumbnailRecipe(const fluid::FluidRecipe& source)
{
    fluid::FluidRecipe recipe = source;
    recipe.render.shading = fluid::EffectiveShading(recipe);
    recipe.output.duration = (std::max)(recipe.output.duration, 0.05f);
    recipe.liquid.maxParticles = (std::min)(recipe.liquid.maxParticles, kFluidThumbParticles);
    return recipe;
}

void FluidExtrasSolveThumbnail(const fluid::FluidRecipe& recipe, asset::FluidFrameImage& out)
{
    // 山場が来るあたり (尺の半ば) の 1 コマを出す。頭のコマはどのプリセットもほぼ空。
    const float dt = recipe.output.duration / static_cast<float>(kFluidThumbSteps * 2);
    float warmup = std::clamp(recipe.output.warmup, 0.0f, kFluidThumbWarmupCap);
    if (IsGasKind(recipe.kind)) {
        fluid::FluidGasSolver solver;
        solver.Reset(recipe, kFluidThumbGrid, kFluidThumbGrid, 1);
        while (warmup > 1.0e-6f) {
            const float step = (std::min)(dt, warmup);
            solver.Advance(step);
            warmup -= step;
        }
        for (int i = 0; i < kFluidThumbSteps; ++i) {
            solver.Advance(dt);
        }
        asset::RenderFluidGasFrame(solver, recipe, kFluidThumbImage, dt, out);
        return;
    }
    fluid::FluidLiquidSolver solver;
    solver.Reset(recipe);
    while (warmup > 1.0e-6f) {
        const float step = (std::min)(dt, warmup);
        solver.Advance(step);
        warmup -= step;
    }
    for (int i = 0; i < kFluidThumbSteps; ++i) {
        solver.Advance(dt);
    }
    asset::RenderFluidLiquidFrame(solver, recipe, kFluidThumbImage, dt, out);
}

void FluidExtrasThumbnailWorker(std::vector<FluidThumbRequest> requests,
                                std::shared_ptr<FluidThumbChannel> channel)
{
    // FluidExtrasThumbnailWorker: サムネイル用ワーカースレッドの本体。requests (値でもらったコピー) を順に解いて Push する。
    // メインと共有するのは channel だけ。ギャラリーの entries など、メインが書き換えるデータには触らない。
    // どの経路で終わっても (中止でも) 最後に done を立てるので、メインは終了を取りこぼさない。
    // Texture 形状の発生源は画像を WIC で読む。COM を初期化していないスレッドでは読めず、
    // «板の形に湧く» 別の絵になってしまう。
    // このスレッドで COM (Windows の部品呼び出し規約) を初期化する。ComScope が生きている間だけ有効で、スコープを抜けると片付ける。COM はスレッドごとの初期化が必要で、していないスレッドから WIC を呼ぶと失敗する。
    const ComScope com;
    for (const FluidThumbRequest& request : requests) {
        // 1 件解く前に、中止の合図を確認する。ギャラリーが閉じられた場合などに、残りの重い計算を省く。
        if (channel->Cancelled()) {
            break;
        }
        FluidThumbResult result;
        result.index = request.index;
        result.shading = request.recipe.render.shading;
        FluidExtrasSolveThumbnail(request.recipe, result.image);
        channel->Push(std::move(result));
    }
    // 完了の印。release で書くので、ここまでの Push がメインから見える。これより後でワーカーは channel を触らない。
    channel->done.store(true, std::memory_order_release);
}

/// @note 焼いた絵をエンジンと同じブレンドで市松の上へ重ねた不透明な色 (FluidPreviewCache と同じ式)。
void FluidExtrasComposite(const float* rgba, int x, int y, fluid::FluidShading shading, float out[3])
{
    const float background = (((x / 8) + (y / 8)) & 1) != 0 ? 0.22f : 0.12f;
    const bool premultiplied = asset::FluidShadingIsPremultiplied(shading);
    const bool additive = shading == fluid::FluidShading::Glow;
    for (int c = 0; c < 3; ++c) {
        float value = 0.0f;
        if (premultiplied) {
            value = rgba[c] + background * (1.0f - rgba[3]);
        } else if (additive) {
            value = background + rgba[c] * rgba[3];
        } else {
            value = rgba[c] * rgba[3] + background * (1.0f - rgba[3]);
        }
        out[c] = (std::min)(value, 1.0f);
    }
}

/// @name テンプレート一覧

enum class FluidGallerySection : std::uint8_t { Gas = 0, Liquid, User };

struct FluidGalleryEntry {
    std::string label; ///< 一覧に出す名前。
    std::string description; ///< 一覧に出す説明文。
    /// @note ユーザーテンプレートの元ファイル (組み込みは空)。
    std::string sourcePath; ///< ユーザーテンプレートの元ファイルパス。組み込みなら空。
    fluid::FluidRecipe recipe; ///< このエントリが表すレシピ。
    FluidGallerySection section = FluidGallerySection::Gas; ///< 所属する一覧の節。
    bool valid = true; ///< レシピを読み込めたなら true。

    fluid::FluidShading shading = fluid::FluidShading::Smoke; ///< サムネイルのシェーディング種別。
    asset::FluidFrameImage image; ///< 生成済みのサムネイル画像 (CPU 側)。
    bool hasImage = false; ///< image が有効なら true。
    bool uploaded = false; ///< texture へアップロード済みなら true。
    renderer::ResourceHandle<renderer::TextureTag> texture; ///< サムネイルの GPU テクスチャ。
    void* textureId = nullptr; ///< ImGui に渡すテクスチャ ID。未アップロードなら null。
};

/// @brief テンプレート一覧の状態。サムネイルのテクスチャを持つので、この状態自身が GPU 資源の持ち主になる。
/// @note entries の要素は移動されるため、要素ではなく状態を登録する。デバイスのリセットでは全サムネイルを返し、
/// @note FluidExtrasTickThumbnails が絵 (hasImage) から載せ直す。
struct FluidGalleryState : private renderer::IGpuResourceOwner {
    bool openRequest = false; ///< 次フレームでモーダルを開くなら true。
    std::vector<FluidGalleryEntry> entries; ///< 一覧のエントリ。
    int selected = -1; ///< 選択中のエントリ添字。未選択は -1。
    std::string name; ///< 作成するアセット名の入力欄。
    std::string directory; ///< 保存先ディレクトリの入力欄。
    std::string error; ///< 直近の作成エラー。なければ空。
    /// @note スレッドの寿命: FluidExtrasBuildEntries で起動し、FluidExtrasTickThumbnails (完了後)・FluidExtrasStopThumbnailWorker (中止)・デストラクターのどれかで必ず join する。同時に走るのは 1 本だけ。
    std::thread worker; ///< サムネイル生成のワーカースレッド。
    /// @note メインだけが代入・reset する。ワーカーは起動時に渡されたコピーを使うので、メインが reset しても、ワーカーが終わるまで Channel は生き残る。
    std::shared_ptr<FluidThumbChannel> channel; ///< ワーカーからメインスレッドへ結果を渡す口。
    renderer::ResourceOwnerBinding binding; ///< 登録先の Manager との結び付き。

    FluidGalleryState() = default;
    FluidGalleryState(const FluidGalleryState&) = delete;
    FluidGalleryState& operator=(const FluidGalleryState&) = delete;

    /// @note 先に登録を外す。Manager が既に無ければ GPU 資源には触らず、裏のスレッドを畳むだけで済む。
    ~FluidGalleryState()
    {
        // スレッドの寿命: 破棄の前に、必ずワーカーへ中止を頼んで join する。ワーカーが動いたまま破棄すると、std::thread が joinable のまま破棄されて std::terminate になる。
        // ワーカーは Channel だけを触る (この状態への参照を持たない) ので、join さえすれば他のメンバーの破棄順を気にしなくてよい。
        binding.Unbind();
        if (channel != nullptr) {
            channel->cancel.store(true, std::memory_order_relaxed);
        }
        if (worker.joinable()) {
            worker.join();
        }
    }

    /// @brief 使う入口で呼ぶ。この Manager の持ち主として自分を登録する。
    /// @param[in] resources 登録先の Manager。
    void BindResources(renderer::ResourceManager& resources) { binding.Bind(resources, *this); }

private:
    void CreateResources(renderer::ResourceManager&) override
    {
        // サムネイルは FluidExtrasTickThumbnails が絵から載せ直す。
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        for (FluidGalleryEntry& entry : entries) {
            if (entry.texture.IsValid()) {
                resources.Release(entry.texture);
            }
            entry.texture = {};
            entry.textureId = nullptr;
            entry.uploaded = false;
        }
    }
};

const char* FluidExtrasPresetDescription(asset::FluidPreset preset)
{
    switch (preset) {
    case asset::FluidPreset::Smoke:
        return LOCT("One puff that spreads and fades. Lifetime playback.");
    case asset::FluidPreset::Fire:
        return LOCT("Fuel burns into heat and soot. Loops.");
    case asset::FluidPreset::Explosion:
        return LOCT("A burst of heat and expansion, then a rolling cloud.");
    case asset::FluidPreset::Steam:
        return LOCT("Thin hot vapour rising in a column. Loops.");
    case asset::FluidPreset::DustBurst:
        return LOCT("Heavy ground dust pushed outwards along a floor.");
    case asset::FluidPreset::Ink:
        return LOCT("Dense fluid curling in still water.");
    case asset::FluidPreset::MagicWisp:
        return LOCT("Glowing haze drifting on noise. Additive, loops.");
    case asset::FluidPreset::HeatHaze:
        return LOCT("Velocity as a distortion map (no colour). Loops.");
    case asset::FluidPreset::WaterSplash:
        return LOCT("Droplets thrown up and falling back to the floor.");
    case asset::FluidPreset::WaterJet:
        return LOCT("A continuous jet of particles. Loops.");
    case asset::FluidPreset::BloodBurst:
        return LOCT("Thick cohesive droplets, short and heavy.");
    case asset::FluidPreset::LavaBlob:
        return LOCT("Viscous glowing liquid that slumps and sticks.");
    case asset::FluidPreset::PlasmaBurst:
        return LOCT("The air an arc blows apart: a blue-white ball, gone in a breath.");
    case asset::FluidPreset::ArcHaze:
        return LOCT("What an arc leaves behind: thin blue haze drifting on noise. Loops.");
    case asset::FluidPreset::GroundRing:
        return LOCT("A spreading dust ring for landings and ground impacts.");
    case asset::FluidPreset::ColdMist:
        return LOCT("Low blue-white mist for frost, ice breaks and cold exhaust.");
    case asset::FluidPreset::ChargeVortex:
        return LOCT("A luminous spiral gathering into the centre before release.");
    case asset::FluidPreset::EmberBurst:
        return LOCT("Five hot wisps thrown upwards, then fading.");
    case asset::FluidPreset::SigilFlare:
        return LOCT("Two luminous seals igniting in sequence and fraying outwards.");
    case asset::FluidPreset::Count:
    default:
        return "";
    }
}

ImU32 FluidExtrasFallbackColor(const FluidGalleryEntry& entry)
{
    if (!entry.valid) {
        return IM_COL32(120, 56, 48, 255);
    }
    switch (entry.shading) {
    case fluid::FluidShading::Fire:
        return IM_COL32(152, 82, 36, 255);
    case fluid::FluidShading::Glow:
        return IM_COL32(92, 74, 150, 255);
    case fluid::FluidShading::Distortion:
        return IM_COL32(58, 108, 110, 255);
    case fluid::FluidShading::Liquid:
        return IM_COL32(52, 84, 130, 255);
    case fluid::FluidShading::Smoke:
    default:
        return IM_COL32(84, 84, 90, 255);
    }
}

void FluidExtrasStopThumbnailWorker(FluidGalleryState& gallery)
{
    // FluidExtrasStopThumbnailWorker: メインスレッドで、サムネイルのワーカーを中止して終わるまで待つ。
    // 手順: 中止の合図 → join で終了を待つ → channel を手放す。ワーカーは 1 件の解きが終わってから合図に気づくので、join は最大でプリセット 1 件を解く時間だけ待つ。
    if (gallery.channel != nullptr) {
        gallery.channel->cancel.store(true, std::memory_order_relaxed);
    }
    if (gallery.worker.joinable()) {
        gallery.worker.join();
    }
    gallery.channel.reset();
}

void FluidExtrasReleaseThumbnails(EditorContext& ctx, FluidGalleryState& gallery)
{
    for (FluidGalleryEntry& entry : gallery.entries) {
        if (entry.texture.IsValid() && ctx.resources != nullptr) {
            ctx.resources->Release(entry.texture);
        }
        entry.texture = {};
        entry.textureId = nullptr;
        entry.uploaded = false;
    }
}

void FluidExtrasCloseGallery(EditorContext& ctx, FluidGalleryState& gallery)
{
    FluidExtrasStopThumbnailWorker(gallery);
    FluidExtrasReleaseThumbnails(ctx, gallery);
    gallery.entries.clear();
    gallery.selected = -1;
}

void FluidExtrasBuildEntries(EditorContext& ctx, FluidGalleryState& gallery)
{
    FluidExtrasCloseGallery(ctx, gallery);

    for (int i = 0; i < static_cast<int>(asset::FluidPreset::Count); ++i) {
        const auto preset = static_cast<asset::FluidPreset>(i);
        FluidGalleryEntry entry;
        entry.label = asset::FluidPresetName(preset);
        entry.description = FluidExtrasPresetDescription(preset);
        entry.recipe = asset::MakeFluidPreset(preset);
        entry.shading = fluid::EffectiveShading(entry.recipe);
        entry.section = IsLiquidKind(entry.recipe.kind) ? FluidGallerySection::Liquid
                                                                     : FluidGallerySection::Gas;
        gallery.entries.push_back(std::move(entry));
    }

    if (!ctx.projectRoot.empty()) {
        const std::filesystem::path folder =
            util::path_util::FromUtf8(ctx.projectRoot) / kFluidTemplateFolder;
        if (util::dir_util::IsDirectory(util::path_util::ToUtf8(folder))) {
            for (const std::filesystem::path& file : util::dir_util::ListFilesRecursive(folder)) {
                if (util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(file.extension())) != kFluidExtension) {
                    continue;
                }
                FluidGalleryEntry entry;
                entry.section = FluidGallerySection::User;
                entry.label = util::path_util::ToUtf8(file.stem());
                entry.sourcePath = util::path_util::ToUtf8(file);
                std::string error;
                entry.valid = asset::LoadFluidRecipe(entry.sourcePath, entry.recipe, &error);
                entry.description = entry.valid ? NormalizeAssetPath(entry.sourcePath)
                                                : LOCT("Cannot read this template: ") + error;
                entry.shading = fluid::EffectiveShading(entry.recipe);
                gallery.entries.push_back(std::move(entry));
            }
        }
    }

    std::vector<FluidThumbRequest> requests;
    for (int i = 0; i < static_cast<int>(gallery.entries.size()); ++i) {
        if (static_cast<int>(requests.size()) >= kFluidGalleryMaxThumbs) {
            break;
        }
        const FluidGalleryEntry& entry = gallery.entries[static_cast<std::size_t>(i)];
        if (!entry.valid) {
            continue;
        }
        FluidThumbRequest request;
        request.index = i;
        request.recipe = FluidExtrasThumbnailRecipe(entry.recipe);
        requests.push_back(std::move(request));
    }
    if (requests.empty()) {
        return;
    }
    // ワーカーを起動する。requests を move で渡す (以降メインは触らない)。最大件数は kFluidGalleryMaxThumbs で、解く量を抑えている。
    // std::thread の構築は、それ以前のメインの書き込みをワーカーから見えるようにする同期点になる。
    gallery.channel = std::make_shared<FluidThumbChannel>();
    gallery.worker = std::thread([requests = std::move(requests), shared = gallery.channel]() mutable {
        FluidExtrasThumbnailWorker(std::move(requests), shared);
    });
}

/// @note 解けた絵を取り込み、まだ載せていないものを GPU へ上げる。
void FluidExtrasTickThumbnails(EditorContext& ctx, FluidGalleryState& gallery)
{
    // FluidExtrasTickThumbnails: メインスレッドで毎フレーム呼ばれる。ワーカーが作ったサムネイルを受け取り、GPU へ上げる。
    // 受け取り (Take) と、完了した worker の join はここで行う。join は done を確認してから呼ぶので待たない。
    if (gallery.channel != nullptr) {
        // 先に done を読む。acquire で true と見えたなら、ワーカーの Push は全て済んでいるので、この後の Take が最後の 1 件まで取り出せる。
        // 逆順 (Take してから done を読む) だと、Take と done の確認の間にワーカーが最後の Push と done の store を済ませたとき、その 1 件が channel と一緒に捨てられる (最後のサムネイルが載らない)。
        // done が false のときは、まだワーカーが Push しうるので、取りこぼした分は次のフレームの Take が拾う。
        const bool workerFinished = gallery.channel->done.load(std::memory_order_acquire);
        for (FluidThumbResult& item : gallery.channel->Take()) {
            if (item.index < 0 || item.index >= static_cast<int>(gallery.entries.size())) {
                continue;
            }
            FluidGalleryEntry& entry = gallery.entries[static_cast<std::size_t>(item.index)];
            entry.image = std::move(item.image);
            entry.shading = item.shading;
            entry.hasImage = entry.image.size > 0;
            entry.uploaded = false;
        }
        // ワーカーが完了していれば join して片付ける。join の時点でワーカーはもう共有データを触らず、上の Take で全件を受け取り済みなので、channel を手放してよい。
        if (workerFinished) {
            if (gallery.worker.joinable()) {
                gallery.worker.join();
            }
            gallery.channel.reset();
        }
    }
    if (ctx.resources == nullptr || ctx.imguiRenderer == nullptr) {
        return;
    }

    gallery.BindResources(*ctx.resources);
    std::vector<std::uint8_t> pixels;
    for (FluidGalleryEntry& entry : gallery.entries) {
        if (!entry.hasImage || entry.uploaded) {
            continue;
        }
        const int size = entry.image.size;
        const std::size_t pixelCount = static_cast<std::size_t>(size) * static_cast<std::size_t>(size);
        if (size <= 0 || entry.image.rgba.size() < pixelCount * 4) {
            continue;
        }
        if (!entry.texture.IsValid()) {
            const auto side = static_cast<std::uint32_t>(size);
            entry.texture = ctx.resources->RenderTargets().CreateDynamicTexture(side, side,
                                                                renderer::DynamicTextureFormat::RGBA8);
            if (!entry.texture.IsValid()) {
                // 未対応バックエンド。以降は作り直さず、呼び手が色の四角を描く。
                entry.hasImage = false;
                continue;
            }
            entry.textureId = ctx.imguiRenderer->GetImTextureID(entry.texture, *ctx.resources);
        }
        renderer::ITexture* gpu = ctx.resources->Get(entry.texture);
        if (gpu == nullptr || entry.textureId == nullptr) {
            continue;
        }
        pixels.resize(pixelCount * 4);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const std::size_t pixel = static_cast<std::size_t>(y) * static_cast<std::size_t>(size)
                                        + static_cast<std::size_t>(x);
                float color[3];
                FluidExtrasComposite(&entry.image.rgba[pixel * 4], x, y, entry.shading, color);
                for (int c = 0; c < 3; ++c)
                    pixels[pixel * 4 + static_cast<std::size_t>(c)] =
                        static_cast<std::uint8_t>(color[c] * 255.0f + 0.5f);
                pixels[pixel * 4 + 3] = 255;
            }
        }
        const auto side = static_cast<std::uint32_t>(size);
        if (!gpu->UpdateRegion(0, 0, side, side, pixels.data(), side * 4)) {
            continue;
        }
        entry.uploaded = true;
        // 絵はもう GPU にある。float のコピーを抱え続けない。
        std::vector<float>().swap(entry.image.rgba);
        std::vector<float>().swap(entry.image.motion);
    }
}

/// @note 入力された名前をファイル名として使えるか。使えれば ".fluid" 付きの名前を返す。
bool FluidExtrasValidateName(const std::string& input, std::string& outFile, std::string& outError)
{
    const std::string name = FluidExtrasTrim(input);
    if (name.empty()) {
        outError = LOCT("Enter a name for the new .fluid.");
        return false;
    }
    for (const char c : name) {
        const bool reserved = c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"'
                           || c == '<' || c == '>' || c == '|';
        if (reserved || static_cast<unsigned char>(c) < 0x20) {
            outError = "The name cannot contain \\ / : * ? \" < > |";
            return false;
        }
    }
    if (name.back() == '.') {
        outError = LOCT("The name cannot end with a dot.");
        return false;
    }
    const std::string lower = util::StringUtils::ToLowerCopy(name);
    const bool hasExtension = lower.size() > 6
        && lower.compare(lower.size() - 6, 6, kFluidExtension) == 0;
    outFile = hasExtension ? name : name + kFluidExtension;
    return true;
}

/// @note 名前とフォルダを検めてレシピを新しい .fluid へ書く。書けたら実パス、駄目なら空 (outError に理由)。
std::string FluidExtrasWriteNewRecipe(EditorContext& ctx, const fluid::FluidRecipe& recipe,
                                      const std::string& rawName, const std::string& rawDirectory,
                                      std::string& outError)
{
    std::string file;
    if (!FluidExtrasValidateName(rawName, file, outError)) {
        return {};
    }

    const std::string directoryText = FluidExtrasTrim(rawDirectory);
    if (directoryText.empty()) {
        outError = LOCT("Enter the folder to create the .fluid in.");
        return {};
    }
    const std::filesystem::path directory = util::path_util::FromUtf8(directoryText);
    std::error_code directoryError;
    std::filesystem::create_directories(directory, directoryError);
    if (directoryError) {
        outError = "Cannot create the folder: " + directoryText;
        return {};
    }
    const std::filesystem::path target = directory / util::path_util::FromUtf8(file);
    const std::string absPath = util::path_util::ToUtf8(target);
    if (util::file_io::Exists(absPath)) {
        // 上書きは «作る» 操作の顔をして人の作業を消す。名前を変えてもらう。
        outError = "A file with that name already exists.";
        return {};
    }
    if (!asset::SaveFluidRecipe(absPath, recipe)) {
        outError = LOCT("Cannot write the .fluid: ") + absPath;
        return {};
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});
    outError.clear();
    return absPath;
}

/// @note そのまま確定できる名前 (同じフォルダに無くなるまで連番を足す)。
std::string FluidExtrasUniqueName(const std::string& stem, const std::string& directory)
{
    const std::filesystem::path folder = util::path_util::FromUtf8(FluidExtrasTrim(directory));
    const std::string base = stem.empty() ? std::string("NewFluid") : stem;
    std::string candidate = base;
    for (int suffix = 1; suffix < 1000; ++suffix) {
        const std::filesystem::path target =
            folder / util::path_util::FromUtf8(candidate + kFluidExtension);
        if (!util::file_io::Exists(util::path_util::ToUtf8(target))) {
            break;
        }
        candidate = base + " " + std::to_string(suffix);
    }
    return candidate;
}

std::string FluidExtrasCreateFromEntry(EditorContext& ctx, FluidGalleryState& gallery)
{
    if (gallery.selected < 0 || gallery.selected >= static_cast<int>(gallery.entries.size())) {
        gallery.error = LOCT("Pick a template first.");
        return {};
    }
    const FluidGalleryEntry& entry = gallery.entries[static_cast<std::size_t>(gallery.selected)];
    if (!entry.valid) {
        gallery.error = LOCT("This template cannot be read.");
        return {};
    }
    return FluidExtrasWriteNewRecipe(ctx, entry.recipe, gallery.name, gallery.directory, gallery.error);
}

const char* FluidExtrasSectionTitle(FluidGallerySection section)
{
    switch (section) {
    case FluidGallerySection::Gas:
        return LOCT("Gas presets");
    case FluidGallerySection::Liquid:
        return LOCT("Liquid presets");
    case FluidGallerySection::User:
    default:
        return LOCT("Project templates (Assets/Templates/Fluid)");
    }
}

/// @note 一覧の中身。ダブルクリックで作りたいときは outCreateNow を立てる。
void FluidExtrasDrawEntries(FluidGalleryState& gallery, bool& outCreateNow)
{
    const float thumb = static_cast<float>(kFluidThumbImage);
    const float pad = 6.0f;
    const float cellWidth = thumb + pad * 2.0f;
    const float cellHeight = thumb + pad * 2.0f + ImGui::GetTextLineHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float available = (std::max)(ImGui::GetContentRegionAvail().x, cellWidth);
    const int columns = (std::max)(1, static_cast<int>(available / (cellWidth + spacing)));

    for (int section = 0; section <= static_cast<int>(FluidGallerySection::User); ++section) {
        bool header = false;
        int column = 0;
        for (int i = 0; i < static_cast<int>(gallery.entries.size()); ++i) {
            FluidGalleryEntry& entry = gallery.entries[static_cast<std::size_t>(i)];
            if (static_cast<int>(entry.section) != section) {
                continue;
            }
            if (!header) {
                ImGui::SeparatorText(FluidExtrasSectionTitle(entry.section));
                header = true;
                column = 0;
            }
            if (column > 0) {
                ImGui::SameLine();
            }

            ImGui::PushID(i);
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const bool selected = gallery.selected == i;
            if (ImGui::Selectable("##cell", selected, ImGuiSelectableFlags_AllowDoubleClick,
                                  { cellWidth, cellHeight })) {
                gallery.selected = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    outCreateNow = true;
                }
            }
            if (ImGui::IsItemHovered() && !entry.description.empty()) {
                ImGui::SetTooltip("%s", entry.description.c_str());
            }

            ImDrawList* drawList = ImGui::GetWindowDrawList();
            const ImVec2 thumbMin{ origin.x + pad, origin.y + pad };
            const ImVec2 thumbMax{ thumbMin.x + thumb, thumbMin.y + thumb };
            if (entry.uploaded && entry.textureId != nullptr) {
                drawList->AddImage(widgets::ToImTextureID(entry.textureId), thumbMin, thumbMax);
            } else {
                drawList->AddRectFilled(thumbMin, thumbMax, FluidExtrasFallbackColor(entry));
            }
            drawList->AddRect(thumbMin, thumbMax,
                              selected ? IM_COL32(236, 180, 90, 255) : IM_COL32(0, 0, 0, 160));
            const std::string label = widgets::ElideToWidth(entry.label.c_str(), cellWidth - pad * 2.0f);
            drawList->AddText({ origin.x + pad, thumbMax.y + 2.0f }, IM_COL32(228, 228, 232, 255),
                              label.c_str());
            ImGui::PopID();

            ++column;
            if (column >= columns) {
                column = 0;
            }
        }
    }
    if (gallery.entries.empty()) {
        ImGui::TextDisabled("%s", LOCT("No templates."));
    }
}

/// @name Baked タブ

struct FluidBakedLoadChannel;

/// @brief 焼き済みアトラスを読むワーカースレッドと、その完了を知らせる箱の組。
/// @note スレッドの寿命: FluidExtrasLoadBaked で起動し、完了を見届けたとき (ReapFinishedLoadWorkers) か FluidBakedState の破棄で必ず join する。detach しないので、Editor の終了時に読み込み途中のスレッドが残らない。
struct FluidBakedLoadWorker {
    std::thread thread; ///< 読み込みを行うワーカースレッド。
    std::shared_ptr<FluidBakedLoadChannel> channel; ///< ワーカーの完了 (done) を読むための箱。スレッドも自分のコピーを持つ。
};

struct FluidBakedState {
    FluidBakedState() = default;
    FluidBakedState(const FluidBakedState&) = delete;
    FluidBakedState& operator=(const FluidBakedState&) = delete;

    /// @note 破棄の前にワーカーを join する。joinable のまま std::thread が破棄されると std::terminate になるうえ、ワーカーが読み込みの途中でプロセスの終了処理 (静的変数の破棄) と重なるのを防ぐ。ワーカーはこの状態を触らない (自分の channel だけを書く) ので、join さえすれば他のメンバーの破棄順は気にしなくてよい。
    ~FluidBakedState()
    {
        for (FluidBakedLoadWorker& worker : loadWorkers) {
            if (worker.thread.joinable()) {
                worker.thread.join();
            }
        }
    }

    bool has = false; ///< 焼き結果を表示中なら true。
    std::string fluidPath; ///< 表示中の .fluid アセットのパス。
    std::string sourceFluidPath; ///< 焼き結果の元になった .fluid のパス。
    std::string colorPath; ///< 色フリップブックのパス。
    std::string motionPath; ///< モーションフリップブックのパス。
    std::string materialPath; ///< 焼き結果に紐づくマテリアルのパス。
    /// @note 3D (Volume Flipbook Baker) の出力を見ているか。
    bool volume = false; ///< ボリューム (3D) のフリップブックなら true。
    bool pendingLoad = false; ///< 読み込み開始待ちなら true。
    std::shared_ptr<FluidBakedLoadChannel> loading; ///< 読み込み中のワーカーとの受け渡し口。
    /// @note メインスレッドだけが追加・join する。SetFluidBakedResult が loading を手放した (読み込みをやり直した) ワーカーも、完了するまでここに残して終了時に待つ。
    std::vector<FluidBakedLoadWorker> loadWorkers; ///< 起動したままのワーカー。
    bool loaded = false; ///< 読み込みが完了していれば true。
    bool hasMotion = false; ///< モーションフリップブックがあれば true。
    std::string message; ///< 画面に出す状態メッセージ。
    bool messageIsError = false; ///< message がエラーなら true。

    fluid::FluidRecipe recipe; ///< 焼き結果のレシピ。
    fluid::FluidShading shading = fluid::FluidShading::Smoke; ///< 焼き結果のシェーディング種別。

    VolumeFlipbookComparePreview compare; ///< フリップブックの比較プレビュー。
    bool playing = true; ///< 再生中なら true。
    float time = 0.0f; ///< 再生時刻 [秒]。
    float fps = 24.0f; ///< 再生フレームレート [fps]。
    float strengthScale = 1.0f; ///< 表示強度の倍率。
    asset::VolumePreviewBackground background = asset::VolumePreviewBackground::Dark; ///< プレビュー背景。
    bool seamPlayback = false; ///< ループ継ぎ目の確認再生中なら true。
    float seamAreaJump = 0.0f; ///< ループ端での面積の変化量。
    float seamBrightnessJump = 0.0f; ///< ループ端での明るさの変化量。
    float seamPixelDifference = 0.0f; ///< ループ端のピクセル差。
    float typicalPixelDifference = 0.0f; ///< 隣接フレーム間の代表的なピクセル差。継ぎ目判定の基準。
    bool seamWarning = false; ///< 継ぎ目が目立つなら true。
    float appearanceSeamDifference = 0.0f; ///< ループ端の見た目の差。
    float appearanceTypicalDifference = 0.0f; ///< 隣接フレーム間の見た目の代表的な差。
    bool appearanceAvailable = false; ///< 見た目の差を計算できたなら true。
    bool appearanceWarning = false; ///< 見た目の継ぎ目が目立つなら true。
    int steadyStartFrame = -1; ///< 定常状態が始まるフレーム。見つからなければ -1。
    std::vector<float> frameCoverage; ///< フレームごとの被覆率。
    std::string vfxLoopReport; ///< VFX ループ判定の報告文。
    bool vfxLoopWarning = false; ///< VFX ループ判定が警告なら true。
};

struct FluidPlaybackCaptureEntry {
    std::string fluidPath; ///< 撮影対象の .fluid のパス。
    std::string colorPath; ///< 色フリップブックのパス。
    std::string motionPath; ///< モーションフリップブックのパス。
    std::filesystem::file_time_type recipeStamp; ///< レシピファイルの更新時刻。変化で読み直す。
    std::filesystem::file_time_type colorStamp; ///< 色フリップブックの更新時刻。
    std::filesystem::file_time_type motionStamp; ///< モーションフリップブックの更新時刻。
    bool volume = false; ///< ボリューム (3D) のフリップブックなら true。
    float requestedStrength = -1.0f; ///< 要求された強度。負なら未指定。
    VolumeFlipbookComparePreview compare; ///< フリップブックの比較プレビュー。
    asset::BakedVolumeFlipbook pendingFlipbook; ///< GPU へ未アップロードのフリップブック。
    float frame = 0.0f; ///< 撮影するフレーム位置。
    float fps = 24.0f; ///< 再生フレームレート [fps]。
    bool uploadPending = false; ///< pendingFlipbook をアップロード待ちなら true。
};

struct FluidPlaybackCaptureState {
    /// @note DX12 の描画中に旧 Atlas を解放して同じハンドルを再利用すると後続画像が空になる。
    std::vector<std::unique_ptr<FluidPlaybackCaptureEntry>> entries; ///< 撮影用エントリ。パスごとに 1 つ持つ。
    FluidPlaybackCaptureEntry* current = nullptr; ///< 現在撮影に使っているエントリ。なければ null。
};

std::filesystem::file_time_type FluidExtrasCaptureStamp(const std::string& path)
{
    std::error_code error;
    return path.empty() ? std::filesystem::file_time_type{}
        : std::filesystem::last_write_time(util::path_util::FromUtf8(path), error);
}

/// @brief Baked タブの GPU 転送量を抑える。診断は縮小前の画像で行う。
void FluidExtrasShrinkPreview(FluidExtrasImage& image, const asset::FlipbookGrid& grid)
{
    if (!image.Valid() || grid.columns < 1 || grid.rows < 1) {
        return;
    }
    const std::uint32_t tileWidth = image.width / static_cast<std::uint32_t>(grid.columns);
    const std::uint32_t tileHeight = image.height / static_cast<std::uint32_t>(grid.rows);
    const std::uint32_t factor = (std::max)(1u, (std::max)(tileWidth, tileHeight) / 128u);
    if (factor <= 1) {
        return;
    }
    const std::uint32_t smallWidth = tileWidth / factor;
    const std::uint32_t smallHeight = tileHeight / factor;
    const std::uint32_t width = smallWidth * static_cast<std::uint32_t>(grid.columns);
    const std::uint32_t height = smallHeight * static_cast<std::uint32_t>(grid.rows);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t sourceY = (y / smallHeight) * tileHeight + (y % smallHeight) * factor;
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t sourceX = (x / smallWidth) * tileWidth + (x % smallWidth) * factor;
            const auto source = (static_cast<std::size_t>(sourceY) * image.width + sourceX) * 4;
            const auto destination = (static_cast<std::size_t>(y) * width + x) * 4;
            std::copy_n(image.rgba.data() + source, 4, pixels.data() + destination);
        }
    }
    image.width = width;
    image.height = height;
    image.rgba = std::move(pixels);
}

/// @brief 焼き済みアトラスの読み込み (ワーカー) の結果を、メインスレッドへ渡す箱。
/// @note 受け渡しの規則: ワーカーが全メンバーを書き終えてから done を release で立てる。メインは done を acquire で読み、true を見てからメンバーを読む。それまでメインはメンバーに触らない (触るとデータ競合になる)。
/// @note 箱は shared_ptr で持つ。メインが読み込みをやり直して箱を手放しても、走っているワーカーは自分のコピーで最後まで安全に書ける。
struct FluidBakedLoadChannel {
    std::atomic<bool> done{ false };
    FluidExtrasImage color; ///< 色フリップブックの画像。
    FluidExtrasImage motion; ///< モーションフリップブックの画像。
    std::string colorPath; ///< 色フリップブックのパス。
    std::string motionPath; ///< モーションフリップブックのパス。
    std::string error; ///< 読み込み失敗時のメッセージ。
    bool hasMotion = false; ///< motion が有効なら true。
    float seamAreaJump = 0.0f; ///< ループ端での面積の変化量。
    float seamBrightnessJump = 0.0f; ///< ループ端での明るさの変化量。
    float seamPixelDifference = 0.0f; ///< ループ端のピクセル差。
    float typicalPixelDifference = 0.0f; ///< 隣接フレーム間の代表的なピクセル差。
    bool seamWarning = false; ///< 継ぎ目が目立つなら true。
    float appearanceSeamDifference = 0.0f; ///< ループ端の見た目の差。
    float appearanceTypicalDifference = 0.0f; ///< 隣接フレーム間の見た目の代表的な差。
    bool appearanceAvailable = false; ///< 見た目の差を計算できたなら true。
    bool appearanceWarning = false; ///< 見た目の継ぎ目が目立つなら true。
    int steadyStartFrame = -1; ///< 定常状態が始まるフレーム。見つからなければ -1。
    std::vector<float> frameCoverage; ///< フレームごとの被覆率。
};

/// @brief Atlas の各コマの見える面積・輝度と、最後から最初への画素差を測る。
void FluidExtrasAnalyzeLoop(const FluidExtrasImage& image, const asset::FlipbookGrid& grid,
                            fluid::FluidShading shading, FluidBakedState& baked)
{
    baked.seamAreaJump = 0.0f;
    baked.seamBrightnessJump = 0.0f;
    baked.seamPixelDifference = 0.0f;
    baked.typicalPixelDifference = 0.0f;
    baked.seamWarning = false;
    baked.steadyStartFrame = -1;
    baked.frameCoverage.clear();
    const int frames = (std::min)(grid.frameCount, grid.columns * grid.rows);
    if (frames < 2 || grid.columns < 1 || grid.rows < 1) {
        return;
    }
    const int tileWidth = static_cast<int>(image.width) / grid.columns;
    const int tileHeight = static_cast<int>(image.height) / grid.rows;
    if (tileWidth < 1 || tileHeight < 1) {
        return;
    }
    const int stride = (std::max)(1, (std::max)(tileWidth, tileHeight) / 64);
    std::vector<float> areas(static_cast<std::size_t>(frames), 0.0f);
    std::vector<float> brightness(static_cast<std::size_t>(frames), 0.0f);
    const auto sample = [&](int frame, int x, int y) {
        const int atlasX = (frame % grid.columns) * tileWidth + x;
        const int atlasY = (frame / grid.columns) * tileHeight + y;
        return &image.rgba[(static_cast<std::size_t>(atlasY) * image.width + atlasX) * 4];
    };
    const auto visible = [shading](const std::uint8_t* pixel) {
        const float alpha = static_cast<float>(pixel[3]) / 255.0f;
        if (shading != fluid::FluidShading::Fire) {
            return alpha;
        }
        return (std::max)(alpha, static_cast<float>((std::max)({ pixel[0], pixel[1], pixel[2] })) / 255.0f);
    };
    float adjacentDifference = 0.0f;
    for (int frame = 0; frame < frames; ++frame) {
        float samples = 0.0f;
        float pixelDifference = 0.0f;
        for (int y = 0; y < tileHeight; y += stride) {
            for (int x = 0; x < tileWidth; x += stride) {
                const std::uint8_t* pixel = sample(frame, x, y);
                const float coverage = visible(pixel);
                areas[static_cast<std::size_t>(frame)] += coverage > 0.05f ? 1.0f : 0.0f;
                brightness[static_cast<std::size_t>(frame)] +=
                    (0.2126f * pixel[0] + 0.7152f * pixel[1] + 0.0722f * pixel[2]) / 255.0f;
                const std::uint8_t* next = sample((frame + 1) % frames, x, y);
                pixelDifference += (std::abs(static_cast<int>(pixel[0]) - next[0])
                                  + std::abs(static_cast<int>(pixel[1]) - next[1])
                                  + std::abs(static_cast<int>(pixel[2]) - next[2])
                                  + std::abs(static_cast<int>(pixel[3]) - next[3])) / (4.0f * 255.0f);
                samples += 1.0f;
            }
        }
        areas[static_cast<std::size_t>(frame)] /= (std::max)(samples, 1.0f);
        brightness[static_cast<std::size_t>(frame)] /= (std::max)(samples, 1.0f);
        pixelDifference /= (std::max)(samples, 1.0f);
        if (frame + 1 == frames) {
            baked.seamPixelDifference = pixelDifference;
        } else {
            adjacentDifference += pixelDifference;
        }
    }
    baked.typicalPixelDifference = adjacentDifference / static_cast<float>(frames - 1);
    baked.frameCoverage = areas;
    const auto relativeJump = [](float first, float last) {
        return std::abs(first - last) / (std::max)({ first, last, 0.01f });
    };
    baked.seamAreaJump = relativeJump(areas.front(), areas.back());
    baked.seamBrightnessJump = relativeJump(brightness.front(), brightness.back());
    baked.seamWarning = baked.seamAreaJump > 0.25f || baked.seamBrightnessJump > 0.30f
        || baked.seamPixelDifference > (std::max)(0.06f, baked.typicalPixelDifference * 2.5f);

    const int tailStart = frames * 3 / 4;
    float targetArea = 0.0f;
    float targetBrightness = 0.0f;
    for (int frame = tailStart; frame < frames; ++frame) {
        targetArea += areas[static_cast<std::size_t>(frame)];
        targetBrightness += brightness[static_cast<std::size_t>(frame)];
    }
    targetArea /= static_cast<float>(frames - tailStart);
    targetBrightness /= static_cast<float>(frames - tailStart);
    if (frames < 3 || (targetArea < 0.01f && targetBrightness < 0.01f)) {
        return;
    }
    const int window = std::clamp(frames / 8, 3, 8);
    const int blendedHead = (std::min)(fluid::MakeFluidStepPlan(baked.recipe).loopOverlap, frames);
    const auto stableWindow = [&](int start) {
        if (start + window > frames) {
            return false;
        }
        float meanArea = 0.0f;
        float meanBrightness = 0.0f;
        for (int frame = start; frame < start + window; ++frame) {
            meanArea += areas[static_cast<std::size_t>(frame)];
            meanBrightness += brightness[static_cast<std::size_t>(frame)];
        }
        meanArea /= static_cast<float>(window);
        meanBrightness /= static_cast<float>(window);
        return relativeJump(meanArea, targetArea) <= 0.20f
            && relativeJump(meanBrightness, targetBrightness) <= 0.20f;
    };
    bool headStable = true;
    for (int start = 0; start <= blendedHead && start + window <= frames; ++start) {
        headStable &= stableWindow(start);
    }
    if (headStable) {
        baked.steadyStartFrame = 0;
        return;
    }
    for (int start = blendedHead; start + window <= frames; ++start)
        if (stableWindow(start)) {
            baked.steadyStartFrame = start;
            break;
        }
}

/// @brief 隣の .vfx を一時シーンで30/60 FPS再生し、実際の粒子更新で空白になるフレームを数える。
void FluidExtrasInspectVfxLoop(FluidBakedState& baked)
{
    baked.vfxLoopWarning = false;
    baked.vfxLoopReport.clear();
    if (baked.fluidPath != baked.sourceFluidPath) {
        baked.vfxLoopReport = LOCT("Check with the Final Bake .vfx (Draft has a different frame count).");
        return;
    }
    std::filesystem::path vfx = util::path_util::FromUtf8(baked.sourceFluidPath);
    vfx.replace_extension(".vfx");
    const std::string vfxPath = util::path_util::ToUtf8(vfx);
    if (!util::file_io::Exists(vfxPath)) {
        baked.vfxLoopReport = LOCT("There is no .vfx next to it. Create one with Bake & Make VFX.");
        return;
    }
    scene::Scene probeScene;
    std::vector<scene::EntityID> roots;
    if (!scene::InstantiatePrefabAsset(probeScene, vfxPath, roots)) {
        baked.vfxLoopReport = LOCT("Cannot load the .vfx into a temporary scene.");
        return;
    }
    const auto emitters = probeScene.GetEntities<scene::ParticleEmitter>();
    if (emitters.size() != 1) {
        baked.vfxLoopReport = LOCT("This check supports a 1-layer Bake VFX.");
        return;
    }
    scene::GameObject* object = probeScene.GetGameObject(emitters.front());
    scene::ParticleEmitter* emitter = probeScene.GetComponent<scene::ParticleEmitter>(emitters.front());
    if (object == nullptr || emitter == nullptr) {
        baked.vfxLoopReport = LOCT("Cannot load the ParticleEmitter.");
        return;
    }
    asset::MaterialAssetAuthoring material;
    const std::string materialPath = asset::AssetManager::ResolveAssetPath(emitter->settings.materialPath);
    if (!asset::LoadMaterialAssetFromFile(materialPath, material)) {
        baked.vfxLoopReport = LOCT("Cannot load the .mat referenced by the .vfx: ") + emitter->settings.materialPath;
        return;
    }
    emitter->runtime.material = material.particle;
    if (static_cast<int>(baked.frameCoverage.size()) != material.particle.flipbook.FrameCount()) {
        baked.vfxLoopReport = LOCT("The frame count of the .vfx's .mat differs from the baked Atlas.");
        baked.vfxLoopWarning = true;
        return;
    }
    physics::World probeWorld;
    scene::ParticleLoopInspection at30;
    scene::ParticleLoopInspection at60;
    if (!scene::InspectParticleEmitterLoop({probeScene, probeWorld, *object, *emitter}, 30, 3,
                                           baked.frameCoverage, at30)
        || !scene::InspectParticleEmitterLoop({probeScene, probeWorld, *object, *emitter}, 60, 3,
                                              baked.frameCoverage, at60)) {
        baked.vfxLoopReport = LOCT("Cannot check CPU loop playback (check the .vfx Loop / Duration / Simulation Mode).");
        return;
    }
    baked.vfxLoopWarning = at30.emptyFrames > 0 || at60.emptyFrames > 0;
    baked.vfxLoopReport = "VFX 3 cycles: 30 FPS blank " + std::to_string(at30.emptyFrames)
        + " (seam " + std::to_string(at30.boundaryEmptyFrames) + ") / 60 FPS blank "
        + std::to_string(at60.emptyFrames) + " (seam " + std::to_string(at60.boundaryEmptyFrames) + ")";
}

/// @note `<stem>` から焼き上がりの候補を組む。PNG を先に置く (BC を展開せずに読める)。
std::vector<std::filesystem::path> FluidExtrasOutputCandidates(const std::filesystem::path& base,
                                                               bool volume, bool motion)
{
    const std::string stem = util::path_util::ToUtf8(base);
    if (volume) {
        if (motion) return { util::path_util::FromUtf8(stem + "_mv.png"),
                             util::path_util::FromUtf8(stem + "_mv.dds") };
        return { util::path_util::FromUtf8(stem + ".png"),
                 util::path_util::FromUtf8(stem + ".dds") };
    }
    if (motion) return { util::path_util::FromUtf8(stem + "_MV.png"),
                         util::path_util::FromUtf8(stem + "_MV.dds") };
    return { util::path_util::FromUtf8(stem + "_Flipbook.png"),
             util::path_util::FromUtf8(stem + "_Flipbook.dds") };
}

/// @note 焼いたときのコマ割り・再生速度・MV の強さ。隣の .mat が «焼いた結果そのもの» を持っているので
/// @note まずそれを読み、無ければレシピの [output] から組む。
void FluidExtrasResolvePlayback(const FluidBakedState& baked, asset::FlipbookGrid& outGrid, float& outFps,
                                bool& outLoop, float& outStrength)
{
    const int columns = (std::max)(baked.recipe.output.columns, 1);
    const int rows = (std::max)(baked.recipe.output.rows, 1);
    outGrid = { columns, rows, columns * rows };
    outLoop = baked.recipe.output.loop;
    outFps = static_cast<float>(outGrid.frameCount)
           / (std::max)(baked.recipe.output.duration, 1.0e-3f);
    outStrength = 0.0f;

    asset::MaterialAssetAuthoring material;
    if (baked.materialPath.empty() || !asset::LoadMaterialAssetFromFile(baked.materialPath, material)) {
        return;
    }
    const asset::ParticleFlipbookSettings& flipbook = material.particle.flipbook;
    if (flipbook.FrameCount() > 1) {
        outGrid = { (std::max)(flipbook.spriteColumns, 1), (std::max)(flipbook.spriteRows, 1),
                    flipbook.FrameCount() };
        outFps = static_cast<float>(outGrid.frameCount)
               / (std::max)(baked.recipe.output.duration, 1.0e-3f);
    }
    if (flipbook.flipbookMode == scene::ParticleFlipbookMode::FramesPerSecond) {
        outFps = (std::max)(flipbook.flipbookFramesPerSecond, 0.1f);
        outLoop = true;
    }
    if (flipbook.motionVectorFlipbook) {
        outStrength = flipbook.motionVectorStrength;
    }
}

/// @note 2D の Smoke / Liquid はストレートアルファで焼いてある。比較プレビューは事前乗算で合成するので、
/// @note 読んだ値のまま渡すと縁が濃くなる。シェーダーがリニアへ直してから掛けるぶんを見越して乗せる。
void FluidExtrasPremultiply(std::vector<std::uint8_t>& rgba)
{
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const float alpha = static_cast<float>(rgba[i + 3]) / 255.0f;
        const float scale = std::pow(alpha, 1.0f / 2.2f);
        for (std::size_t c = 0; c < 3; ++c) {
            rgba[i + c] = static_cast<std::uint8_t>(static_cast<float>(rgba[i + c]) * scale + 0.5f);
        }
    }
}

bool FluidExtrasAnalyzeAppearance(const std::filesystem::path& base, const std::string& materialPath,
                                  const FluidExtrasImage& motion, const asset::FlipbookGrid& grid,
                                  float motionStrength, const fluid::FluidRecipe& recipe,
                                  float& outSeam, float& outTypical);

/// @brief 完了したワーカーを join して loadWorkers から外す。待たない。
/// @param[in,out] baked 対象の状態。メインスレッドから呼ぶ。
void FluidExtrasReapFinishedLoadWorkers(FluidBakedState& baked)
{
    // acquire で done が true と見えたワーカーは、channel へもう書かない (done は最後の store)。join はすぐ戻るので UI を止めない。
    auto finished = std::remove_if(baked.loadWorkers.begin(), baked.loadWorkers.end(),
        [](FluidBakedLoadWorker& worker) {
            if (worker.channel == nullptr || !worker.channel->done.load(std::memory_order_acquire)) {
                return false;
            }
            if (worker.thread.joinable()) {
                worker.thread.join();
            }
            return true;
        });
    baked.loadWorkers.erase(finished, baked.loadWorkers.end());
}

void FluidExtrasLoadBaked(EditorContext& ctx, FluidBakedState& baked)
{
    // FluidExtrasLoadBaked: メインスレッドから毎フレーム呼ばれる。焼き済みアトラスの読み込みを別スレッドで始め、終わったら結果を baked へ取り込む。
    // ファイルの読み込み・デコード・ループの継ぎ目の解析は重いので、ワーカーで行う。GPU テクスチャの作成など renderer を触る処理は、ワーカーが終わった後にメインで行う。
    // 2 回目以降の呼び出しは、done を見て待たずに戻る (ポーリング)。
    if (ctx.resources == nullptr) {
        baked.message = LOCT("No renderer: the baked atlas cannot be shown.");
        baked.messageIsError = true;
        return;
    }
    FluidExtrasReapFinishedLoadWorkers(baked);
    if (!baked.loading) {
        baked.loaded = false;
        baked.message = LOCT("Loading baked atlas...");
        baked.messageIsError = false;
        baked.vfxLoopReport.clear();
        baked.vfxLoopWarning = false;
        // ワーカーへ渡す入力は、ここで全部ローカル変数へコピーする。ワーカーが baked (メインが書き換える状態) を直接読むと、データ競合になるため。
        auto channel = std::make_shared<FluidBakedLoadChannel>();
        const std::filesystem::path base = util::path_util::FromUtf8(baked.fluidPath).replace_extension();
        const bool volume = baked.volume;
        const fluid::FluidRecipe recipe = baked.recipe;
        const fluid::FluidShading shading = baked.shading;
        const std::string materialPath = baked.materialPath;
        asset::FlipbookGrid grid;
        float fps = 24.0f;
        bool loop = false;
        float strength = 0.0f;
        FluidExtrasResolvePlayback(baked, grid, fps, loop, strength);
        // ワーカーを起動し、baked.loadWorkers に持たせる。detach しないのは、Editor の終了時 (FluidBakedState の破棄) に join で読み込みの終わりを待てるようにするため。
        // detach だと、終了処理で静的変数が壊れていく最中にワーカーがデコードを続け、壊れた状態を触りうる。
        // ワーカーが触るのは、値で捕捉した入力と channel だけ。完了の通知は done で行い、メインは done を見てから join する。
        std::thread worker([channel, base, volume, recipe, shading, grid, strength, materialPath]() {
            if (!FluidExtrasLoadFirst(FluidExtrasOutputCandidates(base, volume, false),
                                      channel->color, channel->colorPath) || !channel->color.Valid()) {
                channel->error = LOCT("The baked atlas is not next to the .fluid yet.");
            } else {
                channel->hasMotion = FluidExtrasLoadFirst(FluidExtrasOutputCandidates(base, volume, true),
                    channel->motion, channel->motionPath)
                    && channel->motion.width == channel->color.width
                    && channel->motion.height == channel->color.height;
                if (!channel->hasMotion) {
                    channel->motionPath.clear();
                    channel->motion = {};
                }
                FluidBakedState analysis;
                analysis.recipe = recipe;
                FluidExtrasAnalyzeLoop(channel->color, grid, shading, analysis);
                channel->seamAreaJump = analysis.seamAreaJump;
                channel->seamBrightnessJump = analysis.seamBrightnessJump;
                channel->seamPixelDifference = analysis.seamPixelDifference;
                channel->typicalPixelDifference = analysis.typicalPixelDifference;
                channel->seamWarning = analysis.seamWarning;
                channel->steadyStartFrame = analysis.steadyStartFrame;
                channel->frameCoverage = std::move(analysis.frameCoverage);
                if (volume) {
                    channel->appearanceAvailable = FluidExtrasAnalyzeAppearance(base, materialPath,
                        channel->motion, grid, strength, recipe, channel->appearanceSeamDifference,
                        channel->appearanceTypicalDifference);
                    channel->appearanceWarning = channel->appearanceAvailable
                        && channel->appearanceSeamDifference > (std::max)(0.03f,
                            channel->appearanceTypicalDifference * 2.5f);
                }
                FluidExtrasShrinkPreview(channel->color, grid);
                if (channel->hasMotion) {
                    FluidExtrasShrinkPreview(channel->motion, grid);
                }
                if (!volume && !asset::FluidShadingIsPremultiplied(shading)) {
                    FluidExtrasPremultiply(channel->color.rgba);
                }
            }
            // 完了の印。成功でも失敗 (error が入った場合) でも必ず立てる。立てないと、メインが永遠に「読み込み中」のままになる。それ以前の書き込み (color・error など) を、acquire で読むメインから見えるようにするため release にしている。
            channel->done.store(true, std::memory_order_release);
        });
        baked.loadWorkers.push_back(FluidBakedLoadWorker{ std::move(worker), channel });
        baked.loading = std::move(channel);
        return;
    }
    // まだワーカーが走っていれば何もせず戻る。acquire で true と見えたら、ワーカーの書き込みが全て見える。
    if (!baked.loading->done.load(std::memory_order_acquire)) {
        return;
    }
    // 箱の所有権をメインのローカル変数へ移す。以降、ワーカーはもう書かない (done を立てた後は channel に触らない) ので、ロック無しで読み書きできる。
    auto channel = std::move(baked.loading);
    baked.pendingLoad = false;
    if (!channel->error.empty()) {
        baked.message = std::move(channel->error);
        baked.messageIsError = true;
        return;
    }
    baked.colorPath = std::move(channel->colorPath);
    baked.motionPath = std::move(channel->motionPath);
    baked.hasMotion = channel->hasMotion;
    baked.seamAreaJump = channel->seamAreaJump;
    baked.seamBrightnessJump = channel->seamBrightnessJump;
    baked.seamPixelDifference = channel->seamPixelDifference;
    baked.typicalPixelDifference = channel->typicalPixelDifference;
    baked.seamWarning = channel->seamWarning;
    baked.appearanceSeamDifference = channel->appearanceSeamDifference;
    baked.appearanceTypicalDifference = channel->appearanceTypicalDifference;
    baked.appearanceAvailable = channel->appearanceAvailable;
    baked.appearanceWarning = channel->appearanceWarning;
    baked.steadyStartFrame = channel->steadyStartFrame;
    baked.frameCoverage = std::move(channel->frameCoverage);

    asset::FlipbookGrid grid;
    float fps = 24.0f;
    bool loop = false;
    float strength = 0.0f;
    FluidExtrasResolvePlayback(baked, grid, fps, loop, strength);
    FluidExtrasImage color = std::move(channel->color);
    FluidExtrasImage motion = std::move(channel->motion);

    asset::BakedVolumeFlipbook flipbook;
    flipbook.atlasWidth = color.width;
    flipbook.atlasHeight = color.height;
    flipbook.tileSize = color.width / static_cast<std::uint32_t>((std::max)(grid.columns, 1));
    flipbook.grid = grid;
    flipbook.frameDt = 1.0f / (std::max)(fps, 0.1f);
    flipbook.loop = loop;
    flipbook.motionStrength = baked.hasMotion ? strength : 0.0f;
    // 2D は shading で事前乗算かどうかが決まる。3D は必ず事前乗算で焼いてある。
    flipbook.colorRgba8 = std::move(color.rgba);
    if (baked.hasMotion) {
        flipbook.motionRgba8 = std::move(motion.rgba);
    } else {
        // MV を焼いていないレシピでも «焼いた結果» は見せたい。強さ 0 なら warp は効かないので、
        // 動かない MV (0.5 中心) を渡して左右を同じ絵にする。
        flipbook.motionRgba8.assign(static_cast<std::size_t>(color.width) * color.height * 4, 0);
        for (std::size_t i = 0; i + 3 < flipbook.motionRgba8.size(); i += 4) {
            flipbook.motionRgba8[i] = 128;
            flipbook.motionRgba8[i + 1] = 128;
            flipbook.motionRgba8[i + 3] = 255;
        }
    }

    std::string error;
    if (!baked.compare.Upload(*ctx.resources, std::move(flipbook), error)) {
        baked.message = error;
        baked.messageIsError = true;
        return;
    }
    baked.loaded = true;
    baked.time = 0.0f;
    baked.playing = true;
    baked.fps = fps;
    baked.seamPlayback = false;
    baked.message.clear();
    baked.messageIsError = false;
}

/// @brief 3D Bake の 6-way マップをフレーム補間・MV 込みで複数の照明方向から検査する。
/// @note ParticleLighting.hlsli の direct response と独立発光を使う。環境 IBL と点光源はシーン依存。
bool FluidExtrasAnalyzeAppearance(const std::filesystem::path& base, const std::string& materialPath,
                                  const FluidExtrasImage& motion, const asset::FlipbookGrid& grid,
                                  float motionStrength, const fluid::FluidRecipe& recipe,
                                  float& outSeam, float& outTypical)
{
    asset::MaterialAssetAuthoring material;
    if (materialPath.empty() || !asset::LoadMaterialAssetFromFile(materialPath, material)
        || !material.particle.sixWayMaps) {
        return false;
    }
    const std::string stem = util::path_util::ToUtf8(base);
    const auto loadMap = [&](const char* suffix, FluidExtrasImage& image) {
        std::string found;
        if (!FluidExtrasLoadFirst({ util::path_util::FromUtf8(stem + suffix + ".png"),
                                    util::path_util::FromUtf8(stem + suffix + ".dds") }, image, found)) {
            return false;
        }
        FluidExtrasShrinkPreview(image, grid);
        return image.Valid();
    };
    FluidExtrasImage positive, negative, albedo, emission;
    if (!loadMap("_6wayP", positive) || !loadMap("_6wayN", negative)
        || !loadMap("_6wayC", albedo) || !loadMap("_6wayE", emission)) {
        return false;
    }
    for (const FluidExtrasImage* map : { &positive, &negative, &albedo, &emission })
        if (map->width < static_cast<std::uint32_t>(grid.columns)
            || map->height < static_cast<std::uint32_t>(grid.rows)) {
            return false;
        }
    const int frames = (std::min)(grid.frameCount, grid.columns * grid.rows);
    if (frames < 2) {
        return false;
    }
    const auto sample = [&](const FluidExtrasImage& image, int frame, float u, float v) {
        const int width = static_cast<int>(image.width) / grid.columns;
        const int height = static_cast<int>(image.height) / grid.rows;
        const int x = frame % grid.columns * width
            + std::clamp(static_cast<int>(std::clamp(u, 0.0f, 0.9999f) * width), 0, width - 1);
        const int y = frame / grid.columns * height
            + std::clamp(static_cast<int>(std::clamp(v, 0.0f, 0.9999f) * height), 0, height - 1);
        const auto offset = (static_cast<std::size_t>(y) * image.width + x) * 4;
        return std::array<float, 4>{ image.rgba[offset] / 255.0f, image.rgba[offset + 1] / 255.0f,
                                     image.rgba[offset + 2] / 255.0f, image.rgba[offset + 3] / 255.0f };
    };
    constexpr int tile = 64;
    const int sampledFrames = frames * 2;
    const int rows = (sampledFrames + grid.columns - 1) / grid.columns;
    const asset::FlipbookGrid sampledGrid{ grid.columns, rows, sampledFrames };
    outSeam = 0.0f;
    outTypical = 0.0f;
    float worstRatio = -1.0f;
    const std::array<math::Vector3, 3> lights{{ { 0.0f, 1.0f, 0.0f },
        { 0.7071068f, 0.7071068f, 0.0f }, { 0.0f, 0.7071068f, -0.7071068f } }};
    for (const math::Vector3& light : lights) {
        FluidExtrasImage image;
        image.width = static_cast<std::uint32_t>(grid.columns * tile);
        image.height = static_cast<std::uint32_t>(rows * tile);
        image.rgba.assign(static_cast<std::size_t>(image.width) * image.height * 4, 0);
        for (int sampleFrame = 0; sampleFrame < sampledFrames; ++sampleFrame) {
            const int frame = sampleFrame / 2;
            const int next = (frame + 1) % frames;
            const float blend = sampleFrame % 2 == 0 ? 0.0f : 0.5f;
            for (int y = 0; y < tile; ++y) for (int x = 0; x < tile; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / tile;
                const float v = (static_cast<float>(y) + 0.5f) / tile;
                const auto mv = motion.Valid() ? sample(motion, frame, u, v)
                    : std::array<float, 4>{ 0.5f, 0.5f, 0.0f, 1.0f };
                const float du = (mv[0] * 2.0f - 1.0f) * motionStrength * grid.columns;
                const float dv = (mv[1] * 2.0f - 1.0f) * motionStrength * grid.rows;
                const float currentU = u + du * blend;
                const float currentV = v + dv * blend;
                const float nextU = u - du * (1.0f - blend);
                const float nextV = v - dv * (1.0f - blend);
                const auto mixed = [&](const FluidExtrasImage& map, bool srgb) {
                    auto a = sample(map, frame, currentU, currentV);
                    if (srgb) {
                        for (int c = 0; c < 3; ++c) {
                            a[c] = std::pow(a[c], 2.2f);
                        }
                    }
                    if (blend <= 0.0f) {
                        return a;
                    }
                    auto b = sample(map, next, nextU, nextV);
                    for (int c = 0; c < 4; ++c) {
                        if (srgb && c < 3) {
                            b[c] = std::pow(b[c], 2.2f);
                        }
                        a[c] = a[c] * (1.0f - blend) + b[c] * blend;
                    }
                    return a;
                };
                const auto p = mixed(positive, false);
                const auto n = mixed(negative, false);
                const auto c = mixed(albedo, true);
                const auto e = mixed(emission, true);
                const math::Vector3 positiveRgb{ p[0], p[1], p[2] };
                const math::Vector3 negativeRgb{ n[0], n[1], n[2] };
                const float response = asset::EvaluateSixWay(positiveRgb, negativeRgb, light)
                    + asset::EvaluateSixWayAmbient(positiveRgb, negativeRgb);
                const float hueLuminance = (std::max)(0.2126f * c[0] + 0.7152f * c[1]
                                                     + 0.0722f * c[2], 1.0e-4f);
                const int atlasX = sampleFrame % grid.columns * tile + x;
                const int atlasY = sampleFrame / grid.columns * tile + y;
                const auto offset = (static_cast<std::size_t>(atlasY) * image.width + atlasX) * 4;
                for (int channel = 0; channel < 3; ++channel) {
                    const float lit = response * c[channel] / hueLuminance * p[3]
                        + e[channel] * material.particle.sixWayEmissionScale;
                    image.rgba[offset + channel] = static_cast<std::uint8_t>(
                        std::clamp(1.0f - std::exp(-(std::max)(lit, 0.0f)), 0.0f, 1.0f) * 255.0f + 0.5f);
                }
                image.rgba[offset + 3] = static_cast<std::uint8_t>(
                    std::clamp((std::max)(p[3], (std::max)({ e[0], e[1], e[2] })), 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        FluidBakedState analysis;
        analysis.recipe = recipe;
        FluidExtrasAnalyzeLoop(image, sampledGrid, fluid::FluidShading::Fire, analysis);
        const float ratio = analysis.seamPixelDifference
            / (std::max)(analysis.typicalPixelDifference, 1.0e-4f);
        if (ratio > worstRatio) {
            worstRatio = ratio;
            outSeam = analysis.seamPixelDifference;
            outTypical = analysis.typicalPixelDifference;
        }
    }
    return true;
}

void FluidExtrasDrawOutputRow(const char* label, const std::string& absPath)
{
    if (absPath.empty()) {
        return;
    }
    const std::string shown = NormalizeAssetPath(absPath);
    ImGui::PushID(label);
    if (ImGui::SmallButton(LOC("Reveal"))) {
        widgets::RequestAssetReveal(shown, false);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s: %s", label, shown.c_str());
    ImGui::PopID();
}

/// @name 名前を付けて保存

struct FluidSaveAsState {
    bool openRequest = false; ///< 次フレームでモーダルを開くなら true。
    bool active = false; ///< モーダルが開いているなら true。
    std::string name; ///< 保存するアセット名の入力欄。
    std::string directory; ///< 保存先ディレクトリの入力欄。
    /// @note 元の .fluid (人に見せる形)。
    std::string sourceLabel; ///< 保存元を示す表示名。
    std::string error; ///< 直近の保存エラー。なければ空。
};

/// @name 自動保存

struct FluidAutoSaveState {
    bool enabled = false; ///< 自動保存が有効なら true。
    bool hasRevision = false; ///< revision が有効なら true。
    std::uint64_t revision = 0; ///< 最後に確認した FluidDocument の Revision。
    /// @note 最後に Revision が動いてからの秒。
    float idle = 0.0f; ///< Revision が変わってからの経過秒。
};

/// @name 部品の控え

/// @note 部品だけの型は作らず «レシピ 1 つ» に入れて持つ。3 種類の部品型を union / variant で
/// @note 名指しすると型が増えるたび触る場所が増えるが、レシピに 1 つ抱えればコピー / ペーストは
/// @note 既存 vector の値コピーで済み、型を知る場所は switch 3 本に収まる。
struct FluidPartClipboardState {
    FluidSelectionKind kind = FluidSelectionKind::None; ///< 控えている部品の種別。
    fluid::FluidRecipe holder; ///< 控えた部品を 1 つ入れたレシピ。
    std::string label; ///< 控えた部品の表示名。
};

/// @note list が指す vector 1 本だけを見る (3 種類に同じ処理を書かないため)。
/// @note 別のリストへ渡すのには使えない — 呼び手が switch で型を突き合わせる必要がある。
template <typename Fn>
bool FluidExtrasVisitPartVector(const fluid::FluidRecipe& recipe, FluidSelectionKind list, Fn&& fn)
{
    switch (list) {
    case FluidSelectionKind::Source:
        fn(recipe.sources);
        return true;
    case FluidSelectionKind::Force:
        fn(recipe.forces);
        return true;
    case FluidSelectionKind::Collider:
        fn(recipe.colliders);
        return true;
    default:
        return false;
    }
}

/// @note "Vortex (2)" → "Vortex"。連番を足すたびに "(1) (1)" と伸びるのを防ぐ。
std::string FluidExtrasStripNameCounter(const std::string& name)
{
    if (name.size() < 4 || name.back() != ')') {
        return name;
    }
    const std::size_t open = name.rfind(" (");
    if (open == std::string::npos || open + 2 >= name.size() - 1) {
        return name;
    }
    for (std::size_t i = open + 2; i + 1 < name.size(); ++i)
        if (name[i] < '0' || name[i] > '9') {
            return name;
        }
    return name.substr(0, open);
}

} // namespace

/// @brief Fluid Editor の補助 UI が持つ状態の束。EditorApp が所有し EditorContext::fluidExtras へ渡す。
/// @note パネルの生死と無関係に Playtest の撮影も使うため、パネルではなく Editor 全体の持ち物にする。
struct FluidExtrasState {
    FluidGalleryState gallery; ///< テンプレート一覧モーダルの状態。
    FluidPlaybackCaptureState capture; ///< Playtest 用の再生撮影の GPU 状態。
    FluidBakedState baked; ///< Baked タブが読んだ焼き結果。
    FluidSaveAsState saveAs; ///< 名前を付けて保存モーダルの状態。
    FluidAutoSaveState autoSave; ///< 自動保存の設定と経過。
    FluidPartClipboardState partClipboard; ///< 部品の控え。FluidDocument を開き直しても残す。
};

std::shared_ptr<FluidExtrasState> CreateFluidExtrasState()
{
    return std::make_shared<FluidExtrasState>();
}

namespace {
FluidExtrasState& FluidExtras(const EditorContext& ctx)
{
    return *ctx.fluidExtras;
}
} // namespace

/// @name テンプレートの置き場

bool IsFluidTemplatePath(const EditorContext& ctx, const std::string& absPath)
{
    if (absPath.empty() || ctx.projectRoot.empty()) {
        return false;
    }
    const std::string root =
        util::path_util::NormalizePathSeparators(ctx.projectRoot) + "/" + kFluidTemplateRoot;
    return util::path_util::IsChildPathText(absPath, root);
}

/// @name 名前を付けて保存

void OpenFluidSaveAsModal(EditorContext& ctx, const std::string& sourcePath, const std::string& defaultDirectory)
{
    FluidSaveAsState& saveAs = FluidExtras(ctx).saveAs;
    saveAs.directory = defaultDirectory;
    saveAs.name = FluidExtrasUniqueName(
        util::path_util::ToUtf8(util::path_util::FromUtf8(sourcePath).stem()), saveAs.directory);
    saveAs.sourceLabel = NormalizeAssetPath(sourcePath);
    saveAs.error.clear();
    // 開くのは次に描くとき。呼び手は ImGui の ID スタックがどこにあるか分からない所 (ModalDialog の
    // コールバックや終了時の一括保存) からも来る。
    saveAs.openRequest = true;
}

FluidSaveAsResult DrawFluidSaveAsModal(EditorContext& ctx, FluidDocument& document)
{
    FluidSaveAsState& saveAs = FluidExtras(ctx).saveAs;
    if (saveAs.openRequest) {
        saveAs.openRequest = false;
        saveAs.active = true;
        ImGui::OpenPopup(LOC(kFluidSaveAsPopupId));
    }
    if (!saveAs.active) {
        return {};
    }
    if (!document.IsOpen()) {
        saveAs.active = false;
        return {};
    }

    ImGui::SetNextWindowSize({ 560.0f, 0.0f }, ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(LOC(kFluidSaveAsPopupId), nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        saveAs.active = false;
        return {};
    }

    widgets::TextWrapped(LOCT("%s is a project template. Saving over it would replace the original, so this writes"
                       " the recipe you are editing to a new .fluid."),
                       saveAs.sourceLabel.c_str());
    ImGui::Spacing();
    ImGui::SetNextItemWidth(-120.0f);
    widgets::InputString("Name##fe_saveas_name", saveAs.name, 128);
    ImGui::SetNextItemWidth(-120.0f);
    widgets::InputString("Folder##fe_saveas_folder", saveAs.directory, 512);
    if (!saveAs.error.empty()) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, "%s", loc::RuntimeText(saveAs.error.c_str()));
    }

    FluidSaveAsResult result;
    if (ImGui::Button(LOC("Save As##fe_saveas_save"), { 140.0f, 0.0f })) {
        const std::string written =
            FluidExtrasWriteNewRecipe(ctx, document.Recipe(), saveAs.name, saveAs.directory, saveAs.error);
        if (!written.empty()) {
            result.action = FluidSaveAsAction::SavedCopy;
            result.path = written;
            saveAs.active = false;
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Cancel##fe_saveas_cancel"), { 140.0f, 0.0f })) {
        saveAs.active = false;
        ImGui::CloseCurrentPopup();
    }

    ImGui::Separator();
    ImGui::TextDisabled("%s", LOCT("Meant to change the template itself?"));
    if (ImGui::Button(LOC("Overwrite this template##fe_saveas_overwrite"), { 240.0f, 0.0f })) {
        result.action = FluidSaveAsAction::Overwrite;
        saveAs.active = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemTooltip(LOCT("Writes over %s. Auto Save still leaves templates alone."),
                          saveAs.sourceLabel.c_str());
    ImGui::EndPopup();
    return result;
}

/// @name テンプレート一覧

void OpenFluidTemplateGallery(EditorContext& ctx)
{
    FluidExtras(ctx).gallery.openRequest = true;
}

std::string DrawFluidTemplateGallery(EditorContext& ctx, const std::string& defaultDirectory)
{
    FluidGalleryState& gallery = FluidExtras(ctx).gallery;
    if (gallery.openRequest) {
        gallery.openRequest = false;
        FluidExtrasBuildEntries(ctx, gallery);
        gallery.selected = gallery.entries.empty() ? -1 : 0;
        gallery.name = "NewFluid";
        gallery.directory = !defaultDirectory.empty() ? defaultDirectory
                          : ctx.projectRoot.empty()   ? std::string{}
                                                      : asset::ProjectAssetsDirText(ctx.projectRoot);
        gallery.error.clear();
        ImGui::OpenPopup(LOC(kFluidGalleryPopupId));
    }
    if (gallery.entries.empty()) {
        return {};
    }
    FluidExtrasTickThumbnails(ctx, gallery);

    ImGui::SetNextWindowSize({ 700.0f, 560.0f }, ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(LOC(kFluidGalleryPopupId), nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        // 閉じている間は裏の解きもサムネイルも抱えない (次に開いたときに作り直す)。
        FluidExtrasCloseGallery(ctx, gallery);
        return {};
    }

    bool create = false;
    const float footer = ImGui::GetFrameHeightWithSpacing() * 4.0f + ImGui::GetTextLineHeightWithSpacing();
    if (ImGui::BeginChild("##fluid_template_entries", { 0.0f, -footer }, ImGuiChildFlags_Borders)) {
        FluidExtrasDrawEntries(gallery, create);
    }
    ImGui::EndChild();

    if (gallery.selected >= 0 && gallery.selected < static_cast<int>(gallery.entries.size())) {
        const FluidGalleryEntry& entry = gallery.entries[static_cast<std::size_t>(gallery.selected)];
        ImGui::TextDisabled("%s — %s", entry.label.c_str(), entry.description.c_str());
    } else {
        ImGui::TextDisabled("%s", LOCT("Pick a starting point."));
    }
    widgets::InputString("Name", gallery.name, 128);
    widgets::InputString("Folder", gallery.directory, 512);
    if (!gallery.error.empty()) {
        ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, "%s", loc::RuntimeText(gallery.error.c_str()));
    }

    if (ImGui::Button(LOC("Create"), { 120.0f, 0.0f })) {
        create = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Cancel"), { 120.0f, 0.0f })) {
        ImGui::CloseCurrentPopup();
    }

    std::string created;
    if (create) {
        created = FluidExtrasCreateFromEntry(ctx, gallery);
        if (!created.empty()) {
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndPopup();
    return created;
}

/// @name Baked タブ

void SetFluidBakedResult(EditorContext& ctx, const std::string& fluidPath,
                         const std::string& sourceFluidPath)
{
    FluidBakedState& baked = FluidExtras(ctx).baked;
    if (ctx.resources != nullptr) {
        baked.compare.Release(*ctx.resources);
    }
    baked.loaded = false;
    baked.loading.reset();
    baked.hasMotion = false;
    baked.colorPath.clear();
    baked.motionPath.clear();
    baked.message.clear();
    baked.messageIsError = false;
    baked.fluidPath = fluidPath;
    baked.sourceFluidPath = sourceFluidPath.empty() ? fluidPath : sourceFluidPath;
    baked.has = !fluidPath.empty();
    if (!baked.has) {
        return;
    }

    baked.recipe = {};
    if (!asset::LoadFluidRecipe(fluidPath, baked.recipe)) {
        baked.message = LOCT("Cannot read the .fluid: ") + NormalizeAssetPath(fluidPath);
        baked.messageIsError = true;
        return;
    }
    baked.volume = baked.recipe.bake.mode == fluid::FluidBakeMode::Volume3D;
    baked.shading = fluid::EffectiveShading(baked.recipe);
    baked.materialPath = SiblingMaterialPath(fluidPath);
    if (!util::file_io::Exists(baked.materialPath)) {
        baked.materialPath.clear();
    }
    // タブを開いてから裏で読み、完了したフレームで表示する。
    baked.pendingLoad = true;
}

bool HasFluidBakedResult(const EditorContext& ctx)
{
    return FluidExtras(ctx).baked.has;
}

void DrawFluidBakedTab(EditorContext& ctx, State& state)
{
    FluidBakedState& baked = FluidExtras(ctx).baked;
    if (!baked.has) {
        ImGui::TextDisabled("%s", LOCT("Bake this recipe to compare the result here."));
        ImGui::TextDisabled("%s", LOCT("The bake writes the atlas next to the .fluid; this tab reads it back."));
        return;
    }
    if (baked.pendingLoad) {
        FluidExtrasLoadBaked(ctx, baked);
        if (baked.messageIsError && !baked.message.empty()) {
            SetStatus(state, baked.message, true);
        }
    }

    ImGui::TextDisabled("%s", NormalizeAssetPath(baked.fluidPath).c_str());
    FluidExtrasDrawOutputRow("Atlas", baked.colorPath);
    FluidExtrasDrawOutputRow("Motion", baked.motionPath);
    FluidExtrasDrawOutputRow("Material", baked.materialPath);

    if (!baked.loaded) {
        if (!baked.message.empty()) {
            if (baked.messageIsError) {
                ImGui::TextColored({ 1.0f, 0.45f, 0.3f, 1.0f }, "%s", loc::RuntimeText(baked.message.c_str()));
            } else {
                widgets::TextWrapped("%s", loc::RuntimeText(baked.message.c_str()));
            }
        }
        if (ImGui::Button(LOC("Reload"), { 120.0f, 0.0f })) {
            baked.pendingLoad = true;
        }
        return;
    }

    if (ImGui::Button(baked.playing ? LOC("Pause") : LOC("Play"), { 64.0f, 0.0f })) {
        baked.playing = !baked.playing;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::DragFloat(LOC("Playback FPS"), &baked.fps, 0.1f, 1.0f, 60.0f, "%.1f");
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Baked FPS"))) {
        baked.fps = 1.0f / (std::max)(baked.compare.FrameDt(), 1.0e-4f);
    }

    const int frames = (std::max)(baked.compare.FrameCount(), 1);
    const int seamFrames = (std::min)(4, (std::max)(frames / 4, 1));
    if (ImGui::Checkbox(LOC("Repeat seam"), &baked.seamPlayback)) {
        baked.time = 0.0f;
    }
    ImGui::SetItemTooltip(LOCT("Repeats the last few frames into the first few to check the seam"));
    float framePosition = baked.time * baked.fps;
    const int playbackFrames = baked.seamPlayback ? seamFrames * 2 : frames;
    if (ImGui::SliderFloat(baked.seamPlayback ? LOC("Seam position") : "Frame", &framePosition, 0.0f,
                           static_cast<float>((std::max)(playbackFrames - 1, 1)), "%.2f")) {
        baked.playing = false;
        baked.time = framePosition / (std::max)(baked.fps, 0.1f);
    }
    if (baked.seamPlayback)
        ImGui::TextDisabled(LOCT("Repeating frames %d-%d -> 0-%d"), frames - seamFrames, frames - 1,
                            seamFrames - 1);
    if (baked.seamWarning) {
        ImGui::TextColored({ 1.0f, 0.55f, 0.28f, 1.0f },
                           LOCT("Loop seam warning: area %.0f%%, brightness %.0f%%, pixels %.1f%% (usual %.1f%%)"),
                           baked.seamAreaJump * 100.0f, baked.seamBrightnessJump * 100.0f,
                           baked.seamPixelDifference * 100.0f, baked.typicalPixelDifference * 100.0f);
    } else {
        ImGui::TextDisabled(LOCT("Seam: area %.0f%%, brightness %.0f%%, pixels %.1f%% (usual %.1f%%)"),
                             baked.seamAreaJump * 100.0f, baked.seamBrightnessJump * 100.0f,
                             baked.seamPixelDifference * 100.0f, baked.typicalPixelDifference * 100.0f);
    }
    if (baked.volume && baked.appearanceAvailable) {
        const ImVec4 color = baked.appearanceWarning ? ImVec4{ 1.0f, 0.55f, 0.28f, 1.0f }
            : ImVec4{ 0.65f, 0.8f, 0.65f, 1.0f };
        ImGui::TextColored(color, LOCT("6-way playback seam: %.1f%% (usual %.1f%%)"),
            baked.appearanceSeamDifference * 100.0f, baked.appearanceTypicalDifference * 100.0f);
        ImGui::SetItemTooltip(LOCT("Applies 6-way P/N/C/E, MV and frame interpolation, and compares the seam under 3 light directions."));
    }
    if (ImGui::Button(LOC("Inspect VFX loop (30/60 FPS)"))) {
        FluidExtrasInspectVfxLoop(baked);
    }
    ImGui::SetItemTooltip(LOCT("Plays the adjacent .vfx three times in a temporary scene and counts blank frames using the actual particle settings and Atlas"));
    if (!baked.vfxLoopReport.empty()) {
        if (baked.vfxLoopWarning) {
            ImGui::TextColored({ 1.0f, 0.55f, 0.28f, 1.0f }, "%s", baked.vfxLoopReport.c_str());
        } else {
            widgets::TextWrapped("%s", baked.vfxLoopReport.c_str());
        }
    }
    if (baked.steadyStartFrame >= 0) {
        const float candidate = baked.recipe.output.warmup
            + static_cast<float>(baked.steadyStartFrame) * baked.compare.FrameDt();
        ImGui::Text(LOCT("Steady-state start candidate: %.2f s (frame %d)"), candidate, baked.steadyStartFrame);
        if (baked.steadyStartFrame > 0 && state.document.IsOpen()
            && state.document.Path() == baked.sourceFluidPath
            && state.document.Recipe().output.warmup == baked.recipe.output.warmup
            && state.document.Recipe().output.duration == baked.recipe.output.duration) {
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Use for Bake Start"))) {
                const float delta = candidate - state.document.Recipe().output.warmup;
                if (delta > 0.0f && delta < state.document.Recipe().output.duration) {
                    (void)state.document.Edit(ctx, "Use Steady Fluid Bake Start", [delta](fluid::FluidRecipe& recipe) {
                        recipe.output.warmup += delta;
                        recipe.output.duration -= delta;
                    });
                }
            }
            ImGui::SetItemTooltip(LOCT("Moves Bake Start to the candidate time while keeping Bake End. Does not save or bake"));
        }
    } else {
        ImGui::TextDisabled("%s", LOCT("No steady-state start candidate in this Bake range."));
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat(LOC("MV Strength"), &baked.strengthScale, 0.0f, 2.0f, "x%.2f");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Scales the baked S. 1 is the value the atlas was made for."));
    }
    ImGui::SameLine();
    static constexpr const char* kFluidBakedBackgrounds[] = { "Dark", "Light", "Checker" };
    int background = static_cast<int>(baked.background);
    ImGui::SetNextItemWidth(110.0f);
    if (widgets::ItemCombo(LOC("Background"), &background, kFluidBakedBackgrounds, IM_ARRAYSIZE(kFluidBakedBackgrounds))) {
        baked.background = static_cast<asset::VolumePreviewBackground>(background);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Reload"))) {
        baked.pendingLoad = true;
    }

    if (baked.playing) {
        const float fps = (std::max)(baked.fps, 0.1f);
        const float cycle = static_cast<float>(playbackFrames) / fps
            + (!baked.seamPlayback && !baked.compare.Loops() ? 0.5f : 0.0f);
        baked.time = std::fmod(baked.time + ImGui::GetIO().DeltaTime, (std::max)(cycle, 1.0e-3f));
    }
    if (ctx.renderer == nullptr || ctx.resources == nullptr || ctx.imguiRenderer == nullptr) {
        return;
    }
    // 比較の絵はこのフレームの中で描く。ImGui が実際に描くのはフレームの終わりなので順序は保たれる。
    const float sampleTime = baked.seamPlayback
        ? std::fmod(static_cast<float>(frames - seamFrames) + baked.time * baked.fps,
                    static_cast<float>(frames)) / (std::max)(baked.fps, 0.1f)
        : baked.time;
    baked.compare.Render(*ctx.renderer, *ctx.resources, sampleTime, baked.fps, baked.strengthScale,
                         baked.background);
    void* rawId = ctx.imguiRenderer->GetImTextureID(baked.compare.Target(), *ctx.resources, 0);
    if (rawId == nullptr) {
        return;
    }

    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 128.0f);
    ImGui::Image(widgets::ToImTextureID(rawId), { width, width * 0.5f });
    const ImVec2 imageMin = ImGui::GetItemRectMin();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddText({ imageMin.x + 6.0f, imageMin.y + 4.0f }, IM_COL32(235, 235, 235, 255), "No MV");
    drawList->AddText({ imageMin.x + width * 0.5f + 6.0f, imageMin.y + 4.0f }, IM_COL32(235, 235, 235, 255),
                      "With MV");
    drawList->AddLine({ imageMin.x + width * 0.5f, imageMin.y },
                      { imageMin.x + width * 0.5f, imageMin.y + width * 0.5f }, IM_COL32(20, 20, 20, 255),
                      2.0f);

    ImGui::TextDisabled(LOCT("Frame %d  blend %.2f   S = %.4f%s"), baked.compare.CurrentFrame(),
                        baked.compare.CurrentBlend(), baked.compare.MotionStrength(),
                        baked.compare.Loops() ? LOCT("   (Loop)") : "");
    if (!baked.hasMotion) {
        ImGui::TextDisabled("%s", LOCT("No motion vectors were baked, so both halves are the same."));
    }
    if (baked.shading == fluid::FluidShading::Glow) {
        ImGui::TextDisabled("%s", LOCT("Additive shading is composited as alpha here; in game it adds to the scene."));
    }
}

void ShutdownFluidBakedTab(EditorContext& ctx)
{
    FluidBakedState& baked = FluidExtras(ctx).baked;
    if (ctx.resources != nullptr) {
        baked.compare.Release(*ctx.resources);
    }
    baked.loaded = false;
    baked.pendingLoad = baked.has;
    // 一覧のサムネイルもここで返す。GPU 資源を持つのはこの 2 つだけで、返す口は他に無い。
    FluidExtrasCloseGallery(ctx, FluidExtras(ctx).gallery);
}

bool PrepareFluidPlaybackCapture(EditorContext& ctx, const std::string& fluidPath,
                                 bool volume, float frame, float motionStrength, std::string& error)
{
    if (ctx.renderer == nullptr || ctx.resources == nullptr) {
        error = "There is no renderer for the Fluid playback view";
        return false;
    }
    FluidPlaybackCaptureState& capture = FluidExtras(ctx).capture;
    capture.current = nullptr;
    for (const auto& cached : capture.entries) {
        if (cached->fluidPath == fluidPath && cached->volume == volume
            && cached->requestedStrength == motionStrength
            && cached->recipeStamp == FluidExtrasCaptureStamp(fluidPath)
            && cached->colorStamp == FluidExtrasCaptureStamp(cached->colorPath)
            && cached->motionStamp == FluidExtrasCaptureStamp(cached->motionPath)) {
            cached->frame = frame;
            capture.current = cached.get();
            return true;
        }
    }
    if (capture.entries.size() >= 8) {
        error = "Too many capture targets for the Fluid playback view (up to 8 kinds)";
        return false;
    }
    auto entry = std::make_unique<FluidPlaybackCaptureEntry>();
    entry->fluidPath = fluidPath;
    entry->volume = volume;
    entry->requestedStrength = motionStrength;
    entry->recipeStamp = FluidExtrasCaptureStamp(fluidPath);

    FluidBakedState baked;
    if (!asset::LoadFluidRecipe(fluidPath, baked.recipe)) {
        error = "Cannot read the .fluid: " + fluidPath;
        return false;
    }
    baked.shading = fluid::EffectiveShading(baked.recipe);
    // レシピの Bake mode と別の Atlas を撮るとき、隣の材質は別モードの設定を保持している。
    if (volume == (baked.recipe.bake.mode == fluid::FluidBakeMode::Volume3D)) {
        baked.materialPath = SiblingMaterialPath(fluidPath);
        if (!util::file_io::Exists(baked.materialPath)) {
            baked.materialPath.clear();
        }
    }
    asset::FlipbookGrid grid;
    bool loop = false;
    float strength = 0.0f;
    FluidExtrasResolvePlayback(baked, grid, entry->fps, loop, strength);
    if (motionStrength >= 0.0f) {
        strength = motionStrength;
    }
    if (grid.columns < 1 || grid.rows < 1 || grid.frameCount < 1) {
        error = "The frame layout of the Fluid playback view is invalid";
        return false;
    }

    const std::filesystem::path base = util::path_util::FromUtf8(fluidPath).replace_extension();
    FluidExtrasImage color;
    FluidExtrasImage motion;
    std::string colorPath;
    std::string motionPath;
    if (!FluidExtrasLoadFirst(FluidExtrasOutputCandidates(base, volume, false), color, colorPath)
        || !color.Valid() || color.width % static_cast<std::uint32_t>(grid.columns) != 0
        || color.height % static_cast<std::uint32_t>(grid.rows) != 0) {
        error = "The baked Fluid Atlas is missing or its frame layout does not match";
        return false;
    }
    const bool hasMotion = FluidExtrasLoadFirst(FluidExtrasOutputCandidates(base, volume, true), motion, motionPath)
        && motion.width == color.width && motion.height == color.height;
    if (baked.recipe.output.motionVectors && !hasMotion) {
        error = "The Fluid Motion Vector Atlas is missing or its size does not match";
        return false;
    }
    if (hasMotion && strength <= 0.0f) {
        error = "The Motion Vector strength is unknown. Specify motionStrength";
        return false;
    }
    entry->colorPath = colorPath;
    entry->motionPath = hasMotion ? motionPath : std::string{};
    entry->colorStamp = FluidExtrasCaptureStamp(entry->colorPath);
    entry->motionStamp = FluidExtrasCaptureStamp(entry->motionPath);
    FluidExtrasShrinkPreview(color, grid);
    if (hasMotion) {
        FluidExtrasShrinkPreview(motion, grid);
    }
    if (!volume && !asset::FluidShadingIsPremultiplied(baked.shading)) {
        FluidExtrasPremultiply(color.rgba);
    }

    asset::BakedVolumeFlipbook flipbook;
    flipbook.atlasWidth = color.width;
    flipbook.atlasHeight = color.height;
    flipbook.tileSize = color.width / static_cast<std::uint32_t>(grid.columns);
    flipbook.grid = grid;
    flipbook.frameDt = 1.0f / (std::max)(entry->fps, 0.1f);
    flipbook.loop = loop;
    flipbook.motionStrength = hasMotion ? strength : 0.0f;
    flipbook.colorRgba8 = std::move(color.rgba);
    if (hasMotion) {
        flipbook.motionRgba8 = std::move(motion.rgba);
    } else {
        flipbook.motionRgba8.assign(static_cast<std::size_t>(color.width) * color.height * 4, 0);
        for (std::size_t i = 0; i + 3 < flipbook.motionRgba8.size(); i += 4) {
            flipbook.motionRgba8[i] = 128;
            flipbook.motionRgba8[i + 1] = 128;
            flipbook.motionRgba8[i + 3] = 255;
        }
    }
    // Playtest は描画フレーム開始前に準備を要求する。GPU 転送は Render へ送る。
    entry->pendingFlipbook = std::move(flipbook);
    entry->frame = frame;
    entry->uploadPending = true;
    capture.current = entry.get();
    capture.entries.push_back(std::move(entry));
    return true;
}

void RenderFluidPlaybackCapture(EditorContext& ctx)
{
    FluidPlaybackCaptureState& capture = FluidExtras(ctx).capture;
    FluidPlaybackCaptureEntry* entry = capture.current;
    if (entry == nullptr || ctx.renderer == nullptr || ctx.resources == nullptr) {
        return;
    }
    if (entry->uploadPending) {
        std::string error;
        if (!entry->compare.Upload(*ctx.resources, std::move(entry->pendingFlipbook), error)) {
            capture.current = nullptr;
            return;
        }
        entry->uploadPending = false;
    }
    entry->compare.Render(*ctx.renderer, *ctx.resources, entry->frame / entry->fps, entry->fps, 1.0f,
                          asset::VolumePreviewBackground::Dark);
}

bool CaptureFluidPlayback(EditorContext& ctx, std::vector<std::uint8_t>& png)
{
    FluidPlaybackCaptureState& capture = FluidExtras(ctx).capture;
    const FluidPlaybackCaptureEntry* entry = capture.current;
    if (entry == nullptr || entry->uploadPending || ctx.renderer == nullptr || ctx.resources == nullptr) {
        return false;
    }
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    const auto target = entry->compare.Target();
    return target.IsValid() && ctx.renderer->CaptureRenderTargetToPng(target, *ctx.resources, png, width, height);
}

void ShutdownFluidPlaybackCapture(EditorContext& ctx)
{
    FluidPlaybackCaptureState& capture = FluidExtras(ctx).capture;
    capture.current = nullptr;
    if (ctx.resources != nullptr)
        for (auto& entry : capture.entries) {
            entry->compare.Release(*ctx.resources);
        }
    capture.entries.clear();
}

/// @name 自動保存

bool TickFluidAutoSave(EditorContext& ctx, FluidDocument& document)
{
    FluidAutoSaveState& autoSave = FluidExtras(ctx).autoSave;
    if (!document.IsOpen()) {
        autoSave.hasRevision = false;
        autoSave.idle = 0.0f;
        return false;
    }
    // テンプレートは «作り始めの原本» で、開いて値を見ただけの人も多い。3 秒の無操作で黙って書くと、
    // 覗いただけのつもりが原本ごと別物になる (ShockRing.fluid が実際に消えた)。上書きは人が選ぶ。
    if (IsFluidTemplatePath(ctx, document.Path())) {
        return false;
    }
    const std::uint64_t revision = document.Revision();
    if (!autoSave.hasRevision || revision != autoSave.revision) {
        autoSave.hasRevision = true;
        autoSave.revision = revision;
        autoSave.idle = 0.0f;
        return false;
    }
    autoSave.idle += ImGui::GetIO().DeltaTime;
    if (!autoSave.enabled || !document.IsDirty()) {
        return false;
    }
    // ドラッグの途中で書くと、手を離すまでの中間の姿が .fluid に残る (Undo も 1 つに畳めていない)。
    if (document.InInteractiveEdit()) {
        return false;
    }
    // 外で書き換わったファイルへ黙って上書きすると、相手の変更が消える。解決は人が選ぶ。
    if (document.HasExternalConflict()) {
        return false;
    }
    if (autoSave.idle < kFluidAutoSaveDelay) {
        return false;
    }

    std::string error;
    const bool saved = document.Save(ctx, error);
    // 失敗しても毎フレーム書きに行かないよう、成否に関わらず間を置き直す。
    autoSave.idle = 0.0f;
    autoSave.revision = document.Revision();
    return saved;
}

bool FluidAutoSaveEnabled(const EditorContext& ctx)
{
    (void)ctx;
    return FluidExtras(ctx).autoSave.enabled;
}

void SetFluidAutoSaveEnabled(EditorContext& ctx, bool enabled)
{
    FluidAutoSaveState& autoSave = FluidExtras(ctx).autoSave;
    if (autoSave.enabled == enabled) {
        return;
    }
    autoSave.enabled = enabled;
    autoSave.idle = 0.0f;
    // 次の起動へ持ち越す値なので、終了を待たずに editor_settings.toml へ書かせる
    // (EditorSettings::autosave.fluidEditor が保存先)。
    ctx.requests.Post(request::SaveEditorSettings{});
}

/// @name 部品の控え

void SetFluidPartClipboard(EditorContext& ctx, const fluid::FluidRecipe& recipe, FluidSelectionKind list, int index)
{
    if (index < 0) {
        return;
    }
    const auto at = static_cast<std::size_t>(index);
    FluidPartClipboardState next;
    switch (list) {
    case FluidSelectionKind::Source:
        if (at >= recipe.sources.size()) {
            return;
        }
        next.holder.sources.push_back(recipe.sources[at]);
        break;
    case FluidSelectionKind::Force:
        if (at >= recipe.forces.size()) {
            return;
        }
        next.holder.forces.push_back(recipe.forces[at]);
        break;
    case FluidSelectionKind::Collider:
        if (at >= recipe.colliders.size()) {
            return;
        }
        next.holder.colliders.push_back(recipe.colliders[at]);
        break;
    default:
        return;
    }
    next.kind = list;
    // 表示名は «控えた時点» のものを持つ。元の .fluid を閉じた後でもメニューに何が入っているか出す。
    next.label = fluidui::PartDisplayName(recipe, list, index);
    FluidExtras(ctx).partClipboard = std::move(next);
}

bool HasFluidPartClipboard(const EditorContext& ctx)
{
    return FluidPartClipboardMatches(ctx, FluidExtras(ctx).partClipboard.kind);
}

bool FluidPartClipboardMatches(const EditorContext& ctx, FluidSelectionKind list)
{
    const FluidPartClipboardState& clipboard = FluidExtras(ctx).partClipboard;
    if (clipboard.kind == FluidSelectionKind::None || clipboard.kind != list) {
        return false;
    }
    std::size_t count = 0;
    FluidExtrasVisitPartVector(clipboard.holder, list, [&count](const auto& parts) { count = parts.size(); });
    return count > 0;
}

FluidSelectionKind FluidPartClipboardKind(const EditorContext& ctx)
{
    return HasFluidPartClipboard(ctx) ? FluidExtras(ctx).partClipboard.kind : FluidSelectionKind::None;
}

std::string FluidPartClipboardLabel(const EditorContext& ctx)
{
    return HasFluidPartClipboard(ctx) ? FluidExtras(ctx).partClipboard.label : std::string{};
}

bool PasteFluidPartClipboard(EditorContext& ctx, fluid::FluidRecipe& recipe, FluidSelectionKind list, int at)
{
    if (!FluidPartClipboardMatches(ctx, list)) {
        return false;
    }
    const FluidPartClipboardState& clipboard = FluidExtras(ctx).partClipboard;

    int count = 0;
    FluidExtrasVisitPartVector(recipe, list,
                               [&count](const auto& parts) { count = static_cast<int>(parts.size()); });
    if (count >= MaxParts(list)) {
        return false;
    }

    const int insertAt = (at < 0 || at > count) ? count : at;
    const auto offset = static_cast<std::ptrdiff_t>(insertAt);
    switch (list) {
    case FluidSelectionKind::Source:
        recipe.sources.insert(recipe.sources.begin() + offset, clipboard.holder.sources.front());
        break;
    case FluidSelectionKind::Force:
        recipe.forces.insert(recipe.forces.begin() + offset, clipboard.holder.forces.front());
        break;
    case FluidSelectionKind::Collider:
        recipe.colliders.insert(recipe.colliders.begin() + offset, clipboard.holder.colliders.front());
        break;
    default:
        return false;
    }

    std::string base;
    VisitPart(recipe, list, insertAt, [&base](const auto& part) { base = part.name; });
    const std::string unique = MakeUniqueFluidPartName(recipe, list, base, insertAt);
    if (unique != base) {
        VisitPart(recipe, list, insertAt, [&unique](auto& part) { part.name = unique; });
    }
    return true;
}

std::string MakeUniqueFluidPartName(const fluid::FluidRecipe& recipe, FluidSelectionKind list,
                                    const std::string& base, int ignoreIndex)
{
    // 名前が空の部品は Outliner で "Source 2 (Cone)" と添字から呼ばれる。空のまま返せば衝突しない。
    if (base.empty()) {
        return base;
    }

    std::vector<std::string> used;
    FluidExtrasVisitPartVector(recipe, list, [&used, ignoreIndex](const auto& parts) {
        used.reserve(parts.size());
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (static_cast<int>(i) == ignoreIndex) {
                continue;
            }
            if (!parts[i].name.empty()) {
                used.push_back(parts[i].name);
            }
        }
    });
    const auto taken = [&used](const std::string& name) {
        return std::find(used.begin(), used.end(), name) != used.end();
    };
    if (!taken(base)) {
        return base;
    }

    const std::string stem = FluidExtrasStripNameCounter(base);
    // 上限は部品の数 (16) で足りるが、名前だけ手で揃えた列に当たっても止まらない程度に取る。
    for (int serial = 1; serial < 1000; ++serial) {
        const std::string candidate = stem + " (" + std::to_string(serial) + ")";
        if (!taken(candidate)) {
            return candidate;
        }
    }
    return base;
}

} // namespace fbzz::editor::fluideditor
