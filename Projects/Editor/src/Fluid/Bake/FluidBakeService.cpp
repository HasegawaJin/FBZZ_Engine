/// @file    FluidBakeService.cpp
/// @brief   .fluid の焼きとプレビューを受け付けるエディター常駐のジョブ窓口
/// @author  Hasegawa Jin
/// @date    2026-09-12
#include <Editor/Fluid/Bake/FluidBakeService.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Preview/FlipbookInspector.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Engine/Fluid/Baking/FluidBakeBudget.hpp>
#include <Engine/Fluid/Baking/FluidBaker.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Fluid/Solver/FluidSolver.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Engine/Fluid/Baking/FluidVolumeBake.hpp>
#include <Engine/Fluid/Flipbook/VolumeFlipbookBaker.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <DirectXTex.h>
#include <Editor/Util/ComScope.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <numeric>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

constexpr std::size_t kFinishedJobsKept = 32;
/// @note 3D プレビューは CPU で解く液体だと 1 コマ目まで数十秒かかる。これを超えたら諦める。
constexpr float kVolumePreviewTimeoutSeconds = 180.0f;
/// @note 解けたのに読み戻せない (RT が作れていない) まま回り続けないよう、連続失敗の上限を置く。
constexpr int kVolumePreviewReadbackRetries = 4;

bool SavePngRgba8(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                  std::vector<std::uint8_t>& pixels, std::string& outError)
{
    const ComScope com;
    std::error_code directoryError;
    std::filesystem::create_directories(path.parent_path(), directoryError);
    DirectX::Image image{};
    image.width = width;
    image.height = height;
    image.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image.rowPitch = static_cast<std::size_t>(width) * 4;
    image.slicePitch = image.rowPitch * height;
    image.pixels = pixels.data();
    if (FAILED(DirectX::SaveToWICFile(image, DirectX::WIC_FLAGS_NONE, GUID_ContainerFormatPng, path.c_str()))) {
        outError = "Cannot write the PNG: " + util::path_util::ToUtf8(path);
        return false;
    }
    return true;
}

std::string PathKey(const std::string& path)
{
    std::string key = util::path_util::NormalizePathSeparators(path);
    for (char& c : key) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return key;
}

std::string StemOf(const std::string& path)
{
    return util::path_util::ToUtf8(util::path_util::FromUtf8(path).stem());
}

/// @brief 既存 GUID と材質の編集値を仮出力へ引き継ぐ。
bool PrepareFluidBakeStage(const std::filesystem::path& finalDirectory,
                           const std::filesystem::path& stageParent, const std::string& stem,
                           std::uint32_t id, bool includeDerived, const std::string& vfxPath,
                           std::filesystem::path& outStage, std::string& outError)
{
    std::error_code error;
    std::filesystem::create_directories(finalDirectory, error);
    if (error) {
        outError = "Cannot create the output destination: " + error.message();
        return false;
    }
    std::filesystem::create_directories(stageParent, error);
    if (error) {
        outError = "Cannot create the temporary output destination: " + error.message();
        return false;
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    outStage = stageParent / (".fluid-bake-stage-" + std::to_string(id) + "-" + std::to_string(stamp));
    if (!std::filesystem::create_directories(outStage, error) || error) {
        outError = "Cannot create the temporary output destination: " + error.message();
        return false;
    }
    static constexpr std::array<const char*, 19> suffixes{
        ".png.meta", ".dds.meta", "_mv.png.meta", "_mv.dds.meta",
        "_6wayP.png.meta", "_6wayP.dds.meta", "_6wayN.png.meta", "_6wayN.dds.meta",
        "_6wayC.png.meta", "_6wayC.dds.meta", "_6wayE.png.meta", "_6wayE.dds.meta",
        "_Flipbook.png.meta", "_Flipbook.dds.meta", "_MV.png.meta", "_MV.dds.meta",
        "_Velocity.png.meta", ".mat", ".mat.meta"
    };
    for (const char* suffix : suffixes) {
        if (!includeDerived && (std::string_view(suffix) == ".mat"
            || std::string_view(suffix) == ".mat.meta")) {
            continue;
        }
        const auto source = finalDirectory / (stem + suffix);
        if (!std::filesystem::exists(source, error)) {
            error.clear();
            continue;
        }
        std::filesystem::copy_file(source, outStage / source.filename(),
                                   std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            outError = "Cannot copy the existing asset settings to the temporary output: " + error.message();
            return false;
        }
    }
    if (includeDerived && !vfxPath.empty()) {
        const auto vfx = util::path_util::FromUtf8(vfxPath);
        for (const auto& source : { vfx, std::filesystem::path(asset::MetaSidecarPath(vfx.string())) }) {
            if (!std::filesystem::exists(source, error)) {
                error.clear();
                continue;
            }
            std::filesystem::copy_file(source, outStage / source.filename(),
                                       std::filesystem::copy_options::overwrite_existing, error);
            if (error) {
                outError = "Cannot copy the existing VFX settings to the temporary output: " + error.message();
                return false;
            }
        }
    }
    return true;
}

/// @brief 仮出力一式を公開し、途中の失敗では古いファイルを戻す。
bool PublishFluidBakeStage(const std::filesystem::path& stage,
                           const std::filesystem::path& finalDirectory,
                           const std::string& vfxPath, std::vector<std::string>& outPaths,
                           std::string& outError, bool& outRollbackIncomplete)
{
    outRollbackIncomplete = false;
    struct Entry {
        std::filesystem::path source; ///< 公開元の仮出力ファイル。
        std::filesystem::path target; ///< 公開先のファイル。
        std::filesystem::path backup; ///< 公開前の既存ファイルの退避先。
        bool backedUp = false; ///< 既存ファイルを退避したか。
        bool published = false; ///< 仮出力を公開先へ移したか。
    };
    std::vector<Entry> entries;
    std::error_code error;
    for (std::filesystem::directory_iterator it(stage, error), end; !error && it != end; it.increment(error)) {
        if (!it->is_regular_file()) {
            continue;
        }
        const auto name = it->path().filename();
        const std::string file = util::path_util::ToUtf8(name);
        if (file.ends_with(".meta")) {
            const auto assetFile = stage / util::path_util::FromUtf8(file.substr(0, file.size() - 5));
            if (!std::filesystem::exists(assetFile, error)) {
                error.clear();
                continue;
            }
        }
        const bool isVfx = !vfxPath.empty() && (file == util::path_util::GetFilename(vfxPath)
            || file == asset::MetaSidecarPath(util::path_util::GetFilename(vfxPath)));
        const auto target = isVfx
            ? util::path_util::FromUtf8(vfxPath + (file.ends_with(".meta") ? ".meta" : ""))
            : finalDirectory / name;
        entries.push_back({ it->path(), target, stage / "backup" / name });
    }
    if (error) {
        outError = "Cannot enumerate the temporary output: " + error.message();
        return false;
    }
    const auto priority = [](const Entry& entry) {
        const std::string name = entry.target.filename().string();
        if (name.ends_with(".vfx.meta")) {
            return 5;
        }
        if (name.ends_with(".vfx")) {
            return 4;
        }
        if (name.ends_with(".mat.meta")) {
            return 3;
        }
        if (name.ends_with(".mat")) {
            return 2;
        }
        return name.ends_with(".meta") ? 1 : 0;
    };
    std::stable_sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
        return priority(a) < priority(b);
    });
    for (const Entry& entry : entries) {
        const bool exists = std::filesystem::exists(entry.target, error);
        if (error) {
            break;
        }
        if (exists && !std::filesystem::is_regular_file(entry.target, error)) {
            outError = "The Bake output destination is not a file: "
                + util::path_util::ToUtf8(entry.target);
            return false;
        }
        if (error) {
            break;
        }
    }
    if (error) {
        outError = "Cannot inspect the Bake output destination: " + error.message();
        return false;
    }
    std::filesystem::create_directories(stage / "backup", error);
    if (error) {
        outError = "Cannot create the recovery folder: " + error.message();
        return false;
    }
    for (Entry& entry : entries) {
        std::filesystem::create_directories(entry.target.parent_path(), error);
        if (error) {
            break;
        }
        if (std::filesystem::exists(entry.target, error)) {
            std::filesystem::rename(entry.target, entry.backup, error);
            if (error) {
                break;
            }
            entry.backedUp = true;
        }
        std::filesystem::rename(entry.source, entry.target, error);
        if (error) {
            break;
        }
        entry.published = true;
        outPaths.push_back(util::path_util::ToUtf8(entry.target));
    }
    if (!error) {
        return true;
    }
    outError = "Cannot commit the Bake output: " + error.message();
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        std::error_code rollback;
        if (it->published) {
            std::filesystem::remove(it->target, rollback);
        }
        if (it->backedUp) {
            std::filesystem::rename(it->backup, it->target, rollback);
        }
        if (rollback) {
            outRollbackIncomplete = true;
            outError += " / recovery failed: " + rollback.message();
        }
    }
    if (outRollbackIncomplete) {
        outError += " / recovery file: " + util::path_util::ToUtf8(stage / "backup");
    }
    outPaths.clear();
    return false;
}

/// @brief 仮出力フォルダーの削除スレッドを持ち、プロセスの終了時 (静的変数の破棄) か JoinAll で join する入れ物。
/// @note スレッドの寿命: Run で起動し、次の Run (完了済みの回収)・JoinAll・デストラクターのどれかで必ず join する。detach しないので、終了時に削除が途中で打ち切られず、終了処理と重なって走り続けることも無い。
class FluidBakeStageRemover {
public:
    FluidBakeStageRemover() = default;
    FluidBakeStageRemover(const FluidBakeStageRemover&) = delete;
    FluidBakeStageRemover& operator=(const FluidBakeStageRemover&) = delete;

