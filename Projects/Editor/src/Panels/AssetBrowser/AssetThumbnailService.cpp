/// @file    AssetThumbnailService.cpp
/// @brief   Asset Browser のサムネイルの生成・キャッシュ・GPU 資源の寿命。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Panels/AssetBrowser/AssetThumbnailService.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewPaths.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/Preview/FontPreview.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <system_error>
#include <vector>

namespace fbzz::editor {

namespace assetthumbnail {

std::filesystem::file_time_type ReadLastWriteTime(const std::string& path)
{
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(util::path_util::FromUtf8(path), ec);
    return ec ? std::filesystem::file_time_type{} : time;
}

std::string ToTextureLoadPath(const std::string& path, const std::string& projectRoot)
{
    const std::string normalized = util::path_util::NormalizePathSeparators(path);
    const std::string normalizedRoot = util::path_util::NormalizePathSeparators(projectRoot);

    // .mat 内のテクスチャ参照は Assets/ 相対で保存されるため、
    // ResourceManager が読める実ファイルパスに変換してからサムネイルを読み込む。
    if (normalized.starts_with("Assets/") && !normalizedRoot.empty()) {
        return normalizedRoot + "/" + normalized;
    }
    return normalized;
}

} // namespace assetthumbnail

namespace {

/// @brief プレビュー 1 件が持つ GPU 資源 (レンダーターゲット・マテリアルの GPU データ・自前のテクスチャ) を返す。
/// @param[in,out] preview   解放する対象。種別ごとに持つ資源が違うので、メンバーの有無で解放物を決める。
/// @param[in]     resources 返却先の ResourceManager。
/// @note .ico のようにサービスが自前で作ったテクスチャ (ownsTexture) は実体ごと解放する。他は ResourceManager のキャッシュを共有する。
template<typename Preview>
void ReleasePreviewGpu(Preview& preview, renderer::ResourceManager& resources)
{
    if constexpr (requires { preview.thumbnailRT; }) {
        if (preview.thumbnailRT.IsValid()) {
            resources.Release(preview.thumbnailRT);
        }
        if constexpr (requires { preview.gpu; }) {
            matpreview::ResetGpuData(preview.gpu, &resources);
        }
        if constexpr (requires { preview.slotMaterials; }) {
            for (auto& slot : preview.slotMaterials) {
                matpreview::ResetGpuData(slot.gpu, &resources);
            }
        }
    } else if constexpr (requires { preview.mat.thumbnailRT; }) {
        if (preview.mat.thumbnailRT.IsValid()) {
            resources.Release(preview.mat.thumbnailRT);
        }
        matpreview::ResetGpuData(preview.mat.gpu, &resources);
    }
    if constexpr (requires { preview.ownsTexture; }) {
        if (preview.ownsTexture && preview.handle.IsValid()) {
            resources.Release(preview.handle);
        }
    }
}

/// @brief 辞書のうち、フォルダー配下にないキーのプレビューを解放して取り除く。
/// @param[in,out] cache         キーがアセットパスの辞書。
/// @param[in]     normalizedFolder 区切りを / にそろえた表示フォルダー。
/// @param[in]     resources     解放先。null なら GPU 資源は解放せず取り除くだけ。
template<typename Cache>
void EvictOutsideFolder(Cache& cache, const std::string& normalizedFolder, renderer::ResourceManager* resources)
{
    std::vector<std::string> staleKeys;
    staleKeys.reserve(cache.size());
    for (const auto& [key, preview] : cache) {
        const bool inFolder = util::path_util::IsChildPathText(
            util::path_util::NormalizePathSeparators(key), normalizedFolder);
        if (!inFolder) {
            staleKeys.push_back(key);
        }
    }
    for (const std::string& key : staleKeys) {
        const auto it = cache.find(key);
        if (it == cache.end()) {
            continue;
        }
        if (resources) {
            ReleasePreviewGpu(it->second, *resources);
        }
        cache.erase(it);
    }
}

/// @brief 失敗の記録と再試行回数を消し、次の描画で改めて生成を試させる。
template<typename Cache>
void ForgetFailures(Cache& cache)
{
    for (auto& item : cache) {
        auto& preview = item.second;
        if constexpr (requires { preview.failed; preview.retry; }) {
            preview.failed = false;
            preview.retry = {};
            if constexpr (requires { preview.unsupported; }) {
                preview.unsupported = false;
            }
        }
    }
}

} // namespace

AssetThumbnailService::~AssetThumbnailService()
{
    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みのプレビューに触れないようにする。
    m_resourceBinding.Unbind();
}

void AssetThumbnailService::CreateResources(renderer::ResourceManager&)
{
    // サムネイルと種別アイコンは表示のたびに作る。リセット後も Update と各描画が作り直す。
}

void AssetThumbnailService::ReleaseResources(renderer::ResourceManager& resources)
{
    // 返却先は引数の Manager。呼び出し中だけ m_resources をそれに向ける。
    renderer::ResourceManager* const previous = m_resources;
    m_resources = &resources;
    ClearAll();
    ReleaseTypeIcons();
    m_resources = previous;
}

void AssetThumbnailService::ReleaseTypeIcons()
{
    if (m_resources) {
        for (auto handle : m_typeIcons) {
            if (handle.IsValid()) {
                m_resources->Release(handle);
            }
        }
    }
    m_typeIcons = {};
    m_typeIconAttempted = {};
}

void AssetThumbnailService::Shutdown()
{
    m_resourceBinding.Unbind();
    ClearAll();
    ReleaseTypeIcons();
    m_gui = nullptr;
    m_resources = nullptr;
}

void AssetThumbnailService::Update(EditorContext& ctx)
{
    // Update: メインスレッド (描画スレッド) で毎フレーム呼ばれる。GPU 資源の結び付きを整え、バックグラウンドのデコード結果を受け取り、次のデコードを始める。
    // 別スレッドで走るのは画像ファイルの CPU デコード (assetthumbnail::Decode など) だけ。GPU テクスチャの作成・キャッシュ (m_caches) の更新は、全てこの関数から呼ばれるメインスレッドで行う。
    // スレッドをまたぐのは m_decodeFuture の戻り値 (デコード済みの画素) だけで、ロックは要らない。
    if (!ctx.resources) {
        return;
    }
    if (!m_resourceBinding.IsBoundTo(ctx.resources->GetInstanceId())) {
        // 前の Manager がまだ生きていれば、外す時に ReleaseResources がプレビューを返す。
        m_resourceBinding.Unbind();
        // 前の Manager が既に無い場合に残る古いハンドルは、返さずに捨てる (同じ番号の新しい資源を消さないため)。
        m_resources = nullptr;
        ClearAll();
        m_typeIcons = {};
        m_typeIconAttempted = {};
        m_resourceBinding.Bind(*ctx.resources, *this);
    }
    m_resources = ctx.resources;
    m_gui = ctx.imguiRenderer;
    if (m_typeIconRoot != ctx.engineRoot) {
        ReleaseTypeIcons();
        m_typeIconRoot = ctx.engineRoot;
    }

    // future の状態を wait_for(0 秒) で調べる。これは待たずに「終わっているか」だけを返すので、画面は止まらない。
    // 終わっていなければ今フレームは何もせず戻る。終わっていれば get() が待たずに戻るので、ここで結果を受け取る (誰が待つ・起こすという待ち合わせは無く、メインが毎フレーム見に来るポーリング方式)。
    // デコード中の結果がまだ届いていなければ、次のデコードは始めない (同時に 1 件だけ)。
    if (m_decodeFuture.valid()) {
        if (m_decodeFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        ReceiveDecodedImage(ctx);
    }
    StartNextDecode(ctx);
}

void AssetThumbnailService::ReceiveDecodedImage(EditorContext& ctx)
{
    // ReceiveDecodedImage: メインスレッドで、完了したデコード結果を受け取り、GPU テクスチャにしてキャッシュへ反映する。
    // get() 以降、ワーカーが書いた画素 (image) はメインだけのものになる。ワーカーはもう終了しているので、触る他のスレッドは居ない。
    // std::async の future の get() は、結果が揃うまで待つ。呼ぶ前に wait_for で ready を確かめているので、ここでは待たない。
    // get() が成功した時点で future は無効 (valid() が false) になり、次のデコードを始められる。
    auto image = m_decodeFuture.get();
    const auto it = m_caches.textures.find(m_decodeJobPath);
    // ticket (要求番号) が同じときだけ反映する。デコード中にエントリーが消された・作り直された場合 (別の ticket)、ワーカーの結果は古い要求のものなので、捨てる。
    if (it != m_caches.textures.end() && it->second.ticket == m_decodeJobTicket) {
        auto& preview = it->second;
        const double now = ImGui::GetTime();
        preview.queued = false;
        // 変更・削除・移動・再インポートされたファイルの古いデコード結果は、決して公開しない。
        if (assetthumbnail::ReadLastWriteTime(m_decodeJobPath) != m_decodeJobWriteTime) {
            preview = {};
        } else if (image.state == assetthumbnail::State::READY) {
            preview.handle = ctx.resources->Textures().Create(image.rgba.data(), image.width, image.height);
            preview.ownsTexture = preview.handle.IsValid();
            preview.width = image.sourceWidth;
            preview.height = image.sourceHeight;
            if (preview.handle.IsValid()) {
                assetthumbnail::RecordPreviewSuccess(preview.failed, preview.retry);
            } else {
                assetthumbnail::RecordPreviewFailure(preview.failed, preview.retry, now);
            }
        } else if (image.state == assetthumbnail::State::UNSUPPORTED) {
            preview.unsupported = true;
        } else {
            assetthumbnail::RecordPreviewFailure(preview.failed, preview.retry, now);
        }
    }
    m_decodeJobPath.clear();
}

void AssetThumbnailService::StartNextDecode(EditorContext& ctx)
{
    // StartNextDecode: メインスレッドで、待ち行列の先頭から 1 件取り出して、デコードを別スレッドで始める。
    // ワーカーへ渡すのは diskPath (値コピー) だけ。m_caches・renderer・AssetDatabase など、メインのデータには触らせない (触るとデータ競合になる)。
    // 用語: データ競合とは、2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態で、C++ では未定義動作になる。
    // パネルごとに CPU デコードは 1 件だけ。ワーカーからは renderer も AssetDatabase も呼ばない。
    while (!m_caches.textureLoadQueue.empty()) {
        // 待ち行列から 1 件取り出す。キューに積んだ後でエントリーが消えたり、すでにテクスチャを持っていたり、要求が取り消されたりしていたら、デコードせず次の候補へ進む (下の continue)。
        const std::string path = std::move(m_caches.textureLoadQueue.front());
        m_caches.textureLoadQueue.pop_front();
        auto it = m_caches.textures.find(path);
        if (it == m_caches.textures.end() || it->second.handle.IsValid() || !it->second.queued) {
            continue;
        }
        // ジョブの情報 (対象パス・要求番号・開始時の更新時刻) は、メイン側のメンバーに控える。ワーカーは読まない。結果を受け取ったとき、古い結果を見分けるために使う。
        m_decodeJobPath = path;
        m_decodeJobTicket = it->second.ticket;
        m_decodeJobWriteTime = assetthumbnail::ReadLastWriteTime(path);
        const auto diskPath = util::path_util::FromUtf8(assetthumbnail::ToTextureLoadPath(path, ctx.projectRoot));
        // std::launch::async を指定して、必ず別スレッドで即座に始める (指定しないと、get() まで実行されない遅延実行になりうる)。
        // スレッドの寿命: std::async が返す future は、破棄時にワーカーの終了を待つ。サービスの破棄で未完了のデコードが残っても、ワーカーが先に終わってから破棄が進むので、ラムダが解放済みのメモリを触ることは無い (ラムダは値だけを持つ)。
        m_decodeFuture = std::async(std::launch::async, [diskPath] {
            const std::string extension = util::StringUtils::ToLower(util::path_util::ToUtf8(diskPath.extension()));
            if (asset::ClassifyAssetExtension(extension) == asset::AssetKind::Font) {
                assetthumbnail::Image out;
                std::error_code error;
                const auto bytes = std::filesystem::file_size(diskPath, error);
                if (error || bytes < 12) {
                    return out;
                }
                if (bytes > assetthumbnail::MAX_FILE_BYTES) {
                    out.state = assetthumbnail::State::UNSUPPORTED;
                    return out;
                }
                FontPreviewImage font;
                // ワーカーから RasterizeFontPreview を呼んでよい理由: この関数は、ファイルを読み (util::file_io::ReadBinary)、ローカル変数の stbtt_fontinfo と画素配列だけで字形を描く。
                // ImGui・FreeType・フォントアトラスなど、メインスレッド専用のグローバルには触らない (ImGui を使うのは同じファイルの FontPreviewView::Draw だけで、そちらはメインスレッドで呼ばれる)。
                // stb_truetype は STBTT_STATIC で Editor 内に閉じており、関数内の static や共有キャッシュを持たないので、複数のワーカーが同時に呼んでも互いに干渉しない。
                // この前提 (ImGui などのグローバルに触らない) を崩す変更を RasterizeFontPreview へ足すときは、この呼び出しをメインスレッドへ移すこと。
                if (RasterizeFontPreview(util::path_util::ToUtf8(diskPath), false, font)) {
                    out.width = out.sourceWidth = font.width;
                    out.height = out.sourceHeight = font.height;
                    out.rgba = std::move(font.rgba);
                    out.state = assetthumbnail::State::READY;
                }
                return out;
            }
            return assetthumbnail::Decode(diskPath);
        });
        break;
    }
}

void AssetThumbnailService::Touch(const std::string& path)
{
    const std::optional<std::string> evicted = m_accessLog.Touch(path, assetthumbnail::MAX_CACHE_ENTRIES);
    if (evicted) {
        ResetSingle(*evicted);
    }
}

void AssetThumbnailService::Reset(const std::string& path)
{
    for (const std::string& key : m_accessLog.KeysAffectedBy(path)) {
        ResetSingle(key);
    }
    ResetSingle(path);

    // Prefab / InstanceSet / VFX / Terrain のプレビューは他のアセットの中身に依存するので、依存先の変更では全件を評価し直す。
    const auto resetAll = [this](const auto& cache) {
        std::vector<std::string> keys;
        keys.reserve(cache.size());
        for (const auto& item : cache) {
            keys.push_back(item.first);
        }
        for (const std::string& key : keys) {
            ResetSingle(key);
        }
    };
    resetAll(m_caches.prefabs);
    resetAll(m_caches.instanceSets);
    resetAll(m_caches.vfxs);
    resetAll(m_caches.terrains);
}

void AssetThumbnailService::ResetSingle(const std::string& path)
{
    ReleaseOwnedTexture(path);
    m_caches.textures.erase(path);
    m_accessLog.Erase(path);
    std::erase(m_caches.textureLoadQueue, path);
    m_caches.sprites.erase(path);

    const auto releaseAndErase = [&](auto& cache) {
        const auto it = cache.find(path);
        if (it == cache.end()) {
            return;
        }
        if (m_resources) {
            ReleasePreviewGpu(it->second, *m_resources);
        }
        cache.erase(it);
    };
    releaseAndErase(m_caches.materials);
    releaseAndErase(m_caches.meshes);
    releaseAndErase(m_caches.instanceSets);
    releaseAndErase(m_caches.prefabs);
    releaseAndErase(m_caches.vfxs);
    releaseAndErase(m_caches.curves);
    releaseAndErase(m_caches.terrains);
    releaseAndErase(m_caches.models);

    // 合成パス (path::mesh::N) で登録されたサブメッシュプレビューもクリアする。
    const std::string syntheticPrefix = path + "::mesh::";
    for (auto it = m_caches.models.begin(); it != m_caches.models.end();) {
        if (!it->first.starts_with(syntheticPrefix)) {
            ++it;
            continue;
        }
        if (m_resources) {
            ReleasePreviewGpu(it->second, *m_resources);
        }
        it = m_caches.models.erase(it);
    }
    m_caches.textureDescriptors.erase(path);
}

void AssetThumbnailService::ClearAll()
{
    const auto releaseAll = [this](auto& cache) {
        if (m_resources) {
            for (auto& item : cache) {
                ReleasePreviewGpu(item.second, *m_resources);
            }
        }
        cache.clear();
    };
    releaseAll(m_caches.materials);
    releaseAll(m_caches.meshes);
    releaseAll(m_caches.instanceSets);
    releaseAll(m_caches.prefabs);
    releaseAll(m_caches.terrains);
    releaseAll(m_caches.models);
    // 自前で作った実体 (.ico) だけは解放する。他は ResourceManager 側のキャッシュを共有する。
    releaseAll(m_caches.textures);
    m_caches.textureDescriptors.clear();
    m_caches.sprites.clear();
    m_caches.vfxs.clear();
    m_caches.curves.clear();
    m_caches.textureLoadQueue.clear();
    m_accessLog.Clear();
}

void AssetThumbnailService::PruneForFolder(const std::string& currentFolder)
{
    // フォルダー移動を繰り返すとキャッシュが無制限に増えるので、ディレクトリ更新のたびに表示中のフォルダー外を解放する。
    const std::string normalizedFolder = util::path_util::NormalizePathSeparators(currentFolder);
    renderer::ResourceManager* const resources = m_resources;
    EvictOutsideFolder(m_caches.textures, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.materials, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.meshes, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.instanceSets, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.prefabs, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.vfxs, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.curves, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.terrains, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.sprites, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.models, normalizedFolder, resources);
    EvictOutsideFolder(m_caches.textureDescriptors, normalizedFolder, resources);
    m_accessLog.EraseIf([&](const std::string& key) {
        return !util::path_util::IsChildPathText(util::path_util::NormalizePathSeparators(key), normalizedFolder);
    });

    // 失敗は「まだ書き込み途中」のことが多い。素材を一括で入れた直後はファイル監視が毎フレームここを呼ぶので、
    // 失敗の記録を消して再試行させる。
    ForgetFailures(m_caches.textures);
    ForgetFailures(m_caches.materials);
    ForgetFailures(m_caches.meshes);
    ForgetFailures(m_caches.models);
    ForgetFailures(m_caches.instanceSets);
    ForgetFailures(m_caches.prefabs);
    ForgetFailures(m_caches.textureDescriptors);

    // キューを空にしたら「積んである」印も落とす。印を残したまま待ち行列だけ捨てると、そのテクスチャは二度と積み直されず
    // サムネイルが永久に出ない (3 件/フレームの読み込みが追いつく前にここへ来ると、ほぼ全部がこの状態に落ちる)。
    m_caches.textureLoadQueue.clear();
    for (auto& entry : m_caches.textures) {
        if (!entry.second.handle.IsValid()) {
            entry.second.queued = false;
        }
    }
}

void AssetThumbnailService::ReleaseOwnedTexture(const std::string& path)
{
    const auto it = m_caches.textures.find(path);
    if (it == m_caches.textures.end()) {
        return;
    }
    if (m_resources && it->second.ownsTexture && it->second.handle.IsValid()) {
        m_resources->Release(it->second.handle);
    }
    it->second.handle = {};
    it->second.ownsTexture = false;
}

void AssetThumbnailService::QueueTextureLoad(assetthumbnail::TexturePreview& preview, const std::string& path)
{
    preview.queued = true;
    preview.ticket = ++m_ticket;
    m_caches.textureLoadQueue.push_back(path);
}

bool AssetThumbnailService::TryBeginColdWork(int frame)
{
    if (m_coldWorkFrame == frame) {
        return false;
    }
    m_coldWorkFrame = frame;
    return true;
}

void* AssetThumbnailService::TypeIconTextureId(assetthumbnail::Icon icon, float displaySize)
{
    if (icon == assetthumbnail::Icon::NONE || !m_resources || !m_gui) {
        return nullptr;
    }

    // 画面の拡大率を掛けた画素数に足りる最小の大きさの画像を選ぶ。
    const auto& sizes = assetthumbnail::ICON_SIZES;
    const float pixels = displaySize * std::max(1.0f, ImGui::GetIO().DisplayFramebufferScale.x);
    size_t scaleIndex = 0;
    while (scaleIndex + 1 < sizes.size() && sizes[scaleIndex] < pixels) {
        ++scaleIndex;
    }
    const size_t index = static_cast<size_t>(icon) * sizes.size() + scaleIndex;
    auto& handle = m_typeIcons[index];

    // 画像は 1 種類・1 大きさにつき 1 度だけ探す。見つからなくても再探索しない。
    if (!m_typeIconAttempted[index]) {
        m_typeIconAttempted[index] = true;
        const std::string name = std::string(assetthumbnail::IconName(icon)) + std::to_string(sizes[scaleIndex]) + ".png";
        const auto root = util::path_util::FromUtf8(m_typeIconRoot);
        auto source = util::path_util::FromUtf8(__FILE__);
        for (int parent = 0; parent < 6; ++parent) {
            source = source.parent_path();
        }
        const std::array<std::filesystem::path, 3> roots{
            root / "share/fbzz/Assets/Icons/AssetBrowser", root / "Assets/Icons/AssetBrowser",
            source / "Assets/Icons/AssetBrowser"
        };
        for (const auto& candidate : roots) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(candidate / name, error)) {
                continue;
            }
            const auto image = assetthumbnail::Decode(candidate / name);
            if (image.state == assetthumbnail::State::READY) {
                handle = m_resources->Textures().Create(image.rgba.data(), image.width, image.height);
            }
            if (handle.IsValid()) {
                break;
            }
        }
    }
    if (!handle.IsValid()) {
        return nullptr;
    }
    return m_gui->GetImTextureID(handle, *m_resources);
}

} // namespace fbzz::editor
