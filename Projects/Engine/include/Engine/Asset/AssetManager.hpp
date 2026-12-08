/// @file    AssetManager.hpp
/// @brief   統一アセットロード API。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Load<T>(path) でハンドルを得て、Get<T>(handle) で実体を参照し、Unload<T>(path) で解放する。
/// @note 対応型: Model, ModelAsset, AnimationClip, TextureAsset, MaterialAsset,
/// @note 地形、Animator Controller、シーケンスのアセットもこの経路を使う。
/// @note RegisterImporter<T>() で IAssetImporter<T> を登録してから使う (Init で実施)

/// @note テクスチャの GPU 実体は TextureStore::Load() が持つ。
/// @see Docs/design/ — Model は .fzasset (ModelAsset) から組み立てる旧表現で、
/// @note メッシュ・マテリアル・クリップを一括保持する。新規コードは ModelAsset を使う。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Asset/Import/IAssetImporter.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <algorithm>
#include <cassert>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::fluid { struct VectorFieldAsset; }

namespace fbzz::asset {

struct AnimationClip;
struct Skeleton;
struct IblAsset;
struct ParticleCurveAsset;
struct AnimatorControllerAsset;
struct ModelAsset;
struct PhysicsMaterialAsset;
struct ClothAsset;
struct FiberPaintAsset;
struct TerrainPaintAsset;
struct MeshInstancesAsset;
struct SequenceAsset;
struct TerrainAsset;
struct TextureAsset;

/// @brief 型別のスロットプール。組込み型の実体は Engine DLL が単独所有する。
/// @note 独自型の汎用入口だけをインライン化し、組込み型は AssetTypes.inl の明示特殊化へ接続する。
template<typename T>
class AssetStore {
public:
    struct Slot {
        std::unique_ptr<T> asset; ///< ストアが所有するアセット実体。予約中は null。
        uint32_t gen      = 1; ///< スロットの再利用で進むハンドルの世代。
        bool     occupied = false; ///< この枠が予約済みまたはロード済みか。
        bool     pinned   = false; ///< 同期 Load<T> が配ったスロット。明示的な Unload まで自動 eviction の対象にしない。
    };

    /// @brief 型 T のストアの唯一のインスタンスを返す。
    static AssetStore& Get()
    {
        static AssetStore s;
        return s;
    }

    /// @brief id=0 を Null として予約するため、内部インデックスへ +1 のオフセットを掛けて確保する。
    AssetHandle<T> Alloc(std::unique_ptr<T> asset_) {
        uint32_t idx = 0;
        if (!freeList.empty()) {
            idx = freeList.back();
            freeList.pop_back();
        } else {
            idx = static_cast<uint32_t>(slots.size());
            slots.emplace_back();
            slots.back().gen = genFloor;
        }
        Slot& s   = slots[idx];
        s.asset   = std::move(asset_);
        s.occupied = true;
        s.pinned  = false;
        return AssetHandle<T>{ idx + 1u, s.gen };
    }

    /// @brief 同期 API が配ったことを記録する。
    void Pin(AssetHandle<T> h) {
        if (IsLive(h)) {
            slots[h.id - 1u].pinned = true;
        }
    }

    /// @brief 同期 Load が配ったスロットとして固定されているか。
    [[nodiscard]] bool IsPinned(AssetHandle<T> h) const {
        return IsLive(h) && slots[h.id - 1u].pinned;
    }

    /// @brief 中身の無いスロットを予約する。非同期ロードが完成物を Replace で埋める。
    /// @note 予約中の GetPtr は nullptr。ハンドルは完成前から配れる。
    AssetHandle<T> Reserve() { return Alloc(nullptr); }

    /// @brief ハンドルが現在も有効なスロットを指しているか。世代が違えば false。
    bool IsLive(AssetHandle<T> h) const {
        if (!h.IsValid()) {
            return false;
        }
        const uint32_t idx = h.id - 1u;
        if (idx >= slots.size()) {
            return false;
        }
        return slots[idx].occupied && slots[idx].gen == h.gen;
    }

    /// @brief 予約済みでまだ中身が無いか。
    bool IsPending(AssetHandle<T> h) const {
        return IsLive(h) && !slots[h.id - 1u].asset;
    }

    /// @brief ハンドルが指すアセット実体を返す。無効なハンドルや予約中のスロットでは nullptr。
    T* GetPtr(AssetHandle<T> h) {
        if (!IsLive(h)) {
            return nullptr;
        }
        return slots[h.id - 1u].asset.get();
    }