    ~FluidBakeStageRemover() { JoinAll(); }

    /// @brief stage の削除を別スレッドで始める。待たない。
    /// @param[in] stage 削除する仮出力フォルダー。スレッドへ move して渡し、以降呼び出し側は触らない。
    void Run(std::filesystem::path stage)
    {
        // Run: メインスレッドから呼ばれる。mutex が守るのは removals (スレッドの一覧) だけ。
        // 静的変数なので、終了処理 (デストラクター) と別スレッドからの呼び出しが重なっても一覧が壊れないようにロックを取る。ロック中には、完了済みスレッドの join (すぐ戻る) と一覧への追加しかしない。
        std::lock_guard<std::mutex> lock(m_mutex);
        // 完了済みのスレッドを先に片付ける。done は最後の store なので、acquire で true と見えたスレッドはもう何も触らず、join はすぐ戻る。
        std::erase_if(m_removals, [](Removal& removal) {
            if (!removal.done->load(std::memory_order_acquire)) {
                return false;
            }
            removal.thread.join();
            return true;
        });
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::thread thread([stage = std::move(stage), done]() {
            std::error_code error;
            std::filesystem::remove_all(stage, error);
            done->store(true, std::memory_order_release);
        });
        m_removals.push_back(Removal{ std::move(thread), std::move(done) });
    }

    /// @brief 走っている削除を全て待つ。
    void JoinAll()
    {
        // JoinAll: 終了処理から呼ばれ、削除が終わるまで待つ。remove_all はファイルを消すだけで他のスレッドと共有するデータを触らないので、待ってもデッドロックしない。
        std::lock_guard<std::mutex> lock(m_mutex);
        for (Removal& removal : m_removals) {
            if (removal.thread.joinable()) {
                removal.thread.join();
            }
        }
        m_removals.clear();
    }

private:
    struct Removal {
        std::thread thread; ///< 削除を行うスレッド。
        std::shared_ptr<std::atomic<bool>> done; ///< 削除が終わったら release で true にする印。
    };

    std::mutex m_mutex; ///< m_removals を守るミューテックス。
    std::vector<Removal> m_removals; ///< 起動したままの削除スレッド。
};

FluidBakeStageRemover& StageRemover()
{
    // 関数内の静的変数は、初めて呼ばれたときに作られ、プロセス終了時に破棄される (そのとき残りのスレッドを join する)。
    static FluidBakeStageRemover remover;
    return remover;
}

void RemoveFluidBakeStage(std::filesystem::path stage)
{
    // RemoveFluidBakeStage: メインスレッドから呼ばれ、仮出力フォルダーの削除を別スレッドへ任せる。
    // 巨大な PNG/DDS が入っていると remove_all に時間がかかり、UI のフレームが止まるため。
    // 他のスレッドと共有するデータは無い (stage はスレッドへ move して渡し、以降メインは触らない)。
    if (stage.empty()) {
        return;
    }
    // detach しない: スレッドは StageRemover が持ち、Shutdown かプロセス終了時に join する。detach だと終了処理と重なって削除が走り続けたり、途中で打ち切られたりする。
    StageRemover().Run(std::move(stage));
}

/// @brief 仮 Bake の計算量を落とす。時間範囲は変えず、サンプルするコマ数だけ減らす。
void ApplyFluidDraftQuality(fluid::FluidRecipe& recipe)
{
    recipe.output.columns = (std::min)(recipe.output.columns, 4);
    recipe.output.rows = (std::min)(recipe.output.rows, 4);
    recipe.output.frameSize = (std::min)(recipe.output.frameSize, 128);
    recipe.output.supersampling = 1;
    recipe.output.motionVectors = false;
    recipe.output.vectorField = false;
    recipe.gas.resolution = (std::min)(fluid::ResolveGasResolution(recipe), 64);
    recipe.bake.volumeResolution = (std::min)(recipe.bake.volumeResolution, 64);
    recipe.bake.raySteps = (std::min)(recipe.bake.raySteps, 128);
    recipe.bake.shadowSteps = (std::min)(recipe.bake.shadowSteps, 8);
    recipe.bake.sixWayLightmaps = false;
    fluid::NormalizeFluidOutput(recipe.output);
}

struct PreviewOutcome {
    bool success = false; ///< 焼きに成功したか。
    std::string message; ///< 失敗時のメッセージ。
    std::string fingerprint; ///< 入力の指紋。
    int frame = 0; ///< プレビューしたフレーム番号。
    std::uint32_t seed = 0; ///< プレビューに使った乱数シード。
};

/// @brief コマを市松の上へ合成し、不透明な 8bit の画像にする。
/// @param[in] frame 合成するコマ。
/// @param[in] shading コマの描画方式。
/// @return 不透明な RGBA 8bit の画素列。
/// @note Inspector のプレビューと同じ式で合成する。透過のまま出さない理由は、読む側 (AI・画像ビューアー) ごとに下地が違い、同じ PNG が別の絵に見えるため。
std::vector<std::uint8_t> CompositeFrame(const asset::FluidFrameImage& frame, fluid::FluidShading shading)
{
    const bool premultiplied = asset::FluidShadingIsPremultiplied(shading);
    const bool additive = shading == fluid::FluidShading::Glow;
    const int size = frame.size;
    const int checker = (std::max)(size / 16, 1);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size * 4);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y) * size + x;
            const float* rgba = &frame.rgba[pixel * 4];
            const float background = (((x / checker) + (y / checker)) & 1) != 0 ? 0.22f : 0.12f;
            for (int c = 0; c < 3; ++c) {
                float value = 0.0f;
                if (premultiplied) {
                    value = rgba[c] + background * (1.0f - rgba[3]);
                } else if (additive) {
                    value = background + rgba[c] * rgba[3];
                } else {
                    value = rgba[c] * rgba[3] + background * (1.0f - rgba[3]);
                }
                pixels[pixel * 4 + c] = static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
            pixels[pixel * 4 + 3] = 255;
        }
    }
    return pixels;
}

/// @brief 合成済みのタイルをシートの (originX, originY) へ貼る。
void BlitTile(const std::vector<std::uint8_t>& tile, int tileSize, int sheetWidth, int originX, int originY,
              std::vector<std::uint8_t>& sheet)
{
    for (int y = 0; y < tileSize; ++y) {
        const std::size_t source = static_cast<std::size_t>(y) * tileSize * 4;
        const std::size_t destination =
            (static_cast<std::size_t>(originY + y) * sheetWidth + originX) * 4;
        if (destination + static_cast<std::size_t>(tileSize) * 4 > sheet.size()) {
            return;
        }
        std::copy_n(tile.begin() + static_cast<std::ptrdiff_t>(source), static_cast<std::size_t>(tileSize) * 4,
                    sheet.begin() + static_cast<std::ptrdiff_t>(destination));
    }
}

