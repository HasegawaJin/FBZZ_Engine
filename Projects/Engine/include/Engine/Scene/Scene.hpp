/// @file    Scene.hpp
/// @brief   GameObject 所有と ComponentArray 管理。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Destroy は遅延キューを通し、フレーム中の参照破壊を避ける。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Reflection/References/Entity.hpp"
#include "Engine/Scene/Components/ComponentArray.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include "GameObject.hpp"
#include "Engine/Scene/Components/ComponentTypes.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"
#include "Engine/Scene/Scripting/ScriptFactory.hpp"
#include "Engine/Scene/Rendering/SceneRenderResources.hpp"
#include <Engine/Scene/Environment/SceneEnvironment.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <vector>
#include <memory>
#include <string>
#include <string_view>
#include <span>
#include <cassert>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <array>
#include <map>
#include <optional>
#include <type_traits>
#include <tuple>
#include <utility>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

template<typename... Ts> class SceneView;
class SceneRenderState;

/// @brief Scene が所有する GameObject 配列を、空スロットを飛ばして走査する範囲。
/// @note 配列を借用するので、走査中に個体を作成・破棄しないこと。
class GameObjectRange {
    using VecT = std::vector<std::unique_ptr<GameObject>>;
    VecT::iterator m_begin; ///< Scene の個体所有配列を借用する走査範囲の先頭。
    VecT::iterator m_end; ///< Scene の個体所有配列を借用する走査範囲の末尾の次。
public:
    /// @brief 所有配列の範囲を借用して走査する範囲を作る。
    /// @param[in] b 範囲の先頭。
    /// @param[in] e 範囲の末尾の次。
    GameObjectRange(VecT::iterator b, VecT::iterator e) : m_begin(b), m_end(e) {}
    /// @brief 空スロットを飛ばして GameObject を進む走査子。
    struct Iterator {
        VecT::iterator it; ///< Scene の個体所有配列内で現在参照できる個体の位置。
        VecT::iterator end; ///< 走査範囲の末尾の次。ここに達したら読み出しを終える。
        /// @brief 走査子を作り、最初の生存個体へ進む。
        /// @param[in] current 開始位置。
        /// @param[in] last 範囲の末尾の次。
        Iterator(VecT::iterator current, VecT::iterator last) : it(current), end(last) { Advance(); }
        /// @brief 空スロットを飛ばして次の生存個体へ進む。
        void Advance()
        {
            // 破棄後に詰め直す前の空スロットを通過して、生きた個体へ進む。
            while (it != end && !*it) {
                ++it;
            }
        }
        /// @brief 現在の GameObject を返す。
        GameObject& operator*() const { return **it; }
        /// @brief 次の生存個体へ進む。
        Iterator& operator++()
        {
            ++it;
            Advance();
            return *this;
        }
        /// @brief 位置が違えば true。
        bool operator!=(const Iterator& other) const { return it != other.it; }
    };
    /// @brief 走査の先頭。空スロットは飛ばす。
    Iterator begin() { return {m_begin, m_end}; }
    /// @brief 走査の終端。
    Iterator end() { return {m_end, m_end}; }
};

/// @brief GameObject とコンポーネントの所有者。個体の作成・破棄・階層・コンポーネント配列を管理する。
/// @note スレッド制約: 所有するスレッドからだけ操作する。コピーは禁止で、移動すると所有物が移る。
class Scene {
public:
    static constexpr uint32_t MAX_ENTITIES = EntityID::INVALID_INDEX; ///< EntityID の数値表現限界。保存領域は実際の slot 数に応じて拡張する。

    /// @brief 空の Scene を作る。
    FBZZ_ENGINE_API Scene();
    /// @brief Scene を破棄し、所有する GameObject とコンポーネントを解放する。
    /// @note Component が個体ごとに確保した GPU リソースは ResourceManager 側の実体のため、Component 破棄だけでは返らない。畳むときに必ず返す口をここに置く。
    FBZZ_ENGINE_API ~Scene();
    /// @brief コピーは禁止する。個体と ID の所有が一意でなくなるため。
    Scene(const Scene&) = delete;
    /// @brief コピー代入は禁止する。個体と ID の所有が一意でなくなるため。
    Scene& operator=(const Scene&) = delete;
    /// @brief 別の Scene の所有物を引き取る。
    /// @param[in,out] other 移動元。移動後は空の Scene として扱う。
    /// @pre 移動元と移動先で個体破棄コールバックを実行していないこと。
    FBZZ_ENGINE_API Scene(Scene&& other) noexcept;
    /// @brief 別の Scene の所有物を引き取り、現在の内容を捨てる。
    /// @param[in,out] other 移動元。移動後は空の Scene として扱う。
    /// @return 自身への参照。
    /// @pre 移動元と移動先で個体破棄コールバックを実行していないこと。
    FBZZ_ENGINE_API Scene& operator=(Scene&& other) noexcept;