    /// @brief ハンドルを保ったままスロットの中身だけを差し替える。
    /// @note gen は進めない。進めると Scene / Component が持つ既存ハンドルが一斉に死に、参照切れとして現れる。
    bool Replace(AssetHandle<T> h, std::unique_ptr<T> asset_) {
        if (!IsLive(h) || !asset_) {
            return false;
        }
        slots[h.id - 1u].asset = std::move(asset_);
        return true;
    }

    /// @brief スロットを解放する。ハンドルが無効なら何もしない。
    void Free(AssetHandle<T> h) {
        if (!IsLive(h)) {
            return;
        }
        const uint32_t idx = h.id - 1u;
        Slot& s = slots[idx];
        s.asset.reset();
        s.occupied = false;
        s.pinned = false;
        s.gen = (s.gen == (std::numeric_limits<uint32_t>::max)()) ? 1u : s.gen + 1u;
        freeList.push_back(idx);
    }

    /// @note 世代は捨てずに床へ畳む。0 から数え直すと、Clear 前に配った {id, gen} が次のプロジェクトの
    /// @note 別アセットを指して «蘇る»。
    void Clear() {
        uint32_t highest = genFloor;
        for (const Slot& s : slots) {
            highest = (std::max)(highest, s.gen);
        }
        genFloor = (highest == (std::numeric_limits<uint32_t>::max)()) ? 1u : highest + 1u;
        slots.clear();
        freeList.clear();
        cache.clear();
        importer.reset();
    }

    std::vector<Slot>                               slots; ///< ハンドルの割り当て番号で引くアセットの保管枠。
    std::vector<uint32_t>                           freeList; ///< 次の予約で使い回せる空き枠の番号列。
    uint32_t                                        genFloor = 1; ///< 新しく作るスロットの初期世代。Clear を跨いで増え続ける。
    std::unordered_map<std::string, AssetHandle<T>> cache; ///< 正規化したアセット参照から予約済みまたは公開済みのハンドルを引く索引。
    std::unique_ptr<IAssetImporter<T>>              importer; ///< この型の同期ロードで使うインポーターの所有ポインター。

private:
    AssetStore() = default;
};

/// @brief 速度場アセットの寿命を、Assets より上位のモジュール (Fluid の VelocityFieldAtlas) へ伝える窓口。
/// @note Assets は Fluid を include できない。AssetManager が呼び出し先を知る代わりに、上位側が
/// @note 起動時の静的初期化でここへ登録して依存を逆向きにする。登録できるのは 1 組だけで、汎用のイベント機構ではない。
struct VectorFieldObserver {
    void (*onUnloadAll)() = nullptr; ///< UnloadAll がストアを畳んだ直後。常駐表と GPU 資源を手放す。
    void (*onReloaded)(renderer::ResourceManager&) = nullptr; ///< 速度場が差し替わった ReloadPath の末尾。常駐表を無効化する。
};

class AssetManager {
public:
    /// @brief 速度場アセットの寿命通知先を登録する。後勝ち。DLL 内部のモジュール間接続用で、export しない。
    static void SetVectorFieldObserver(const VectorFieldObserver& observer);

    /// @brief アセット管理を初期化する。
    /// @param[in] resources GPU 資源の管理。呼び出し側が所有し、AssetManager より長く生きること。
    /// @param[in] basePath 相対パスの基準となるアセットのルート。
    FBZZ_ENGINE_API static void Init(renderer::ResourceManager& resources, const std::string& basePath = "assets/");
    /// @brief 全ストアのアセットを破棄する。
    FBZZ_ENGINE_API static void UnloadAll();
    /// @brief 失敗として記録した読み込みの履歴を消し、次の要求で再試行できるようにする。
    FBZZ_ENGINE_API static void FlushFailed();
    /// @brief FlushFailed が呼ばれるたびに進む世代番号。
    FBZZ_ENGINE_API static int  GetFlushGeneration();

    /// @note 指定ファイルを参照しているキャッシュ済みアセットを、ハンドルを保ったまま再取り込みする。
    /// @param[in] absPath 監視イベントが返す絶対パス
    /// @return 差し替えた件数。0 ならこのファイルはどのストアにも載っていない

    /// @note 取り込みに失敗した場合は既存の中身を残す。書き込み途中のファイルを掴んで
    /// @note 動いていたアセットを壊さないため。
    FBZZ_ENGINE_API static int ReloadPath(const std::string& absPath);

    /// @brief ホットリロードで「その場で中身を差し替えられる」拡張子の一覧。
    /// @note ReloadPath が差し替える型と Editor 側の監視ゲートが共有する、唯一の正本リスト。
    /// @note ここに載るのは «キャッシュ済みの値を入れ替えるだけで済む» 型だけ。GPU 資源を持つ型 (テクスチャ・モデル) は別経路で、ここには載せない。
    [[nodiscard]] FBZZ_ENGINE_API static std::span<const std::string_view> HotReloadableExtensions();