/// @brief 2D のプレビューを別スレッドで解き、PNG に書き出す。
/// @param[in] source 解くレシピ。
/// @param[in] request プレビューの要求。
/// @param[in] pngPath 書き出す PNG のパス。
/// @param[out] progress 進行度 [0,1]。
/// @param[in] cancel 立てると中断する。
/// @return プレビューの結果。
/// @note 焼きと同じ入口 (RenderFluidBakeFrames) でコマを解く。
PreviewOutcome RunFlatPreview(const fluid::FluidRecipe& source, const FluidPreviewRequest& request,
                              const std::filesystem::path& pngPath, std::atomic<float>& progress,
                              const std::atomic<bool>& cancel)
{
    // RunFlatPreview: std::async のワーカースレッドで動く 2D プレビューの本体。メインスレッドは Tick で結果を受け取る。
    // ワーカーとメインが共有するのは progress (進行度)・cancel (中断要求)・pngPath (書き出し先) だけ。recipe と request はコピーを受け取っているので、共有しない。
    // progress と cancel は atomic で、メモリオーダーは relaxed を使う。
    // メモリオーダーとは、ある書き込みが他スレッドからいつ・どの順で見えるかの約束である。relaxed は「値そのものが壊れず読める」ことだけを保証し、他の変数との順序は保証しない。
    // progress は表示用の数値、cancel は「そのうち気づけばよい合図」で、これらを根拠に他のデータを読み書きしないので relaxed で足りる。
    // (二つ以上のスレッドが同じ変数を同時に触り、うち一つが書き込みである状態をデータ競合と呼ぶ。C++ では未定義動作だが、atomic ならデータ競合にならない。)
    // レシピを手元へコピーして使う。ワーカーが動いている間に、呼び出し元のレシピが書き換えられても影響を受けないようにするため。
    fluid::FluidRecipe recipe = source;
    if (request.seed != 0) {
        recipe.seed = request.seed;
    }
    // 時間刻みの計画から、プレビューするコマ番号を決める。frame が指定されていればそれを、無ければ time (秒) に対応するコマを使う。
    const fluid::FluidStepPlan plan = fluid::MakeFluidStepPlan(recipe);
    const int frame = request.frame >= 0 ? std::clamp(request.frame, 0, plan.frameCount - 1)
                                         : plan.FrameOfTime(request.time);
    const int variants = std::clamp(request.variants, 1, 16);
    const bool seedSheet = request.contactSheet && variants > 1;
    const int sheetSize = std::clamp(request.size, 32, 2048);
    const fluid::FluidShading shading = fluid::EffectiveShading(recipe);

    int columns = 1;
    int rows = 1;
    if (seedSheet) {
        columns = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(variants))));
        rows = (variants + columns - 1) / columns;
    } else if (request.contactSheet) {
        columns = (std::max)(recipe.output.columns, 1);
        rows = (std::max)(recipe.output.rows, 1);
    }
    const int tile = std::clamp(sheetSize / (std::max)(columns, rows), 16, 1024);
    const int sheetWidth = tile * columns;
    const int sheetHeight = tile * rows;
    // プレビュー画像 (RGBA8) の下地。アルファを 255 (不透明) で初期化し、塗られなかった部分が透明にならないようにする。
    std::vector<std::uint8_t> sheet(static_cast<std::size_t>(sheetWidth) * sheetHeight * 4, 0);
    for (std::size_t i = 3; i < sheet.size(); i += 4) {
        sheet[i] = 255;
    }

    const auto blit = [&](const asset::FluidFrameImage& image, int index) {
        if (image.size <= 0) {
            return;
        }
        const std::vector<std::uint8_t> pixels = CompositeFrame(image, shading);
        BlitTile(pixels, image.size, sheetWidth, (index % columns) * tile, (index / columns) * tile, sheet);
    };

    if (seedSheet) {
        // seed だけを振った試し。«ばらつきが欲しい» は乱数ではなく seed の並べ方で満たす —
// 気に入った 1 枚の seed をそのまま .fluid へ書けば、同じ絵が何度でも焼ける。
        for (int i = 0; i < variants; ++i) {
            // 1 枚解く前に中断要求を確認する。メインが立てた cancel をここで読み、true なら以降の計算を省いて抜ける。
            if (cancel.load(std::memory_order_relaxed)) {
                return { false, "Canceled" };
            }
            fluid::FluidRecipe variant = recipe;
            variant.seed = recipe.seed + static_cast<std::uint32_t>(i);
            asset::FluidFrameImage image;
            std::atomic<float> inner{ 0.0f };
            if (!asset::RenderFluidBakeFrame(variant, frame, tile, image, &inner, &cancel)) {
                return { false, "Failed to render the preview" };
            }
            blit(image, i);
            // 進行度を更新する。メインスレッドの Tick が load して UI に出す。最後の 5% は PNG の書き出し用に残している。
            progress.store(0.95f * static_cast<float>(i + 1) / static_cast<float>(variants),
                           std::memory_order_relaxed);
        }
    } else {
        std::vector<int> wanted;
        if (request.contactSheet) {
            wanted.resize(static_cast<std::size_t>(plan.frameCount));
            std::iota(wanted.begin(), wanted.end(), 0);
        } else {
            wanted.push_back(frame);
        }
        std::vector<asset::FluidFrameImage> images;
        // 複数コマをまとめて解く。progress と cancel は同じ atomic を渡し、内部のループが更新・確認する。
        if (!asset::RenderFluidBakeFrames(recipe, wanted, tile, images, { &progress, &cancel }))
            return { false, cancel.load(std::memory_order_relaxed) ? "Canceled"
                                                                   : "Failed to render the preview" };
        for (std::size_t i = 0; i < images.size(); ++i) {
            blit(images[i], static_cast<int>(i));
        }
    }

    std::string error;
    // PNG へ書き出す。ここは途中で中断できないため、cancel されても書き終わるまで走る (Cancel 側は orphans で完了を待つ)。
    if (!SavePngRgba8(pngPath, static_cast<std::uint32_t>(sheetWidth), static_cast<std::uint32_t>(sheetHeight),
                      sheet, error)) {
        return { false, error };
    }
    // 書き出しまで済んだので進行度を 100% にする。
    progress.store(1.0f, std::memory_order_relaxed);
    PreviewOutcome outcome;
    outcome.success = true;
    outcome.fingerprint = asset::BakeFingerprintOf(sheet);
    outcome.frame = frame;
    outcome.seed = recipe.seed;
    outcome.message = request.contactSheet
        ? (seedSheet ? "Arranged " + std::to_string(variants) + " seed variants"
                     : "Arranged all " + std::to_string(plan.frameCount) + " frames")
        : "Frame " + std::to_string(frame) + " written";
    return outcome;
}

} // namespace

/// @note スレッド: 状態 (active・finished・orphans・baker など) を触るのはメインスレッド (Tick と公開 API) だけで、ロックは無い。
/// @note 2D の焼きとプレビューだけ std::async のワーカーで走る。メインとの共有は progress・timing・cancel (atomic) と future の結果だけ。
/// @note 3D の焼きは GPU を使うので、ワーカーを使わずメインスレッドの Tick で 1 ステップずつ進める。
struct FluidBakeService::Impl {
    struct Job {
        FluidJobStatus status; ///< ジョブの状態。UI へ公開する。
        std::string key; ///< 同じ .fluid の重複を弾く鍵 (PathKey)。多層エフェクトの焼きは出力 .vfx のパスから作る。
        std::string fluidAbs; ///< .fluid ファイルの絶対パス。
        std::string projectRoot; ///< プロジェクトルート。
        std::filesystem::path finalDirectory; ///< 最終出力のディレクトリ。
        std::filesystem::path stageDirectory; ///< 仮出力のディレクトリ。公開が終わるまで最終出力に触れない。
        std::string outputStem; ///< 出力ファイル名の語幹。
        bool preserveStageOnFailure = false; ///< 失敗時に仮出力を残すか。
        fluid::FluidRecipe recipe; ///< 焼き対象のレシピ。
        bool volume = false; ///< 3D (ボリューム) の焼きか。
        FluidBakeRequest bakeRequest; ///< 2D の焼きの要求。
        std::vector<FluidEffectLayer> effectLayers; ///< エフェクトとして登録するレイヤー。
        std::vector<std::string> effectFiles; ///< 生成するエフェクトのファイル。
        std::vector<std::string> effectMaterials; ///< 生成するエフェクトのマテリアル。
        std::string effectVfxPath; ///< 生成する VFX ファイルのパス。
        std::size_t effectIndex = 0; ///< エフェクトの処理中のレイヤー番号。
        FluidPreviewRequest previewRequest; ///< プレビューの要求。
        asset::VolumeFlipbookBakeSettings volumeSettings; ///< 3D の焼きの設定。

        /// @note shared_ptr にする: キャンセル直後に残る WIC 書き込み中も Job より長く生存する。
        /// @note progress・timing・cancel はワーカーとメインの両方が読み書きする。atomic にして、値が壊れて読めることを防ぐ。
        /// @note メモリオーダーは relaxed: 進行度・所要時間は表示用で、cancel は「気づけばよい合図」。他のデータの受け渡しには使わず、結果は future が渡すため。
        std::shared_ptr<std::atomic<float>> progress = std::make_shared<std::atomic<float>>(0.0f);
        std::shared_ptr<asset::FluidBakeTiming> timing = std::make_shared<asset::FluidBakeTiming>(); ///< 焼きの各段階の所要時間。
        std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false); ///< キャンセル要求。true で worker が中断する。
        /// @note future はワーカーの戻り値を受け取る口。valid() かつ wait_for(0) が ready のときだけ get() する (get はワーカーが終わるまで待つので、Tick では待たずに調べる)。
        /// @note future の get() は、ワーカーが書いた全ての結果をメインから見えるようにする (同期点になる)。
        std::future<asset::FluidBakeResult> flatBake; ///< 2D の焼きの非同期結果。
        std::future<PreviewOutcome> flatPreview; ///< 2D のプレビューの非同期結果。