    /// @brief Scene の作り直しを識別する世代番号を返す。
    /// @note 保存しない寿命識別値。Clear / 移動代入で更新し、再利用された EntityID と区別する。
    [[nodiscard]] uint64_t GetRenderSceneGeneration() const { return m_renderSceneGeneration; }
    /// @brief 階層の変更ごとに進む版番号を返す。
    /// @note Scene 世代と組にして、ルート順・親子関係・生成物表示の索引を失効させる。
    [[nodiscard]] uint64_t GetHierarchyRevision() const { return m_hierarchyRevision; }
    /// @brief 描画側へ渡す実行時状態 (後処理の上書き・診断描画・静的な影の変更番号)。常に有効で、移動後も null にならない。
    /// @note 保存・Prefab・個体複製の対象外。SceneRenderState.hpp を読み込んで使う。
    [[nodiscard]] FBZZ_ENGINE_API SceneRenderState& RenderState();
    /// @brief 描画側へ渡す実行時状態 (const 版)。
    [[nodiscard]] FBZZ_ENGINE_API const SceneRenderState& RenderState() const;
    /// @brief 描画資源を管理するホストの ResourceManager を接続する。
    /// @param[in] resources 接続する資源管理。nullptr なら切断する。
    /// @note ホストの実行資源を寿命 ID で借用する。保存・個体複製の対象外で、Clear 後も同じホストへ接続する。
    FBZZ_ENGINE_API void SetResourceManager(renderer::ResourceManager* resources);
    /// @brief SetResourceManager で接続されたホストの資源管理を返す。
    /// @return 未接続、または所有者が終了していれば nullptr。
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceManager* GetResourceManager() const;
    /// @brief 実行の待機化を切り替える。
    /// @param[in] parked true で待機化する。
    /// @note 待機化は制作時の active/enabled やキャッシュ済みランタイム個体を保ち、所有するイベントの配送を中断する。
    void SetExecutionParked(bool parked) { m_executionParked = parked; }
    /// @brief 実行が待機化されているか。
    [[nodiscard]] bool IsExecutionParked() const { return m_executionParked; }

    /// @brief GameObject を 1 つ作成する。
    /// @param[in] name 個体名。
    /// @return EntityID の数値表現限界なら nullptr。既存の割り当て状態は変更しない。
    /// @see Docs/design/scene-capacity.md
    [[nodiscard]] FBZZ_ENGINE_API GameObject* TryCreateGameObject(const std::string& name = "GameObject");

    /// @brief GameObject を 1 つ作成する。失敗を許さない呼び出し向け。
    /// @param[in] name 個体名。
    /// @return 作成した GameObject への参照。
    /// @pre EntityID の数値表現内で作成できること。
    /// @note 外部入力や実行中の生成には TryCreateGameObject を使う。
    FBZZ_ENGINE_API GameObject& CreateGameObject(const std::string& name = "GameObject");

    /// @brief 作成できる GameObject の残り数。EntityID の数値表現限界までの余裕。
    [[nodiscard]] FBZZ_ENGINE_API size_t RemainingEntityCapacity() const;
    /// @brief 添字領域の長さ (削除済みスロットを含む) を返す。
    /// @note 削除済みを含む index 領域の実際の長さ。Entity index を添字にする作業領域へ使う。
    [[nodiscard]] size_t EntitySlotCount() const { return m_nextIndex; }
    /// @brief 指定数の GameObject を作成できるか確認する。
    /// @param[in] count 作成したい個数。
    /// @return 作成できるなら true。
    /// @note 単一スレッドでの事前確認。枠を予約しないため、生成前の別処理による消費は防がない。
    [[nodiscard]] FBZZ_ENGINE_API bool CanCreateGameObjects(size_t count = 1) const;

    /// @brief 名前が一致する GameObject を返す。
    /// @param[in] name 検索する名前。
    /// @return 無ければ nullptr。
    /// @note ここは参照解決 (保存・プレハブ・エディター) 用で、無効な GameObject も返す。ゲームスクリプトは ScriptSceneProxy の Find 系 (既定で有効な物だけ) を使う。
    FBZZ_ENGINE_API GameObject*              Find(const std::string& name)     const;
    /// @brief GUID が一致する GameObject を返す。
    /// @param[in] guid 検索する GUID。
    /// @return 無ければ nullptr。
    FBZZ_ENGINE_API GameObject*              FindByGuid(const std::string& guid) const;
    /// @brief コンポーネント T を持つ GameObject をすべて返す。
    /// @tparam T 検索するコンポーネント型。
    template<typename T>
    std::vector<GameObject*> FindObjectsOfType()               const;

    /// @brief 親を持たない GameObject を所有配列の順で返す。
    FBZZ_ENGINE_API std::vector<GameObject*> GetRootGameObjects() const;

    /// @brief 生存している GameObject の走査範囲を返す。空スロットは飛ばす。
    FBZZ_ENGINE_API GameObjectRange GameObjects();
    /// @brief 生存している GameObject の数。
    size_t GameObjectCount() const { return m_gameObjectCount; }