    /// @brief 拡張子 (先頭のドット込み・大小問わず) がホットリロード対象か。
    [[nodiscard]] FBZZ_ENGINE_API static bool IsHotReloadableExtension(std::string_view extension);

    /// @brief アセットの中身が変わるたびに進む世代番号。
    /// @note 派生キャッシュを持つ側 (クリップのコピー・マスク等) が「作り直すべきか」を整数比較 1 つで判断するために使う。
    FBZZ_ENGINE_API static int GetAssetGeneration();

    /// @brief ストアを通さず直読みしているアセット (.mask 等) を差し替えたときの、派生キャッシュへの明示的な世代更新。
    FBZZ_ENGINE_API static void BumpAssetGeneration();

    /// @brief アセットの参照を実ファイルのパスへ解決する。
    /// @param[in] path 相対パスまたは GUID 参照。
    [[nodiscard]] FBZZ_ENGINE_API static std::string ResolveAssetPath(const std::string& path);

    /// @brief ストアのキャッシュキー。非同期要求 (AssetStreamer) の重複集約も同じキーを使う。
    [[nodiscard]] static std::string CanonicalKey(const std::string& path) { return CacheKey(path); }

    /// @brief importer へ渡す実パス。modelContainer なら .fbx を Library/Baked の .fzasset へ寄せる。
    [[nodiscard]] FBZZ_ENGINE_API static std::string ResolveImportPath(const std::string& key, bool modelContainer);

    /// @brief ストリーミング用キャッシュの置き場所 `<Project>/Library/StreamCache` (末尾 '/' なし)。
    /// @return プロジェクト構成でない (basePath が Assets/ で終わらない) なら空文字。キャッシュは使わない。
    [[nodiscard]] FBZZ_ENGINE_API static std::string StreamCacheDir();

    /// @brief 原本 FBX に対応する `Library/Baked/<fbx-guid>/` の絶対パスを返す (末尾 '/' なし)。
    /// @return guid が引けない (Assets 外の FBX 等) なら空文字。
    /// @note AssetBrowser がファイル名を知らない状態でサブアセット (.anim 等) の隔離先ディレクトリを列挙するために使う。ResolveAssetPath は実在ファイルしか返せない。
    [[nodiscard]] FBZZ_ENGINE_API static std::string BakedDirForSource(const std::string& sourceAbsPath);

    /// @name 型付きの同期ロード API
    /// @{

    /// @brief 型 T のインポーターを登録する。
    /// @param[in] imp 登録するインポーター。以前のものは置き換える。
    template<typename T>
    static void RegisterImporter(std::unique_ptr<IAssetImporter<T>> imp) {
        AssetStore<T>::Get().importer = std::move(imp);
    }

    /// @brief アセットを同期で読み込む。戻った時点で読めており、明示的な Unload まで固定する。
    /// @param[in] relativePath アセットの相対パス。
    /// @return ハンドル。読み込みに失敗すれば Null。
    template<typename T>
    static AssetHandle<T> Load(const std::string& relativePath) {
        assert(S_init() && "AssetManager::Init() must be called first");
        const std::string key = CacheKey(relativePath);
        AssetStore<T>& store = AssetStore<T>::Get();

        const auto it = store.cache.find(key);
        if (it != store.cache.end()) {
            // 非同期ロードが予約中のスロット。同期 API の契約 (戻った時点で読めている) を守るため、
            // ここで読んで埋め、実行中の非同期結果は棄却させる。
            if (store.IsPending(it->second) && store.importer) {
                if (std::unique_ptr<T> filled = store.importer->Import(ResolvePath(key, S_base()), S_res())) {
                    store.Replace(it->second, std::move(filled));
                    NotifyStreamerSyncFilled(AssetStreamTypeName<T>(), key);
                }
            }
            if (!store.IsPending(it->second)) {
                store.Pin(it->second);
            }
            return it->second;
        }

        std::unique_ptr<T> asset;
        if (store.importer) {
            asset = store.importer->Import(ResolvePath(key, S_base()), S_res());
        }

        if (!asset) {
            store.cache[key] = AssetHandle<T>::Null();
            return AssetHandle<T>::Null();
        }
        const AssetHandle<T> h = store.Alloc(std::move(asset));
        store.Pin(h);
        store.cache[key] = h;
        return h;
    }

    /// @brief 予約中のスロットを、同期 API の固定を付けずにこの場で埋める (AssetStreamer::CompleteNow 用)。
    /// @return 埋めたら true。
    template<typename T>
    static bool FillPendingWithoutPin(const std::string& key, AssetHandle<T> handle) {
        AssetStore<T>& store = AssetStore<T>::Get();
        if (!store.IsPending(handle) || !store.importer) {
            return false;
        }
        std::unique_ptr<T> filled = store.importer->Import(ResolveImportPath(key, IsModelContainer<T>()), S_res());
        return filled && store.Replace(handle, std::move(filled));
    }