        bool previewRecorded = false; ///< プレビューを記録済みか。
        int readbackMisses = 0; ///< 3D プレビューの読み戻しに失敗した回数。上限を超えるとジョブを失敗にする。
        std::chrono::steady_clock::time_point started; ///< ジョブを開始した時刻。
        std::chrono::steady_clock::time_point lastTimingTick; ///< 所要時間を最後に更新した時刻。
        std::chrono::steady_clock::time_point lastCompletedTick; ///< フレーム完了数を最後に更新した時刻。
        int lastCompletedFrames = 0; ///< 最後に更新した時点の完了フレーム数。
    };

    struct Finished {
        FluidJobStatus status; ///< 完了したジョブの状態。
        bool hasFlat = false; ///< 2D の結果を持つか。
        asset::FluidBakeResult flat; ///< 2D の焼きの結果。
        bool hasVolume = false; ///< 3D の結果を持つか。
        asset::VolumeFlipbookBakeResult volume; ///< 3D の焼きの結果。
        asset::VolumeFlipbookBakeSettings volumeSettings; ///< 3D の焼きの設定。
    };

    /// @note キャンセル後の 2D worker は完了まで保持し、同じ .fluid の次の焼きと競合させない。
    struct Orphan {
        std::string key; ///< キャンセルしたジョブの重複防止の鍵。
        std::filesystem::path stageDirectory; ///< worker が書き込み中の仮出力のディレクトリ。
        std::future<asset::FluidBakeResult> bake; ///< キャンセル後に完了を待つ 2D の焼きの結果。
        std::future<PreviewOutcome> preview; ///< キャンセル後に完了を待つ 2D のプレビューの結果。
    };

    /// @note メインスレッドだけが触る。Job を unique_ptr にしているのは、Retire で vector から消えても他の Job の参照 (Job&) が無効にならないようにするため。
    std::vector<std::unique_ptr<Job>> active; ///< 実行中のジョブ。
    std::deque<Finished> finished; ///< 完了して UI へ渡す前のジョブ。
    /// @note orphans の future が破棄されるときは、std::async が返した future のため、ワーカーの終了まで待つ。Tick では待たず、終わったものだけを回収する。
    std::vector<Orphan> orphans; ///< キャンセル後も完了まで保持する 2D の worker。
    std::deque<std::string> reloadQueue; ///< 完了後に再読み込みするアセットのパス。
    asset::VolumeFlipbookBaker baker; ///< 3D の焼きを行う baker。
    renderer::ResourceManager* bakerResources = nullptr; ///< baker が使うリソース管理。所有しない。
    Job* volumeJob = nullptr; ///< baker を使っている実行中の 3D ジョブ。無ければ nullptr。
    std::uint32_t bakerResultJob = 0; ///< baker が今 Atlas を持っている 3D の焼きの ID。TakeBakedFlipbook の持ち主。
    std::uint32_t nextId = 1; ///< 次に割り当てるジョブ ID。
    bool previewSwitchAsked = false; ///< 前のフレームに AllowVolumePreviewSwitch が呼ばれたか。
    bool previewSwitchAllowed = true; ///< 3D のプレビューへ切り替えてよいか。

    /// @brief 同じ鍵の焼きが実行中、または中止後の worker が残っているかを調べる。
    /// @param[in] key 重複を弾く鍵。空なら常に false。
    /// @return 実行中のジョブ、そのエフェクトのファイル、残った worker のいずれかが鍵と一致したら true。
    [[nodiscard]] bool KeyBusy(const std::string& key) const
    {
        if (key.empty()) {
            return false;
        }
        for (const auto& job : active) {
            if (job->key == key) {
                return true;
            }
            for (const auto& file : job->effectFiles)
                if (PathKey(file) == key) {
                    return true;
                }
        }
        return std::any_of(orphans.begin(), orphans.end(), [&](const Orphan& orphan) {
            return orphan.key == key;
        });
    }

    /// @brief 完了したジョブの結果を ID で探す。
    /// @param[in] id ジョブ ID。
    /// @return 見つかった結果。無ければ nullptr。
    [[nodiscard]] const Finished* FindFinished(std::uint32_t id) const
    {
        for (const Finished& record : finished)
            if (record.status.id == id) {
                return &record;
            }
        return nullptr;
    }

    Job& Add(std::unique_ptr<Job> job, FluidJobKind kind)
    {
        job->status.id = nextId++;
        if (nextId == 0) {
            nextId = 1;
        }
        job->status.kind = kind;
        job->status.state = FluidJobState::Queued;
        job->status.message = "Waiting";
        active.push_back(std::move(job));
        return *active.back();
    }

    void Retire(Job& job, Finished record)
    {
        record.status = job.status;
        if (volumeJob == &job) {
            volumeJob = nullptr;
        }
        const auto it = std::find_if(active.begin(), active.end(),
                                     [&](const std::unique_ptr<Job>& entry) { return entry.get() == &job; });
        if (it != active.end()) {
            active.erase(it);
        }
        finished.push_back(std::move(record));
        while (finished.size() > kFinishedJobsKept) {
            finished.pop_front();
        }
    }

    void Fail(Job& job, std::string message)
    {
        job.status.state = FluidJobState::Failed;
        job.status.message = std::move(message);
        if (!job.preserveStageOnFailure) {
            RemoveFluidBakeStage(job.stageDirectory);
        }
        Retire(job, {});
    }

    bool PrepareStage(Job& job)
    {
        job.finalDirectory = job.volume
            ? util::path_util::FromUtf8(job.volumeSettings.outputDirectory)
            : util::path_util::FromUtf8(job.fluidAbs).parent_path();
        job.outputStem = job.volume ? job.volumeSettings.baseName : StemOf(job.fluidAbs);
        std::filesystem::path stageParent = job.finalDirectory;
        if (!job.projectRoot.empty()) {
            const auto assets = asset::ProjectAssetsDirPath(util::path_util::FromUtf8(job.projectRoot));
            if (util::path_util::IsChildPathText(util::path_util::ToUtf8(job.finalDirectory),
                                                   util::path_util::ToUtf8(assets))) {
                stageParent = util::path_util::FromUtf8(job.projectRoot) / "Library" / "FluidBakeStage";
            }
        }
        std::string error;
        if (!PrepareFluidBakeStage(job.finalDirectory, stageParent, job.outputStem, job.status.id,
                                   !job.status.draft && !job.fluidAbs.empty(), job.bakeRequest.vfxPath,
                                   job.stageDirectory, error)) {
            Fail(job, error);
            return false;
        }
        return true;
    }

    /// @brief 仮出力のファイルが公開される先のパスを求める。
    /// @param[in] job 対象のジョブ。
    /// @param[in] staged 仮出力のファイルのパス (UTF-8)。
    /// @return 最終出力のディレクトリにファイル名を付けたパス。staged が空なら空文字列。
    [[nodiscard]] std::string FinalOutputPath(const Job& job, const std::string& staged) const
    {
        if (staged.empty()) {
            return {};
        }
        return util::path_util::ToUtf8(job.finalDirectory
            / util::path_util::FromUtf8(staged).filename());
    }

    bool PublishStage(Job& job, std::string& outError)
    {
        std::vector<std::string> files;
        bool rollbackIncomplete = false;
        if (!PublishFluidBakeStage(job.stageDirectory, job.finalDirectory,
                                   job.bakeRequest.vfxPath, files, outError,
                                   rollbackIncomplete)) {
            job.preserveStageOnFailure = rollbackIncomplete;
            return false;
        }
        for (const std::string& file : files) {
            if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(std::filesystem::path(file).extension())) == asset::AssetKind::Meta) {
                continue;
            }
            job.status.outputs.push_back(file);
            if (!job.status.draft) {
                (void)asset::AssetDatabase::GuidFromPath(file);
                reloadQueue.push_back(file);
            }
        }
        RemoveFluidBakeStage(std::move(job.stageDirectory));
        job.stageDirectory.clear();
        return true;
    }

    /// @brief 焼いた .fluid の隣の .mat と、頼まれていれば 1 層の .vfx を書く。
    bool WriteDerivedAssets(Job& job, const FluidMaterialSource& source, float lifetime, EditorContext& ctx)
    {
        const std::string sibling = SiblingMaterialPath(job.fluidAbs);
        const std::filesystem::path stagedMaterial = job.stageDirectory
            / util::path_util::FromUtf8(sibling).filename();
        bool created = false;
        std::string error;
        if (WriteFluidParticleMaterial(util::path_util::ToUtf8(stagedMaterial), source, created, error,
                                       false)) {
            if (asset::AssetDatabase::EnsureGuidMetaUnindexed(
                    util::path_util::ToUtf8(stagedMaterial)).empty()) {
                job.status.message += "\nCannot save the .mat GUID to the temporary output";
                return false;
            }
            job.status.materialPath = sibling;
            job.status.message += created ? "\n.mat created: " : "\n.mat updated: ";
            job.status.message += NormalizeAssetPath(sibling);
        } else {
            job.status.message += "\n" + error;
            return false;
        }
        if (!job.bakeRequest.vfxPath.empty()) {
            const std::filesystem::path vfx = util::path_util::FromUtf8(job.bakeRequest.vfxPath);
            const std::string rootName = job.bakeRequest.vfxRootName.empty() ? StemOf(job.fluidAbs)
                                                                              : job.bakeRequest.vfxRootName;
            const std::filesystem::path stagedVfx = job.stageDirectory / vfx.filename();
            if (WriteSingleEmitterVfx(stagedVfx, rootName,
                                      NormalizeAssetPath(job.status.materialPath), lifetime)) {
                if (asset::AssetDatabase::EnsureGuidMetaUnindexed(
                        util::path_util::ToUtf8(stagedVfx)).empty()) {
                    job.status.message += "\nCannot save the .vfx GUID to the temporary output";
                    return false;
                }
                job.status.vfxPath = util::path_util::ToUtf8(vfx);
                job.status.message += "\n.vfx written: " + NormalizeAssetPath(job.status.vfxPath);
            } else {
                job.status.message += "\nCannot write the .vfx: " + job.bakeRequest.vfxPath;
                return false;
            }
        }
        (void)ctx;
        return true;
    }

    void FinishFlatBake(Job& job, EditorContext& ctx)
    {
        asset::FluidBakeResult result = job.flatBake.get();
        job.status.simulationSeconds = job.timing->simulationSeconds.load(std::memory_order_relaxed);
        job.status.renderSeconds = job.timing->renderSeconds.load(std::memory_order_relaxed);
        job.status.outputSeconds = job.timing->outputSeconds.load(std::memory_order_relaxed);
        job.status.slowestSimulationFrameSeconds = job.timing->slowestSimulationFrameSeconds.load(std::memory_order_relaxed);
        job.status.slowestSimulationFrame = job.timing->slowestSimulationFrame.load(std::memory_order_relaxed);
        job.status.slowestRenderFrameSeconds = job.timing->slowestRenderFrameSeconds.load(std::memory_order_relaxed);
        job.status.slowestRenderFrame = job.timing->slowestRenderFrame.load(std::memory_order_relaxed);
        job.status.elapsedSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - job.started).count();
        job.status.remainingSeconds = 0.0f;
        job.status.stage = 2;
        Finished record;
        record.hasFlat = true;
        job.status.progress = 1.0f;
        job.status.message = result.message;
        job.status.fingerprint = result.fingerprint;
        job.status.solverUsed = result.solverUsed;
        job.status.fallbackReason = result.fallbackReason;
        job.status.seed = job.recipe.seed;
        if (!result.success) {
            job.status.state = FluidJobState::Failed;
            RemoveFluidBakeStage(std::move(job.stageDirectory));
            record.flat = result;
            Retire(job, std::move(record));
            return;
        }
        if (!job.status.draft) {
            if (!WriteDerivedAssets(job, FluidMaterialSource::FromFlat(result),
                                    (std::max)(job.recipe.output.duration, 0.1f), ctx)) {
                Fail(job, job.status.message);
                return;
            }
        }
        std::string publishError;
        if (!PublishStage(job, publishError)) {
            Fail(job, publishError);
            return;
        }
        result.albedoPath = FinalOutputPath(job, result.albedoPath);
        result.motionVectorPath = FinalOutputPath(job, result.motionVectorPath);
        result.vectorFieldPath = FinalOutputPath(job, result.vectorFieldPath);
        record.flat = result;
        if (job.status.draft) {
            job.status.state = FluidJobState::Done;
            Retire(job, std::move(record));
            return;
        }
        if (ctx.flipbookInspector != nullptr) {
            InvalidateFlipbookAtlasPreview(*ctx.flipbookInspector);
        }
        asset::AssetManager::FlushFailed();
        ctx.requests.Post(request::RefreshAssetBrowser{});
        if (!job.effectLayers.empty()) {
            if (job.status.materialPath.empty()) {
                Fail(job, "Cannot save the template material: " + job.status.message);
                return;
            }
            job.effectMaterials.push_back(job.status.materialPath);
            ++job.effectIndex;
            if (job.effectIndex < job.effectLayers.size()) {
                job.fluidAbs = job.effectFiles[job.effectIndex];
                job.recipe = job.effectLayers[job.effectIndex].recipe;
                job.bakeRequest.fluidPath = job.fluidAbs;
                job.status.materialPath.clear();
                job.status.state = FluidJobState::Queued;
                job.progress->store(0.0f, std::memory_order_relaxed);
                job.status.progress = static_cast<float>(job.effectIndex) / static_cast<float>(job.effectLayers.size());
                return;
            }
            std::string error;
            const auto file = util::path_util::FromUtf8(job.effectVfxPath);
            if (!WriteLayeredFluidVfx(file, StemOf(job.effectVfxPath), job.effectLayers, job.effectMaterials, error)) {
                Fail(job, error);
                return;
            }
            job.status.vfxPath = job.effectVfxPath;
            job.status.outputs.push_back(job.effectVfxPath);
            job.status.message = "Created the effect template: " + NormalizeAssetPath(job.effectVfxPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
        job.status.state = FluidJobState::Done;
        Retire(job, std::move(record));
    }

    void FinishVolumeBake(Job& job, EditorContext& ctx)
    {
        job.status.elapsedSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - job.started).count();
        job.status.remainingSeconds = 0.0f;
        asset::VolumeFlipbookBakeResult result = baker.Result();
        Finished record;
        record.hasVolume = true;
        record.volumeSettings = job.volumeSettings;
        job.status.message = result.message;
        job.status.fingerprint = result.fingerprint;
        job.status.solverUsed = result.solverUsed;
        job.status.fallbackReason = result.fallbackReason;
        job.status.seed = job.recipe.seed;
        if (baker.State() == asset::VolumeFlipbookBakeState::Idle) {
            job.status.state = FluidJobState::Cancelled;
            RemoveFluidBakeStage(std::move(job.stageDirectory));
            Retire(job, std::move(record));
            return;
        }
        if (!result.success) {
            job.status.state = FluidJobState::Failed;
            RemoveFluidBakeStage(std::move(job.stageDirectory));
            record.volume = result;
            Retire(job, std::move(record));
            return;
        }
        job.status.colorEncodeSeconds = result.colorEncodeSeconds;
        job.status.motionEncodeSeconds = result.motionEncodeSeconds;
        job.status.sixWayEncodeSeconds = result.sixWayEncodeSeconds;
        if (!job.status.draft && !job.fluidAbs.empty()) {
            const float lifetime = (std::max)(static_cast<float>(result.frameCount) * job.volumeSettings.source.frameDt,
                                              0.1f);
            if (!WriteDerivedAssets(job, FluidMaterialSource::FromVolume(result, job.volumeSettings), lifetime, ctx)) {
                Fail(job, job.status.message);
                return;
            }
        }
        std::string publishError;
        if (!PublishStage(job, publishError)) {
            Fail(job, publishError);
            return;
        }
        for (std::string* path : { &result.colorPath, &result.motionPath, &result.sixWayPositivePath,
                                   &result.sixWayNegativePath, &result.sixWayAlbedoColorPath,
                                   &result.sixWayEmissionColorPath }) {
            *path = FinalOutputPath(job, *path);
        }
        record.volume = result;
        bakerResultJob = job.status.id;
        job.status.progress = 1.0f;
        if (!job.status.draft) {
            asset::AssetManager::FlushFailed();
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
        job.status.state = FluidJobState::Done;
        Retire(job, std::move(record));
    }

    void StartVolumeJob(Job& job, EditorContext& ctx)
    {
        job.started = std::chrono::steady_clock::now();
        job.lastTimingTick = job.started;
        job.lastCompletedTick = job.started;
        job.lastCompletedFrames = 0;
        bakerResources = ctx.resources;
        if (job.status.kind == FluidJobKind::Preview) {
            job.status.state = FluidJobState::Running;
            job.status.message = "Solving the preview";
            volumeJob = &job;
            return;
        }
        if (!PrepareStage(job)) {
            return;
        }
        asset::VolumeFlipbookBakeSettings working = job.volumeSettings;
        working.outputDirectory = util::path_util::ToUtf8(job.stageDirectory);
        std::string error;
        if (!baker.Begin(working, *ctx.resources, error)) {
            Fail(job, error);
            return;
        }
        // Begin で baker の前の Atlas は捨てられる。
        bakerResultJob = 0;
        job.status.state = FluidJobState::Running;
        job.status.message = "Baking";
        volumeJob = &job;
    }

    void TickVolumeBake(Job& job, EditorContext& ctx)
    {
        const auto now = std::chrono::steady_clock::now();
        const float sinceLast = std::chrono::duration<float>(now - job.lastTimingTick).count();
        job.lastTimingTick = now;
        switch (baker.State()) {
        case asset::VolumeFlipbookBakeState::Recording:
            job.status.simulationSeconds += sinceLast;
            job.status.stage = 0;
            break;
        case asset::VolumeFlipbookBakeState::AwaitingCapture:
            job.status.renderSeconds += sinceLast;
            job.status.stage = 1;
            break;
        case asset::VolumeFlipbookBakeState::Encoding:
            job.status.outputSeconds += sinceLast;
            job.status.stage = 2;
            break;
        default:
            break;
        }
        baker.Tick(*ctx.renderer, *ctx.resources);
        const int completed = baker.CompletedFrames();
        if (completed > job.lastCompletedFrames) {
            const auto completedAt = std::chrono::steady_clock::now();
            const float frameSeconds = std::chrono::duration<float>(completedAt - job.lastCompletedTick).count()
                / static_cast<float>(completed - job.lastCompletedFrames);
            if (frameSeconds > job.status.slowestRenderFrameSeconds) {
                job.status.slowestRenderFrameSeconds = frameSeconds;
                job.status.slowestRenderFrame = completed - 1;
            }
            job.lastCompletedFrames = completed;
            job.lastCompletedTick = completedAt;
        }
        job.status.elapsedSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - job.started).count();
        const int total = (std::max)(baker.TotalFrames(), 1);
        job.status.progress = std::clamp(static_cast<float>(baker.CompletedFrames()) / static_cast<float>(total),
                                          0.0f, 1.0f);
        job.status.remainingSeconds = job.status.progress > 0.02f && job.status.progress < 0.99f
            ? job.status.elapsedSeconds * (1.0f - job.status.progress) / job.status.progress : -1.0f;
        if (baker.State() == asset::VolumeFlipbookBakeState::Encoding) {
            job.status.state = FluidJobState::Encoding;
            job.status.message = "Writing (BC7 compression)";
        }
        if (!baker.IsBusy()) {
            FinishVolumeBake(job, ctx);
        }
    }

    /// @brief 3D のプレビューの進行を 1 フレーム進める。
    /// @param[in,out] job 進行中のジョブ。
    /// @param[in,out] ctx Editor の共有コンテキスト。
    /// @note RecordPreview で描いた次のフレームで読み戻す (理由は VolumeFlipbookBaker.hpp を参照)。
    void TickVolumePreview(Job& job, EditorContext& ctx)
    {
        const float elapsed =
            std::chrono::duration<float>(std::chrono::steady_clock::now() - job.started).count();
        if (job.previewRecorded && !baker.PreviewPending()) {
            std::vector<std::uint8_t> pixels;
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            if (baker.ReadbackPreview(*ctx.renderer, *ctx.resources, pixels, width, height)) {
                for (std::size_t i = 3; i < pixels.size(); i += 4) {
                    pixels[i] = 255;
                }
                std::string error;
                const std::filesystem::path png = util::path_util::FromUtf8(job.status.previewPngPath);
                if (!SavePngRgba8(png, width, height, pixels, error)) {
                    Fail(job, error);
                    return;
                }
                job.status.progress = 1.0f;
                job.status.state = FluidJobState::Done;
                job.status.fingerprint = asset::BakeFingerprintOf(pixels);
                job.status.solverUsed = baker.PreviewUsesGpu() ? "gpu" : "cpu";
                job.status.fallbackReason = baker.PreviewNoteIsFailure() ? std::string{} : baker.PreviewNote();
                job.status.message = "Frame " + std::to_string(job.previewRequest.frame) + " written";
                Retire(job, {});
                return;
            }
            if (++job.readbackMisses > kVolumePreviewReadbackRetries) {
                const std::string& reason = baker.Result().message;
                Fail(job, reason.empty() ? std::string("Cannot read the preview back") : reason);
                return;
            }
        }
        if (elapsed > kVolumePreviewTimeoutSeconds) {
            Fail(job, "The preview could not be solved in time");
            return;
        }
        asset::VolumePreviewOptions options;
        options.view = asset::VolumePreviewView::Color;
        options.background = asset::VolumePreviewBackground::Dark;
        baker.RecordPreview(*ctx.renderer, *ctx.resources, job.volumeSettings, job.previewRequest.time, options);
        job.previewRecorded = true;
        job.status.progress = baker.PreviewPending() ? 0.5f : 0.9f;
    }

    void StartFlatJob(Job& job)
    {
        // StartFlatJob: メインスレッドの Tick から呼ばれ、Queued の 2D ジョブのワーカースレッドを起動する。
        // ワーカーへ渡すものは、値コピーしたレシピと shared_ptr の atomic だけ。ジョブ本体 (Job&) は渡さない。
        // Job は Retire で破棄されうるが、shared_ptr で渡した progress/timing/cancel は、ワーカーが終わるまで生き残る。
        job.started = std::chrono::steady_clock::now();
        job.lastTimingTick = job.started;
        job.status.state = FluidJobState::Running;
        // ワーカーへ渡す値をここでコピー・共有ポインターにまとめる。ラムダがスレッド側で使うのはこれらだけで、Job のメンバーを直接参照しない。
        const fluid::FluidRecipe recipe = job.recipe;
        std::shared_ptr<std::atomic<float>> progress = job.progress;
        std::shared_ptr<asset::FluidBakeTiming> timing = job.timing;
        std::shared_ptr<std::atomic<bool>> cancel = job.cancel;
        if (job.status.kind == FluidJobKind::Bake) {
            if (!PrepareStage(job)) {
                return;
            }
            const std::filesystem::path base = job.stageDirectory / job.outputStem;
            const std::string basePath = util::path_util::ToUtf8(base);
            job.status.message = job.effectLayers.empty() ? "Baking"
                : "Material " + std::to_string(job.effectIndex + 1) + "/" + std::to_string(job.effectLayers.size())
                  + ": " + job.effectLayers[job.effectIndex].name;
            // std::launch::async で、必ず別スレッドで即座に実行を始める (指定しないと遅延実行になりうる)。
            // 戻り値は future に入る。ワーカーが書き込む仮出力フォルダーは、公開 (PublishStage) までメインが触らないので競合しない。
            job.flatBake = std::async(std::launch::async, [recipe, basePath, progress, timing, cancel]() {
                return asset::BakeFluid(recipe, basePath, progress.get(), timing.get(), cancel.get());
            });
            return;
        }
        const FluidPreviewRequest request = job.previewRequest;
        const std::filesystem::path png = util::path_util::FromUtf8(job.status.previewPngPath);
        job.status.message = "Solving the preview";
        // プレビューも同じく別スレッドで解く。PNG の出力先は焼きと別のパスなので、焼きとは書き込み先が重ならない。
        job.flatPreview = std::async(std::launch::async, [recipe, request, png, progress, cancel]() {
            return RunFlatPreview(recipe, request, png, *progress, *cancel);
        });
    }

    /// @brief 読み込み前の検証。成功したら outAbs / outRecipe を埋める。
    [[nodiscard]] bool ResolveFluid(const EditorContext& ctx, const std::string& path, std::string& outAbs,
                                    fluid::FluidRecipe& outRecipe, FluidJobError& outError) const
    {
        std::string abs = path.empty() ? std::string{} : asset::AssetManager::ResolveAssetPath(path);
        if ((abs.empty() || !util::file_io::Exists(abs)) && !path.empty()) {
            if (util::file_io::Exists(path)) {
                abs = path;
            } else if (!ctx.projectRoot.empty()) {
                abs = ToProjectAssetDiskPath(ctx.projectRoot, path);
            }
        }
        if (abs.empty() || !util::file_io::Exists(abs)) {
            outError = { "FLUID_NOT_FOUND", ".fluid not found: " + path };
            return false;
        }
        std::string loadError;
        if (!asset::LoadFluidRecipe(abs, outRecipe, &loadError)) {
            outError = { "FLUID_READ_FAILED", "Cannot load the .fluid: " + abs
                             + (loadError.empty() ? std::string{} : " (" + loadError + ")") };
            return false;
        }
        if (KeyBusy(PathKey(abs))) {
            outError = { "FLUID_BUSY", "This .fluid is being baked or is queued to bake: " + abs };
            return false;
        }
        outAbs = util::path_util::NormalizePathSeparators(abs);
        return true;
    }
};