    /// @brief GameObject を子孫ごと破棄する。
    /// @param[in] id 破棄する個体。
    /// @return 破棄できたら true。
    /// @note 保存・Undo のフラット順を維持する階層操作。
    FBZZ_ENGINE_API bool DestroyGameObject(EntityID id);
    /// @brief 複数の GameObject をまとめて破棄する。
    /// @param[in] ids 破棄する個体の ID。
    /// @note 入力順に子孫から退役し、所有配列は一度だけ整理する。失効 ID と重複 ID は無視する。
    /// @note コールバックが Scene 世代を変えた場合は旧要求の続きを実行しない。
    FBZZ_ENGINE_API void DestroyGameObjects(std::span<const EntityID> ids);
    /// @brief 指定集合だけで破棄が完結するか事前に確認する。
    /// @param[in] ids 所有集合に含まれる個体の ID。
    /// @note 無効になった ID は無視する。残っている子はすべて指定の所有集合に含まれていること。
    [[nodiscard]] FBZZ_ENGINE_API bool CanDestroyOwnedGameObjects(std::span<const EntityID> ids) const;
    /// @brief 指定集合の個体を所有する子ごと破棄する。
    /// @param[in] ids 所有集合に含まれる個体の ID。
    /// @note 所有する子を親より先に退役させる。破棄コールバックで付いたものも含め、所有外の子孫は拒否する。
    /// @return false のときも所有外の個体はすべて保持される。コールバックで一部の所有する子が退役済みの場合がある。
    [[nodiscard]] FBZZ_ENGINE_API bool DestroyOwnedGameObjects(std::span<const EntityID> ids);
    /// @brief GameObject を保存順 (フラット配列) の newIndex 位置へ移動する。
    /// @param[in] id 移動する GameObject。
    /// @param[in] newIndex 移動先の位置。
    /// @return 移動できたら true。
    FBZZ_ENGINE_API bool MoveGameObjectToIndex(EntityID id, size_t newIndex);
    /// @brief ルート GO をルート同士の並び順で newRootIndex 位置へ移動する。Hierarchy のドラッグ並べ替え用。
    /// @note ルートの表示順はフラット配列の出現順で決まるため、子 GO の SetSiblingIndex とは別に Scene 側で並べ替える。
    FBZZ_ENGINE_API bool SetRootSiblingIndex(EntityID id, int newRootIndex);
    /// @brief 親の m_children 並び替え後に、フラット配列上の兄弟順序を同期させる。
    /// @note シリアライザ (保存 / Undo スナップショット / Play 復元) は flat 順で SetParent を再生して子リストを再構築するため、flat 順の兄弟順序が正本になる。
    FBZZ_ENGINE_API bool SyncSiblingFlatOrder(EntityID id);

    /// @brief コンポーネント Ts をすべて持つ個体の走査ビューを作る。
    template<typename... Ts>
    SceneView<Ts...> View();

    /// @brief id が現在も生存している個体を指すか。世代の一致と個体の存在で判定する。
    /// @param[in] id 確認する EntityID。
    /// @note C# の呼び出しや親子の走査が 1 フレームに何万回も通るため、ヘッダーで定義する。
    bool IsValid(EntityID id) const
    {
        if (!id.IsValid() || id.index >= m_nextIndex) {
            return false;
        }
        // 破棄後の空きスロットにも世代があるため、個体の存在も確認する。
        return m_generations[id.index] == id.generation && m_entityToGameObject[id.index] != nullptr;
    }

    /// @brief 予約済みの破棄を進め、時間が来た個体を破棄する。
    /// @param[in] dt 経過時間 [s]。
    /// @note フレーム末尾で呼び、走査中の Component 参照を無効化しない。
    FBZZ_ENGINE_API void FlushDestroyQueue(float dt);

    /// @brief 全 GameObject とコンポーネントを破棄し、Scene を空に戻す。環境設定も既定値へ戻す。
    FBZZ_ENGINE_API void Clear();

    /// @brief シーン全体の環境設定を返す。
    /// @note SceneSerializer の [environment] に保存する。同一フレーム内の変更は InvalidateFlowFrame が必要。
    [[nodiscard]] SceneEnvironment&       Environment()       { return m_environment; }
    /// @brief 保存対象のシーン全体の環境設定を返す。
    [[nodiscard]] const SceneEnvironment& Environment() const { return m_environment; }

    /// @brief このフレームの流れ場を返す。必要なら再収集する。
    /// @note スケジューラを回さない preview でも使えるよう、古いフレームは遅延収集する。
    [[nodiscard]] FBZZ_ENGINE_API FlowFieldFrame& FlowFrame();
    /// @brief 流れ場フレームを失効させ、次の FlowFrame で再収集させる。
    FBZZ_ENGINE_API void InvalidateFlowFrame();

    /// @name GameObject と SceneView のテンプレート用内部 API
    /// @{