    /// @brief ハンドルが指すアセット実体を返す。無効なら nullptr。
    /// @param[in] h 対象のハンドル。
    template<typename T>
    static T* Get(AssetHandle<T> h) {
        return AssetStore<T>::Get().GetPtr(h);
    }

    /// @note Load<T>() してそのまま実体を引く。ハンドルを持ち回らない呼び出し元向け。
    /// @return ロードに失敗したら nullptr。
    /// @warning 返り値はストアの所有物。UnloadAll / Unload<T>() を跨いで保持しないこと。
    template<typename T>
    static T* LoadAndGet(const std::string& relativePath) {
        return Get<T>(Load<T>(relativePath));
    }

    /// @brief 読み込み済みのアセットを破棄する。
    /// @param[in] relativePath アセットの相対パス。読み込まれていなければ何もしない。
    template<typename T>
    static void Unload(const std::string& relativePath) {
        const std::string key = CacheKey(relativePath);
        AssetStore<T>& store = AssetStore<T>::Get();
        const auto it = store.cache.find(key);
        if (it == store.cache.end()) {
            return;
        }
        store.Free(it->second);
        store.cache.erase(it);
        NotifyStreamerUnloaded(AssetStreamTypeName<T>(), key);
    }

    /// @}

private:
    FBZZ_ENGINE_API static std::string Normalize(const std::string& path);

    /// @brief キャッシュキーを 1 つに寄せる。解決できる guid 参照は `"Assets/..."` 相対へ畳む。
    /// @note シーンは `"guid:<hex>|Assets/X.mat"`、Inspector/D&D は `"Assets/X.mat"` で同じファイルを引く。キーが分かれるとストアに実体が 2 つでき、Inspector の編集が描画側へ届かない。
    /// @note 解決できない参照は元のキーのまま通す。ResolvePath の «参照切れ» 報告を残すため。
    FBZZ_ENGINE_API static std::string CacheKey(const std::string& path);
    FBZZ_ENGINE_API static std::string ResolvePath(const std::string& key, const std::string& basePath);

    /// @name DLL 境界ヘルパー
    /// @note 状態は Engine DLL 内の AssetManagerState (src/Asset/AssetManagerState.hpp) が持つ。ヘッダーインラインの Load<T> 等は DLL 境界を越えられないため、これらのエクスポート関数越しに読む。
    /// @{
    FBZZ_ENGINE_API static bool                        S_init() noexcept;
    FBZZ_ENGINE_API static const std::string&          S_base() noexcept;
    FBZZ_ENGINE_API static renderer::ResourceManager*  S_res()  noexcept;
    template<typename T>
    static constexpr bool IsModelContainer() {
        return std::is_same_v<T, ModelAsset> || std::is_same_v<T, Model>;
    }
    /// @brief 同期経路の変化を AssetStreamer::Engine() へ伝える。台帳は DLL 側の 1 つだけ。
    FBZZ_ENGINE_API static void NotifyStreamerSyncFilled(std::string_view typeName, const std::string& key);
    FBZZ_ENGINE_API static void NotifyStreamerUnloaded(std::string_view typeName, const std::string& key);
    template<typename T>
    static AssetHandle<T> LoadFromStore(const std::string& relativePath);
    template<typename T>
    static T* GetFromStore(AssetHandle<T> h);
    template<typename T>
    static void UnloadFromStore(const std::string& relativePath);
    template<typename T>
    static int ReloadFromStore(const std::string& absPath);
    /// @}
};

/// @note 全組込み型のストアと公開入口は Engine DLL に一つだけ置く。独自テスト型は汎用実装を使う。
#define FBZZ_ASSET_TYPE(Type, Importer, Reloadable) \
    template<> FBZZ_ENGINE_API AssetStore<Type>& AssetStore<Type>::Get(); \
    template<> FBZZ_ENGINE_API void AssetManager::RegisterImporter<Type>(std::unique_ptr<IAssetImporter<Type>> importer); \
    template<> FBZZ_ENGINE_API AssetHandle<Type> AssetManager::Load<Type>(const std::string& path); \
    template<> FBZZ_ENGINE_API Type* AssetManager::Get<Type>(AssetHandle<Type> handle); \
    template<> FBZZ_ENGINE_API void AssetManager::Unload<Type>(const std::string& path);
#include <Engine/Asset/Registry/AssetTypes.inl>
#undef FBZZ_ASSET_TYPE

} // namespace fbzz::asset