FluidBakeService::FluidBakeService()
    : m_impl(std::make_unique<Impl>())
{
}

FluidBakeService::~FluidBakeService()
{
    // ~FluidBakeService: メインスレッドで呼ばれる。Shutdown を呼ばずに破棄されても止まらないようにする。
    // 何もしないと、active の Job や orphans が持つ std::async の future が破棄されるとき、ワーカーの終了を待つ。cancel が立っていない焼きは最後まで走るので、デストラクターが焼きの終わりまで (数十秒以上) 返らない。
    // そこで、先に全ワーカーへ cancel を立て (relaxed: 気づけばよい合図で、他のデータの順序に依存しない)、その後で全ワーカーの終了を待つ。cancel を立ててから待つので、ワーカーは次の確認で速やかに止まる。
    if (m_impl == nullptr) {
        return;
    }
    Impl& impl = *m_impl;
    for (const auto& job : impl.active) {
        job->cancel->store(true, std::memory_order_relaxed);
    }
    for (const auto& job : impl.active) {
        if (job->flatBake.valid()) {
            job->flatBake.wait();
        }
        if (job->flatPreview.valid()) {
            job->flatPreview.wait();
        }
    }
    for (Impl::Orphan& orphan : impl.orphans) {
        if (orphan.bake.valid()) {
            orphan.bake.wait();
        }
        if (orphan.preview.valid()) {
            orphan.preview.wait();
        }
    }
}