    /// @brief id にコンポーネントを追加する。
    /// @param[in] id 追加先の個体。
    /// @param[in] component 追加する値。
    /// @return 追加したコンポーネントへの参照。
    /// @note 追加は既存コンポーネントのアドレスを保つ。Entity の走査用 span は追加で失効し得る。
    template<typename T> T&   AddComponent(EntityID id, T component);
    /// @brief id の T コンポーネントを返す。
    /// @param[in] id 対象の個体。
    /// @return 無ければ nullptr。
    template<typename T> T*   GetComponent(EntityID id);
    /// @return コンポーネントの追加時に割り当てた寿命 ID。コンポーネントが存在しないか、Entity が失効していれば 0。
    template<typename T> [[nodiscard]] uint64_t GetComponentLifetime(EntityID id) const { return GetArray<T>().GetLifetime(id); }
    /// @brief id が T コンポーネントを持つか。
    template<typename T> bool HasComponent(EntityID id) const;
    /// @brief id の T コンポーネントを除去する。
    /// @param[in] id 対象の個体。
    /// @note 未存在の Component と失効・無効な Entity の除去は何も変更しない。
    template<typename T> void RemoveComponent(EntityID id);
    /// @brief T コンポーネントを全て返す。
    template<typename T> std::vector<T*> GetComponents();
    /// @brief T コンポーネントを全て返す (const 版)。
    template<typename T> std::vector<const T*> GetComponents() const;

    /// @brief コンポーネントを受動的に複製する。スクリプトの実体化は複製対象の階層が揃うまで遅らせる。
    /// @param[in] src 複製元の個体。
    /// @param[in] dst 複製先の個体。
    FBZZ_ENGINE_API void DuplicateComponentsPassive(EntityID src, EntityID dst);
    /// @brief 別 Scene 上の src から dst へ全 Component をコピーする (Prefab / Clipboard 用)。
    /// @note Prefab は一時 Scene に通常ロードしてから現在の Scene へ追加するため、Scene 内複製だけでは全 Component 対応を共有できない。
    FBZZ_ENGINE_API void CopyComponentsFrom(const Scene& srcScene, EntityID src, EntityID dst);
    /// @brief 別シーンからコンポーネントを受動的に複製し、スクリプトのコールバックを遅延する。
    FBZZ_ENGINE_API void CopyComponentsFromPassive(const Scene& srcScene, EntityID src, EntityID dst);
    /// @brief 複製対象の階層で参照を付け替えた後、スクリプト実体と保存値を準備する。
    FBZZ_ENGINE_API void PreparePassiveCopiedScripts(std::span<const EntityID> owners);
    /// @brief すべての参照を付け替えた後、マネージド参照を解決し、スクリプトのコールバックを実行する。
    FBZZ_ENGINE_API void FinalizePassiveCopiedScripts(std::span<const EntityID> owners);

    /// @brief コンポーネント T を持つ個体の ID 列を返す。
    /// @tparam T 対象のコンポーネント型。
    template<typename T>
    std::span<const EntityID> GetEntities() const;

    /// @pre コールバック中にコンポーネントを追加・削除したり、Clear を呼び出したりしないこと。
    /// @note 同じ添字の EntityID とコンポーネントを、チャンクごとの連続した span で渡す。
    /// @brief コンポーネント T をチャンクごとに走査する。
    /// @tparam T 対象のコンポーネント型。
    /// @param[in] callback チャンクごとに呼ぶ関数。
    template<typename T, typename Fn>
    void ForEachComponentChunk(Fn&& callback) { GetArray<T>().ForEachChunk(std::forward<Fn>(callback)); }
    /// @brief T のコンポーネント配列をチャンクごとに走査する。
    /// @param[in] callback チャンクごとに呼ぶ関数。
    template<typename T, typename Fn>
    void ForEachComponentChunk(Fn&& callback) const { GetArray<T>().ForEachChunk(std::forward<Fn>(callback)); }

    /// @brief id に対応する GameObject を返す。
    /// @return 無ければ nullptr。
    GameObject* GetGameObject(EntityID id) const { return IsValid(id) ? m_entityToGameObject[id.index] : nullptr; }
    /// @brief 個体 ID 列を Scene の並び順に整える。
    /// @param[in,out] entities 並べ替える ID 列。
    /// @note GameObjects と同じ相対順に並べ、重複は保持する。失効 ID は末尾へ index・generation 順に置く。
    /// @pre 並べ替え中に Scene の生成・破棄・所有順の変更を行わないこと。
    FBZZ_ENGINE_API void SortEntitiesBySceneOrder(std::span<EntityID> entities) const;
    /// @brief 描画候補の取得対象を表す。
    enum class RendererEntitySet : uint8_t { GEOMETRY, SKINNED, GEOMETRY_AND_TERRAIN };
    /// @brief 描画登録 1 件分の個体とコンポーネント格納位置。
    struct RegisteredMeshRenderer {
        EntityID entity; ///< この描画登録を持つ個体。
        uint32_t meshIndex = UINT32_MAX; ///< 静的メッシュコンポーネントの格納位置。
        uint32_t skinIndex = UINT32_MAX; ///< スキン付きコンポーネントの格納位置。
        uint64_t meshLifetime = 0; ///< 静的メッシュコンポーネントの寿命番号。
        uint64_t skinLifetime = 0; ///< スキン付きコンポーネントの寿命番号。
    };