std::uint32_t FluidBakeService::EnqueueBake(const EditorContext& ctx, const FluidBakeRequest& request,
                                             FluidJobError& outError)
{
    std::string abs;
    fluid::FluidRecipe recipe;
    if (!m_impl->ResolveFluid(ctx, request.fluidPath, abs, recipe, outError)) {
        return 0;
    }
    if (request.draft && request.recipeOverride) {
        recipe = *request.recipeOverride;
    }
    const bool volume = recipe.bake.mode == fluid::FluidBakeMode::Volume3D;
    if (volume && (ctx.renderer == nullptr || ctx.resources == nullptr)) {
        outError = { "NO_RENDERER", "3D baking requires a renderer" };
        return 0;
    }
    // 3D は Baker がパスから .fluid を読み直すので、メモリ上の seed 差し替えは効かない。
    // 黙って «指定と違う seed» で焼くより、できないと言う。
    if (volume && request.seed != 0) {
        outError = { "BAD_ARG", "3D baking does not support seed overrides (change the seed in the .fluid)" };
        return 0;
    }
    auto job = std::make_unique<Impl::Job>();
    job->key = PathKey(abs);
    job->fluidAbs = abs;
    job->projectRoot = ctx.projectRoot;
    job->recipe = recipe;
    if (request.seed != 0) {
        job->recipe.seed = request.seed;
    }
    if (request.draft) {
        if (ctx.projectRoot.empty()) {
            outError = { "BAD_PATH", "A temporary Bake requires a project" };
            return 0;
        }
        ApplyFluidDraftQuality(job->recipe);
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::size_t sourceHash = std::hash<std::string>{}(job->key);
        const std::filesystem::path draft = util::path_util::FromUtf8(ctx.projectRoot)
            / "Library" / "FluidDraft" / util::path_util::FromUtf8(
                StemOf(abs) + "_" + std::to_string(sourceHash) + "_" + std::to_string(stamp) + ".fluid");
        const std::string draftPath = util::path_util::ToUtf8(draft);
        std::error_code directoryError;
        std::filesystem::create_directories(draft.parent_path(), directoryError);
        if (directoryError || !asset::SaveFluidRecipe(draftPath, job->recipe)) {
            outError = { "WRITE_FAILED", "Cannot write the temporary Bake recipe: " + draftPath };
            return 0;
        }
        job->fluidAbs = draftPath;
        job->status.draftFluidPath = draftPath;
        job->status.draft = true;
    }
    job->volume = volume;
    job->bakeRequest = request;
    job->status.fluidPath = abs;
    job->status.seed = job->recipe.seed;
    if (volume) {
        job->volumeSettings = asset::MakeVolumeBakeSettings(job->recipe, job->fluidAbs);
    }
    const asset::FluidBakeBudget budget = volume
        ? asset::EstimateVolumeBakeBudget(job->volumeSettings)
        : asset::EstimateFluidBakeBudget(job->recipe);
    std::string budgetError;
    if (!asset::ValidateFluidBakeBudget(budget,
             util::path_util::FromUtf8(job->fluidAbs).parent_path(), budgetError)) {
        outError = { "FLUID_BUDGET", budgetError };
        return 0;
    }
    return m_impl->Add(std::move(job), FluidJobKind::Bake).status.id;
}