    /// @brief 現在のコンポーネント配置に対応する描画登録を Scene の順で返す。
    [[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const std::vector<RegisteredMeshRenderer>> AcquireMeshRegistrations() const;

    /// @brief Scene 順の不変の描画候補を取得する。同じ所属と順序を共有する照会では配列を再利用する。
    /// @param[in] set 取得するレンダラーの種類。無効な種類は空の所有参照を返す。
    /// @note 描画候補は非アクティブ・無効の Renderer を含む。呼び出し後に Scene が変わっても取得済み ID 列は有効。
    /// @pre 取得中に Component の所属や Scene の所有順を別スレッドから変更しないこと。
    [[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const std::vector<EntityID>> AcquireRendererCandidates(
        RendererEntitySet set = RendererEntitySet::GEOMETRY) const;
    /// @}

private:
    uint64_t m_renderSceneGeneration = 0; ///< 作り直したシーンを古い描画キャッシュや処理中のコールバックから区別する世代番号。
    uint64_t m_hierarchyRevision = 0; ///< 個体の作成・削除や階層の変更で進む。前回の階層を記憶した側が再走査の要否を判定する。
    uint64_t m_resourceOwner = 0; ///< 描画資源を所有する ResourceManager の寿命 ID。所有者が終了していればポインターを取得しない。
    uint64_t m_rendererOwnerRevision = 0; ///< 既存個体の所有位置を変える整理・並べ替え・ムーブで更新する。末尾への追加や削除直後の穴は既存位置を変えない。
    bool m_executionParked = false; ///< Play 用シーンが動いている間、元の編集シーンを保持したまま実行を休止するための状態。
    std::vector<uint32_t> m_generations; ///< スロットを再利用するたびに世代を進め、削除済みの EntityID が新しい個体を指すのを防ぐ。
    uint32_t              m_nextIndex   = 0; ///< 未使用スロットから次に発行する添字。削除で空いたスロットを先に再利用する。
    std::vector<uint32_t> m_freeIndices; ///< 次の個体に再利用できる空きスロット。ここにある添字だけでは個体を識別できない。

    std::vector<std::unique_ptr<GameObject>> m_gameObjects; ///< 個体の所有元。破棄処理中は空きが残り、最後に生存個体の並びを保って詰める。
    size_t m_gameObjectCount = 0; ///< 穴を除いた生存個体数。破棄直後は所有配列の長さと一致しないことがある。
    size_t m_destroyBatchDepth = 0; ///< 破棄処理の入れ子の深さ。最も外側の処理が終わるまで所有配列の詰め直しを遅らせる。

    std::vector<GameObject*> m_entityToGameObject; ///< EntityID.index から非所有 GameObject 参照を引く。

    struct ComponentStorage;
    std::unique_ptr<ComponentStorage> m_components; ///< コンポーネントの型別配列を所有する。配置を実装側に閉じて利用側のヘッダー依存を減らす。
    template<typename T> friend struct detail::ComponentStorageAccess;

    /// @brief 遅延破棄の予約 1 件。
    struct DestroyEntry {
        EntityID id; ///< 破棄を予約した個体の世代付き ID。
        float delay; ///< 破棄までの残り時間 [s]。
    };
    std::vector<DestroyEntry> m_destroyQueue; ///< 指定時間が経過した個体を後で破棄する。待機中に添字が再利用されても世代付き ID で区別する。
    bool m_managedRemovalRequested = false; ///< C# から内蔵コンポーネントの削除を求められた個体があるか。無い間は Cleanup が全個体を調べずに済む。

    std::unique_ptr<SceneRenderState> m_renderState; ///< 描画側へ渡す実行時状態の所有元。生成から破棄まで null にならず、移動でも実体は交換しない。

    SceneEnvironment m_environment; ///< 保存対象となるシーン全体の環境設定。
    FlowFieldFrame m_flowFrame; ///< このフレームの流れ場を物理や演出に渡す実行時キャッシュ。

    /// @brief 空きの EntityID を確保する。
    /// @return 確保した世代付き ID。数値表現の限界なら EntityID::INVALID。
    FBZZ_ENGINE_API EntityID TryAllocateEntity();
    /// @brief 個体と子孫を即座に破棄する。
    /// @param[in] id 破棄する個体。
    /// @param[in] ownership 破棄を許す個体の一覧。null なら制限しない。
    /// @return 破棄できた (または既に破棄中・存在しない) なら true。ownership の範囲外の個体や子を含むなら false で何も変えない。
    FBZZ_ENGINE_API bool     DestroyImmediate(EntityID id, const std::vector<EntityID>* ownership = nullptr);
    /// @brief 予約済みの個体をまとめて破棄する。
    /// @param[in] pending 破棄する個体の ID。
    /// @param[in] ownership 所有集合。指定時は所有外の子孫を拒否する。
    /// @return 破棄できたら true。
    bool DestroyBatch(std::span<const EntityID> pending, const std::vector<EntityID>* ownership = nullptr);
    /// @brief 個体の子がすべて所有集合に含まれるか確認する。
    /// @param[in] object 確認する個体。
    /// @param[in] owned 所有集合。
    bool OwnedChildrenMatch(const GameObject& object, std::span<const EntityID> owned) const;
    /// @brief 所有集合だけで破棄が完結するか確認する。
    /// @param[in] owned 所有集合。
    bool ValidateOwnedDestruction(std::span<const EntityID> owned) const;
    /// @brief Clear の前に全個体の破棄コールバックを呼ぶ。
    void InvokeClearDestroyScripts();
    /// @note 生存個体の相対順を保って空位置を詰め、所有位置を更新する。
    /// @see Docs/design/ecs-bulk-processing.md
    FBZZ_ENGINE_API void     CompactGameObjects();
    /// @brief 移動後に GameObject の所属 Scene・逆引き表・Script の文脈を、この Scene へ付け替える。
    FBZZ_ENGINE_API void     FixupOwnership();
    /// @brief 個体が持つすべてのコンポーネントを型を問わず外す。
    /// @param[in] id 対象の個体。
    FBZZ_ENGINE_API void     RemoveAllComponents(EntityID id);

    /// @brief T が ComponentList に登録済みの型かを表す。
    template<typename T>
    static constexpr bool IsRegistered = detail::IS_REGISTERED_COMPONENT<T>;

    /// @brief T の ComponentArray を返す。
    /// @return T が ComponentList に無ければコンパイルエラー。
    template<typename T>
    ComponentArray<T>& GetArray() {
        static_assert(IsRegistered<T>,
            "T is not in ComponentList — add it to ComponentRegistry.hpp");
        return detail::ComponentStorageAccess<T>::Get(*this);
    }

    /// @brief T の ComponentArray を返す (const 版)。
    /// @return T が ComponentList に無ければコンパイルエラー。
    template<typename T>
    const ComponentArray<T>& GetArray() const {
        static_assert(IsRegistered<T>,
            "T is not in ComponentList — add it to ComponentRegistry.hpp");
        return detail::ComponentStorageAccess<T>::Get(*this);
    }

    /// @note 型の登録順に値をコピーし、水面の実行時状態とメッシュの借用をスクリプトの複製前に整理する。
    void CopyComponentValues(const Scene& source, EntityID src, EntityID dst);
    /// @brief ScriptComponent を別の Scene から複製して取り付ける。
    /// @param[in] srcScene 複製元の Scene。
    /// @param[in] src 複製元の個体。
    /// @param[in] dst 取り付け先の個体。
    /// @note 複製元に ScriptComponent が無い、または取り付け先に既にある場合は何もしない。
    FBZZ_ENGINE_API void CopyScriptComponentFrom(const Scene& srcScene, EntityID src, EntityID dst);
    /// @brief ScriptComponent を、開始処理を走らせない待機状態で複製して取り付ける。
    /// @param[in] srcScene 複製元の Scene。
    /// @param[in] src 複製元の個体。
    /// @param[in] dst 取り付け先の個体。
    /// @note 複製元に ScriptComponent が無い、または取り付け先に既にある場合は何もしない。
    FBZZ_ENGINE_API void CopyScriptComponentPassive(const Scene& srcScene, EntityID src, EntityID dst);

    template<typename... Ts> friend class SceneView;
    friend class GameObject;
    friend class managed_detail::ManagedObjectControls;
};

/// @note Transform は ComponentArray に入らず GameObject から取得する。
template<typename... Ts>
class SceneView {
public:
    /// @brief 指定した Scene のコンポーネントを走査するビューを作る。
    /// @param[in,out] scene 走査対象。ビューより長く生存すること。
    explicit SceneView(Scene& scene) : m_scene(&scene) {}

    /// @brief 条件を満たす個体だけを進む走査子。要求した型をすべて持つ個体を返す。
    struct Iterator {
        Scene* m_scene; ///< 必要なコンポーネントを引く対象 Scene の非所有参照。
        const EntityID* m_ids; ///< 走査の基準となる最小のコンポーネント配列が所有する Entity ID 列。
        size_t m_count; ///< m_ids の要素数。m_index がこの値に達したら走査を終える。
        size_t m_index; ///< m_ids 内の、全要求型を持つ現在の Entity の添字。

        /// @brief 走査子を作り、最初の条件を満たす個体へ進む。
        /// @param[in] s 対象の Scene。
        /// @param[in] ids 基準にした最小配列の ID 列。
        /// @param[in] count 基準の配列の要素数。
        /// @param[in] idx 開始位置。
        Iterator(Scene* s, const EntityID* ids, size_t count, size_t idx)
            : m_scene(s), m_ids(ids), m_count(count), m_index(idx)
        {
            Advance();
        }

        /// @brief 条件を満たす次の個体へ進む。
        void Advance() {
            while (m_index < m_count && !HasAll(m_ids[m_index])) {
                ++m_index;
            }
        }

        /// @brief 個体が要求した型をすべて持つか返す。
        /// @param[in] id 調べる個体。
        bool HasAll(EntityID id) const {
            return (... && HasOne<Ts>(*m_scene, id));
        }

        /// @brief 現在の個体のコンポーネントの参照の組を返す。
        std::tuple<Ts&...> operator*() const {
            EntityID id = m_ids[m_index];
            return std::tuple<Ts&...>(GetRef<Ts>(*m_scene, id)...);
        }

        /// @brief 次の条件を満たす個体へ進む。
        Iterator& operator++()
        {
            ++m_index;
            Advance();
            return *this;
        }
        /// @brief 位置が違えば true。
        bool operator!=(const Iterator& o) const { return m_index != o.m_index; }

    private:
        /// @brief 個体が T を持つか返す。
        /// @param[in] scene 対象の Scene。
        /// @param[in] id 調べる個体。
        template<typename T>
        static bool HasOne(Scene& scene, EntityID id) {
            if constexpr (std::is_same_v<T, Transform>) {
                return scene.GetGameObject(id) != nullptr;
            }
            else {
                return scene.HasComponent<T>(id);
            }
        }

        /// @brief 個体の T の参照を返す。
        /// @param[in,out] scene 対象の Scene。
        /// @param[in] id 対象の個体。
        template<typename T>
        static T& GetRef(Scene& scene, EntityID id) {
            if constexpr (std::is_same_v<T, Transform>) {
                return scene.GetGameObject(id)->transform;
            }
            else {
                return *scene.GetComponent<T>(id);
            }
        }
    };

    /// @brief 走査の先頭。最小の ComponentArray を基準にし、条件を満たさない個体は飛ばす。
    Iterator begin() const {
        auto [ptr, count] = GetBase();
        return Iterator(m_scene, ptr, count, 0);
    }

    /// @brief 走査の終端。
    Iterator end() const {
        auto [ptr, count] = GetBase();
        return Iterator(m_scene, ptr, count, count);
    }

private:
    Scene* m_scene; ///< このビューを構築した Scene の非所有参照。

    /// @note 最小の ComponentArray を基準にし、該当型のない Entity の走査を抑える。
    std::pair<const EntityID*, size_t> GetBase() const {
        const EntityID* bestPtr   = nullptr;
        size_t          bestCount = SIZE_MAX;
        UpdateBase<Ts...>(bestPtr, bestCount);
        if (bestPtr == nullptr) {
            return { nullptr, 0 };
        }
        return { bestPtr, bestCount };
    }

    /// @brief 最小の ComponentArray を探して基準にする再帰ヘルパー。Transform は配列を持たないので除く。
    /// @param[in,out] ptr 現在の最小配列の ID 列。より小さい配列が見つかれば更新する。
    /// @param[in,out] count 現在の最小配列の要素数。更新あり。
    template<typename Head, typename... Tail>
    void UpdateBase(const EntityID*& ptr, size_t& count) const {
        if constexpr (!std::is_same_v<Head, Transform>) {
            auto span = m_scene->GetEntities<Head>();
            if (span.size() < count) {
                count = span.size();
                ptr   = span.data();
            }
        }
        if constexpr (sizeof...(Tail) > 0) {
            UpdateBase<Tail...>(ptr, count);
        }
    }
};


template<typename T>
std::vector<GameObject*> Scene::FindObjectsOfType() const {
    std::vector<GameObject*> result;
    auto span = GetEntities<T>();
    result.reserve(span.size());
    for (EntityID id : span)
        if (auto* go = GetGameObject(id)) {
            result.push_back(go);
        }
    return result;
}

template<typename... Ts>
SceneView<Ts...> Scene::View() {
    return SceneView<Ts...>(*this);
}

template<typename T>
T& Scene::AddComponent(EntityID id, T component) {
    assert(IsValid(id));
    GetArray<T>().Add(id, std::move(component));
    return GetArray<T>().Get(id);
}

template<typename T>
T* Scene::GetComponent(EntityID id) {
    if (!IsValid(id)) {
        return nullptr;
    }
    auto& arr = GetArray<T>();
    return arr.Has(id) ? &arr.Get(id) : nullptr;
}

template<typename T>
bool Scene::HasComponent(EntityID id) const {
    if (!IsValid(id)) {
        return false;
    }
    return GetArray<T>().Has(id);
}

template<typename T>
void Scene::RemoveComponent(EntityID id) {
    // Component を配列から外すと誰がハンドルを持っていたか辿れなくなるため、GPU リソースの解放はここで済ませる (放置すると定数バッファ/頂点バッファが残り続ける)。
    T* component = GetComponent<T>(id);
    if (!component) {
        return;
    }
    ReleaseComponentGpuResources(*this, id, *component);
    GetArray<T>().Remove(id);
}

template<typename T>
std::vector<T*> Scene::GetComponents() {
    auto data = GetArray<T>().Data();
    std::vector<T*> result;
    result.reserve(data.size());
    for (auto& component : data) {
        result.push_back(&component);
    }
    return result;
}

template<typename T>
std::vector<const T*> Scene::GetComponents() const {
    auto data = GetArray<T>().Data();
    std::vector<const T*> result;
    result.reserve(data.size());
    for (const auto& component : data) {
        result.push_back(&component);
    }
    return result;
}

template<typename T>
std::span<const EntityID> Scene::GetEntities() const {
    return GetArray<T>().Entities();
}

/// @note Scene の完全型を参照する GameObject のテンプレート定義。

template<typename T>
T& GameObject::AddComponent(T component) {
    assert(m_scene && "GameObject is not attached to a Scene");
    return m_scene->AddComponent<T>(m_id, std::move(component));
}

template<typename T>
T* GameObject::GetComponent() {
    if (!m_scene) {
        return nullptr;
    }
    return m_scene->GetComponent<T>(m_id);
}

template<typename T>
void GameObject::RemoveComponent() {
    if (m_scene) {
        m_scene->RemoveComponent<T>(m_id);
    }
}

template<typename T>
T* GameObject::GetScript() {
    auto* sc = GetComponent<ScriptComponent>();
    if (!sc) {
        return nullptr;
    }
    for (auto& entry : sc->scripts) {
        if (!entry.script) {
            continue;
        }
        // 名前一致でなく FbzzAsType で判定し、基底型・インターフェースでも `GetScript<T>()` で引けるようにする。多重継承でも調整済みの番地を返すため、正しい部分オブジェクトを指す。
        if (void* found = entry.script->FbzzAsType(T::TYPE_NAME)) {
            return static_cast<T*>(found);
        }
    }
    return nullptr;
}

template<typename T>
std::vector<GameObject*> GameObject::FindObjectsOfType() {
    // TODO Application::Get().GetSceneManager().GetActive() を利用できるようになったら実装する。
    return {};
}

/// @note Script.hpp との循環依存を避け、GameObject の完全型を参照できる位置で定義する。
template<typename T>
T* Script::GetComponent() const
{
    return m_gameObject ? m_gameObject->GetComponent<T>() : nullptr;
}

template<typename T>
GameObject* ScriptSceneProxy::FindObjectOfType(bool includeInactive) const
{
    if (!script || !script->m_scene) {
        return nullptr;
    }
    auto objects = FindObjectsOfType<T>(includeInactive);
    return objects.empty() ? nullptr : objects.front();
}

template<typename T>
std::vector<GameObject*> ScriptSceneProxy::FindObjectsOfType(bool includeInactive) const
{
    if (!script || !script->m_scene) {
        return {};
    }
    // Script 派生型は ECS に登録されていないため GameObject を全走査し `GetScript<T>()` で探す。Component 型は `Scene::FindObjectsOfType<T>()` (ECS) に委譲する。
    // Script 派生型とその型情報を公開する基底は `FbzzAsType` で引ける型として扱う。
    if constexpr (detail::kIsScriptQueryable<T>) {
        std::vector<GameObject*> result;
        for (auto& go : script->m_scene->GameObjects())
            if ((includeInactive || go.activeInHierarchy()) && go.template GetScript<T>()) {
                result.push_back(&go);
            }
        return result;
    } else {
        auto result = script->m_scene->FindObjectsOfType<T>();
        if (!includeInactive) {
            std::erase_if(result, [](const GameObject* go) { return !go->activeInHierarchy(); });
        }
        return result;
    }
}

template<typename T>
T* ScriptSceneProxy::GetScript() const
{
    return script && script->m_gameObject ? script->m_gameObject->GetScript<T>() : nullptr;
}

template<typename T>
T* ScriptSceneProxy::GetScript(GameObject& go) const
{
    return go.GetScript<T>();
}

template<typename T>
T* ScriptSceneProxy::GetScript(GameObject* go) const
{
    return go ? go->GetScript<T>() : nullptr;
}

template<typename T>
T* ScriptSceneProxy::GetScript(EntityID id) const
{
    if (!script || !script->m_scene) {
        return nullptr;
    }
    auto* go = script->m_scene->GetGameObject(id);
    return go ? go->GetScript<T>() : nullptr;
}

template<typename T>
T* ScriptSceneProxy::GetComponent() const
{
    return (script && script->m_gameObject)
        ? script->m_gameObject->GetComponent<T>() : nullptr;
}

template<typename T>
T* ScriptSceneProxy::GetComponent(GameObject& go) const
{
    return go.GetComponent<T>();
}

template<typename T>
T* ScriptSceneProxy::GetComponent(GameObject* go) const
{
    return go ? go->GetComponent<T>() : nullptr;
}

template<typename T>
T& ScriptSceneProxy::RequireComponent() const
{
    auto* component = GetComponent<T>();
    assert(component && "Required component is missing");
    return *component;
}

}