std::uint32_t FluidBakeService::EnqueueEffectTemplate(const EditorContext& ctx, FluidEffectTemplate preset,
    const std::string& directory, FluidJobError& outError)
{
    auto layers = MakeFluidEffectLayers(preset);
    if (layers.empty() || ctx.projectRoot.empty() || directory.empty()) {
        outError = { "BAD_ARG", "Specify a template and a destination" };
        return 0;
    }
    std::error_code error;
    const auto assets = std::filesystem::weakly_canonical(
        asset::ProjectAssetsDirPath(util::path_util::FromUtf8(ctx.projectRoot)), error);
    if (error) {
        outError = { "BAD_PATH", "Cannot resolve the Assets location" };
        return 0;
    }
    auto folder = util::path_util::FromUtf8(directory);
    if (!folder.is_absolute()) {
        folder = util::path_util::FromUtf8(ctx.projectRoot) / folder;
    }
    folder = std::filesystem::weakly_canonical(folder, error);
    if (error || !util::path_util::IsChildPathText(util::path_util::ToUtf8(folder),
                                                   util::path_util::ToUtf8(assets))) {
        outError = { "BAD_PATH", "The destination must be inside the project's Assets" };
        return 0;
    }
    if (std::filesystem::exists(folder, error) || error) {
        outError = { "ALREADY_EXISTS", "Existing folders are not modified. Specify a new folder name" };
        return 0;
    }
    if (!std::filesystem::create_directories(folder, error) || error) {
        outError = { "WRITE_FAILED", "Cannot create the destination folder" };
        return 0;
    }
    auto job = std::make_unique<Impl::Job>();
    job->effectLayers = std::move(layers);
    job->projectRoot = ctx.projectRoot;
    job->effectVfxPath = util::path_util::ToUtf8(folder / (folder.filename().wstring() + L".vfx"));
    job->key = PathKey(job->effectVfxPath);
    for (const auto& layer : job->effectLayers) {
        const auto file = folder / util::path_util::FromUtf8(layer.name + ".fluid");
        const std::string path = util::path_util::ToUtf8(file);
        if (!asset::SaveFluidRecipe(path, layer.recipe)) {
            outError = { "WRITE_FAILED", "Cannot write the material recipe: " + path + " (materials already created are kept)" };
            return 0;
        }
        (void)asset::AssetDatabase::GuidFromPath(path);
        job->effectFiles.push_back(path);
        job->status.outputs.push_back(path);
    }
    job->fluidAbs = job->effectFiles.front();
    job->status.fluidPath = job->fluidAbs;
    job->recipe = job->effectLayers.front().recipe;
    job->bakeRequest.fluidPath = job->fluidAbs;
    const auto id = m_impl->Add(std::move(job), FluidJobKind::Bake).status.id;
    outError = {};
    return id;
}

std::uint32_t FluidBakeService::EnqueuePreview(const EditorContext& ctx, const FluidPreviewRequest& request,
                                               FluidJobError& outError)
{
    std::string abs;
    fluid::FluidRecipe recipe;
    if (!m_impl->ResolveFluid(ctx, request.fluidPath, abs, recipe, outError)) {
        return 0;
    }
    const bool volume = recipe.bake.mode == fluid::FluidBakeMode::Volume3D;
    if (volume && (ctx.renderer == nullptr || ctx.resources == nullptr)) {
        outError = { "NO_RENDERER", "3D preview requires a renderer" };
        return 0;
    }
    if (volume && (request.contactSheet || request.variants > 1)) {
        outError = { "BAD_ARG",
                     "3D (bake.mode = 3d) preview does not support contact sheets or variants" };
        return 0;
    }
    if (volume && request.seed != 0) {
        outError = { "BAD_ARG", "3D preview does not support seed overrides (change the seed in the .fluid)" };
        return 0;
    }
    auto job = std::make_unique<Impl::Job>();
    job->key = PathKey(abs);
    job->fluidAbs = abs;
    job->projectRoot = ctx.projectRoot;
    job->recipe = recipe;
    if (request.seed != 0) {
        job->recipe.seed = request.seed;
    }
    job->volume = volume;
    job->previewRequest = request;
    job->previewRequest.size = std::clamp(request.size, 32, 2048);
    // 見るコマはここで決めてしまう。2D も 3D も «焼きの第 n コマ» を指す 1 つの番号で話す。
    const fluid::FluidStepPlan plan = fluid::MakeFluidStepPlan(job->recipe);
    job->previewRequest.frame = request.frame >= 0 ? std::clamp(request.frame, 0, plan.frameCount - 1)
                                                   : plan.FrameOfTime(request.time);
    job->previewRequest.time = plan.TimeOfFrame(job->previewRequest.frame);
    job->status.fluidPath = abs;
    job->status.previewFrame = job->previewRequest.frame;
    job->status.seed = job->recipe.seed;
    if (volume) {
        job->volumeSettings = asset::MakeVolumeBakeSettings(job->recipe, abs);
        job->volumeSettings.tileSize = std::clamp(job->previewRequest.size, 32, 1024);
    }
    Impl::Job& added = m_impl->Add(std::move(job), FluidJobKind::Preview);
    const std::string root = ctx.projectRoot.empty() ? std::string(".") : ctx.projectRoot;
    const std::filesystem::path png = util::path_util::FromUtf8(root) / "Library" / "FluidPreview"
        / util::path_util::FromUtf8(StemOf(abs) + "_" + std::to_string(added.status.id) + ".png");
    added.status.previewPngPath = util::path_util::NormalizePathSeparators(util::path_util::ToUtf8(png));
    return added.status.id;
}

std::uint32_t FluidBakeService::EnqueueVolumeBake(const EditorContext& ctx,
                                                  const asset::VolumeFlipbookBakeSettings& settings,
                                                  FluidJobError& outError)
{
    if (ctx.renderer == nullptr || ctx.resources == nullptr) {
        outError = { "NO_RENDERER", "3D baking requires a renderer" };
        return 0;
    }
    auto job = std::make_unique<Impl::Job>();
    job->volume = true;
    job->projectRoot = ctx.projectRoot;
    job->volumeSettings = settings;
    return m_impl->Add(std::move(job), FluidJobKind::Bake).status.id;
}

bool FluidBakeService::Cancel(std::uint32_t id)
{
    // Cancel: メインスレッドから呼ばれ、ジョブを中断する。ワーカーは強制停止せず、cancel を立てて「気づいたら止まる」ようにお願いする。
    // 取り残しが無い理由: 走っているワーカーの future は orphans へ move して Tick/Shutdown が完了を見届け、その後で仮出力を消す。
    Impl& impl = *m_impl;
    const auto it = std::find_if(impl.active.begin(), impl.active.end(),
                                 [id](const std::unique_ptr<Impl::Job>& job) { return job->status.id == id; });
    if (it == impl.active.end()) {
        return false;
    }
    Impl::Job& job = **it;
    // ワーカーへ中断を依頼する。relaxed でよいのは、ワーカーが次の確認で気づけば十分で、他のデータの順序に依存しないため。
    job.cancel->store(true, std::memory_order_relaxed);
    if (job.status.state != FluidJobState::Queued) {
        if (impl.volumeJob == &job && job.status.kind == FluidJobKind::Bake) {
            const bool encoding = impl.baker.State() == asset::VolumeFlipbookBakeState::Encoding
                || impl.baker.State() == asset::VolumeFlipbookBakeState::Cancelling;
            impl.baker.Cancel();
            if (encoding) {
                job.status.state = FluidJobState::Encoding;
                job.status.message = "Waiting for the export to stop";
                return true;
            }
            RemoveFluidBakeStage(std::move(job.stageDirectory));
        }
        if (job.flatBake.valid() || job.flatPreview.valid()) {
            // future を Job から orphans へ移す。Job は直後に Retire で破棄されるが、future を残さないと、破棄時の待ち (ワーカーの終了待ち) がメインを止めてしまう。
            // move した後は、future はメインの orphans だけが持つ。
            // 進行中の WIC 書き込みだけは中断できない。終われば仮出力を破棄する。
            impl.orphans.push_back({ job.effectLayers.empty() ? job.key : PathKey(job.fluidAbs),
                                     std::move(job.stageDirectory),
                                     std::move(job.flatBake), std::move(job.flatPreview) });
        }
    }
    job.status.state = FluidJobState::Cancelled;
    job.status.message = "Canceled";
    impl.Retire(job, {});
    return true;
}

const FluidJobStatus* FluidBakeService::Find(std::uint32_t id) const
{
    for (const auto& job : m_impl->active)
        if (job->status.id == id) {
            return &job->status;
        }
    const Impl::Finished* record = m_impl->FindFinished(id);
    return record != nullptr ? &record->status : nullptr;
}

bool FluidBakeService::IsBusy(const std::string& fluidPath) const
{
    if (fluidPath.empty()) {
        return false;
    }
    std::string abs = asset::AssetManager::ResolveAssetPath(fluidPath);
    if (abs.empty() || !util::file_io::Exists(abs)) {
        abs = fluidPath;
    }
    return m_impl->KeyBusy(PathKey(abs));
}

void FluidBakeService::Tick(EditorContext& ctx)
{
    // Tick: メインスレッドで毎フレーム呼ばれ、実行中のジョブの進行を UI の状態へ写し、完了したジョブの後始末をする。
    // ワーカー (2D) とは atomic の値と future でだけやり取りし、待たない (wait_for(0) で調べるだけ)。
    Impl& impl = *m_impl;
    // 門を閉じた本人 (Fluid Editor) が居なくなったら開け直す。閉じたまま残ると、次にプレビューを
    // 見る誰かが «前のソルバーのまま» 動かなくなる。
    if (!impl.previewSwitchAsked && !impl.previewSwitchAllowed) {
        impl.previewSwitchAllowed = true;
        impl.baker.AllowPreviewSwitch(true);
    }
    impl.previewSwitchAsked = false;

    // キャンセル後に残っているワーカーのうち、終わったものを回収する。
    // まだ走っている間はワーカーが仮出力に書き込み中なので、フォルダーを消さずに次のフレームへ持ち越す。
    std::erase_if(impl.orphans, [](Impl::Orphan& orphan) {
        const auto ready = [](auto& future) {
            // wait_for(0 秒) は待たずに状態だけを返す。valid でない future (そもそも起動していない) は終了済みとみなす。
            return !future.valid() || future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        };
        if (!ready(orphan.bake) || !ready(orphan.preview)) {
            return false;
        }
        RemoveFluidBakeStage(std::move(orphan.stageDirectory));
        return true;
    });
    if (!impl.reloadQueue.empty()) {
        asset::AssetManager::ReloadPath(impl.reloadQueue.front());
        impl.reloadQueue.pop_front();
    }

    // Retire が active を縮めるので、id を控えてから 1 件ずつ引き直す。
    std::vector<std::uint32_t> ids;
    ids.reserve(impl.active.size());
    for (const auto& job : impl.active) {
        ids.push_back(job->status.id);
    }
    for (const std::uint32_t id : ids) {
        const auto it = std::find_if(impl.active.begin(), impl.active.end(),
                                     [id](const std::unique_ptr<Impl::Job>& job) { return job->status.id == id; });
        if (it == impl.active.end()) {
            continue;
        }
        Impl::Job& job = **it;
        if (job.volume) {
            continue;
        }
        if (job.status.state == FluidJobState::Queued) {
            impl.StartFlatJob(job);
            continue;
        }
        // ワーカーが書いた atomic を読んで、UI が見るステータスへ写す。以下の load は全て relaxed (ずれても次フレームで追いつく表示値のため)。
        job.status.progress = job.progress->load(std::memory_order_relaxed);
        if (job.status.kind == FluidJobKind::Bake) {
            job.status.simulationSeconds = job.timing->simulationSeconds.load(std::memory_order_relaxed);
            job.status.renderSeconds = job.timing->renderSeconds.load(std::memory_order_relaxed);
            job.status.slowestSimulationFrameSeconds = job.timing->slowestSimulationFrameSeconds.load(std::memory_order_relaxed);
            job.status.slowestSimulationFrame = job.timing->slowestSimulationFrame.load(std::memory_order_relaxed);
            job.status.slowestRenderFrameSeconds = job.timing->slowestRenderFrameSeconds.load(std::memory_order_relaxed);
            job.status.slowestRenderFrame = job.timing->slowestRenderFrame.load(std::memory_order_relaxed);
            job.status.stage = job.timing->stage.load(std::memory_order_relaxed);
            job.status.elapsedSeconds = std::chrono::duration<float>(
                std::chrono::steady_clock::now() - job.started).count();
            job.status.outputSeconds = job.status.stage == 2
                ? (std::max)(0.0f, job.status.elapsedSeconds - job.status.simulationSeconds - job.status.renderSeconds)
                : 0.0f;
            job.status.remainingSeconds = job.status.progress > 0.02f && job.status.progress < 0.95f
                ? job.status.elapsedSeconds * (1.0f - job.status.progress) / job.status.progress : -1.0f;
        }
        if (!job.effectLayers.empty())
            job.status.progress = (static_cast<float>(job.effectIndex) + job.status.progress)
                / static_cast<float>(job.effectLayers.size());
        if (job.flatBake.valid()
            // ワーカーが終わっていれば結果を受け取る。get() が呼べる (= 待たずに返る) ことは wait_for で確かめ済みなので、UI スレッドは止まらない。
            && job.flatBake.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            impl.FinishFlatBake(job, ctx);
        } else if (job.flatPreview.valid()
                   && job.flatPreview.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const PreviewOutcome outcome = job.flatPreview.get();
            job.status.message = outcome.message;
            job.status.fingerprint = outcome.fingerprint;
            job.status.previewFrame = outcome.frame;
            job.status.seed = outcome.seed;
            job.status.solverUsed = "cpu";
            if (!outcome.success) {
                job.status.state = FluidJobState::Failed;
            } else {
                job.status.state = FluidJobState::Done;
                job.status.progress = 1.0f;
            }
            impl.Retire(job, {});
        }
    }

    if (ctx.renderer == nullptr || ctx.resources == nullptr) {
        return;
    }
    if (impl.volumeJob == nullptr && !impl.baker.IsBusy()) {
        for (const auto& job : impl.active) {
            if (!job->volume || job->status.state != FluidJobState::Queued) {
                continue;
            }
            impl.StartVolumeJob(*job, ctx);
            // Begin に失敗したジョブは Retire 済みで、active のイテレーターは無効になっている。
            break;
        }
    }
    if (impl.volumeJob == nullptr) {
        return;
    }
    Impl::Job& job = *impl.volumeJob;
    if (job.status.kind == FluidJobKind::Bake) {
        impl.TickVolumeBake(job, ctx);
    } else {
        impl.TickVolumePreview(job, ctx);
    }
}

void FluidBakeService::Shutdown(EditorContext& ctx)
{
    // Shutdown: メインスレッドでエディター終了時に呼ばれ、全ジョブを中断し、ワーカーの終了を見届ける。
    // 取り残しが無い理由: Cancel で全ジョブのワーカーを orphans に集め、下の wait() で全員の完了を待ってから仮出力を消すため。
    Impl& impl = *m_impl;
    std::vector<std::uint32_t> ids;
    for (const auto& job : impl.active) {
        ids.push_back(job->status.id);
    }
    for (const std::uint32_t id : ids) {
        // ids を控えてから 1 件ずつ Cancel する (Cancel が active を縮めるので、active を回しながらは呼べない)。
        (void)Cancel(id);
    }
    renderer::ResourceManager* resources = ctx.resources != nullptr ? ctx.resources : impl.bakerResources;
    if (resources != nullptr) {
        impl.baker.Release(*resources);
    } else {
        impl.baker.Cancel();
    }
    impl.bakerResources = nullptr;
    // Encoding 中の Cancel は Tick で確定するため、終了時だけ worker の停止後に仮出力を掃除する。
    for (const auto& job : impl.active)
        if (!job->stageDirectory.empty()) {
            RemoveFluidBakeStage(job->stageDirectory);
        }
    // wait() は、ワーカーが終わるまでメインスレッドを眠らせる。cancel を立ててあるのでワーカーは速やかに止まる。ただし PNG 書き出し中だけは書き終わるまで待つ。
    // 中断直後に残る 2D の WIC 書き込みはここで待つ (future の破棄が完了を待つ)。
    for (Impl::Orphan& orphan : impl.orphans) {
        if (orphan.bake.valid()) {
            orphan.bake.wait();
        }
        if (orphan.preview.valid()) {
            orphan.preview.wait();
        }
        RemoveFluidBakeStage(std::move(orphan.stageDirectory));
    }
    impl.orphans.clear();
    // 仮出力の削除スレッドも、終了前に全て待つ (RemoveFluidBakeStage は待たずに戻るため)。
    StageRemover().JoinAll();
}

const asset::FluidBakeResult* FluidBakeService::FindFlatResult(std::uint32_t id) const
{
    const Impl::Finished* record = m_impl->FindFinished(id);
    return record != nullptr && record->hasFlat ? &record->flat : nullptr;
}

const asset::VolumeFlipbookBakeResult* FluidBakeService::FindVolumeResult(std::uint32_t id) const
{
    const Impl::Finished* record = m_impl->FindFinished(id);
    return record != nullptr && record->hasVolume ? &record->volume : nullptr;
}

const asset::VolumeFlipbookBakeSettings* FluidBakeService::FindVolumeSettings(std::uint32_t id) const
{
    const Impl::Finished* record = m_impl->FindFinished(id);
    return record != nullptr && record->hasVolume ? &record->volumeSettings : nullptr;
}

bool FluidBakeService::TakeBakedVolumeFlipbook(std::uint32_t id, asset::BakedVolumeFlipbook& out)
{
    if (id == 0 || id != m_impl->bakerResultJob) {
        return false;
    }
    return m_impl->baker.TakeBakedFlipbook(out);
}

bool FluidBakeService::RecordVolumePreview(EditorContext& ctx, const asset::VolumeFlipbookBakeSettings& settings,
                                           float time, const asset::VolumePreviewOptions& options)
{
    return RecordVolumePreview(ctx, settings, time, options, nullptr, 0);
}

bool FluidBakeService::RecordVolumePreview(EditorContext& ctx, const asset::VolumeFlipbookBakeSettings& settings,
                                           float time, const asset::VolumePreviewOptions& options,
                                           const fluid::FluidRecipe* recipe, std::uint64_t recipeRevision)
{
    if (!IsVolumeBakerFree() || ctx.renderer == nullptr || ctx.resources == nullptr) {
        return false;
    }
    m_impl->bakerResources = ctx.resources;
    asset::VolumePreviewOptions withRecipe = options;
    withRecipe.recipe = recipe;
    withRecipe.recipeRevision = recipeRevision;
    m_impl->baker.RecordPreview(*ctx.renderer, *ctx.resources, settings, time, withRecipe);
    return true;
}

bool FluidBakeService::IsVolumeBakerFree() const
{
    return m_impl->volumeJob == nullptr && !m_impl->baker.IsBusy();
}

void FluidBakeService::AllowVolumePreviewSwitch(bool allow)
{
    Impl& impl = *m_impl;
    impl.previewSwitchAsked = true;
    // 焼きが握っている間の切り替えはその焼きのもの。プレビューの都合で止めない。
    if (!IsVolumeBakerFree()) {
        return;
    }
    impl.previewSwitchAllowed = allow;
    impl.baker.AllowPreviewSwitch(allow);
}

bool FluidBakeService::VolumePreviewSwitchPending() const
{
    return IsVolumeBakerFree() && m_impl->baker.HasPendingPreviewSwitch();
}

bool FluidBakeService::VolumePreviewStale() const
{
    return IsVolumeBakerFree() && m_impl->baker.IsPreviewStale();
}

const std::string& FluidBakeService::VolumePreviewNote() const
{
    return m_impl->baker.PreviewNote();
}

bool FluidBakeService::VolumePreviewNoteIsFailure() const
{
    return m_impl->baker.PreviewNoteIsFailure();
}

const asset::VolumeFlipbookBaker& FluidBakeService::VolumeBaker() const
{
    return m_impl->baker;
}

} // namespace fbzz::editor
