/// @file    PrefabInstantiate.hpp
/// @brief   .prefab / .vfx を GameObject 階層として展開する読み取り専用の生成経路。
/// @author  Hasegawa Jin
/// @date    2026-08-26
/// @note 生成経路はもと Editor (PrefabSerializer) にしか無く、スタンドアロンでは
/// @note Script::InstantiatePrefab のコールバック未設定で PrefabPool::Spawn が必ず失敗していた。
/// @note 保存・Apply・Revert・差分算出はオーサリング操作なので Editor に残る。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <toml++/toml.hpp>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::scene {

class Scene;
struct PrefabInstantiationContext;

/// @note 同一 main thread の連続生成だけで使い、スコープ終了時に準備済み定義を解放する。
/// @note Script の復元 callback がある定義では、名前と既存実体の索引を生成ごとに取り直す。
/// @pre 呼び出し間に Scene の名前・構造を変える場合、先に DisableSceneCache を呼ぶこと。
class PrefabInstantiationBatch final {
public:
    /// @brief 対象 Scene に結び付けて準備する。
    /// @param[in,out] scene 生成先の Scene。
    FBZZ_ENGINE_API explicit PrefabInstantiationBatch(Scene& scene);
    /// @brief 準備済みの定義を解放する。
    FBZZ_ENGINE_API ~PrefabInstantiationBatch();
    /// @brief コピーは禁止する。所有物が一意でなくなるため。
    PrefabInstantiationBatch(const PrefabInstantiationBatch&) = delete;
    /// @brief コピー代入は禁止する。所有物が一意でなくなるため。
    PrefabInstantiationBatch& operator=(const PrefabInstantiationBatch&) = delete;
    /// @note 注入 callback などが Scene の名前・構造を変更できる場合、呼び出す直前に使う。
    FBZZ_ENGINE_API void DisableSceneCache();
    /// @note 任意の Scene 変更が可能な callback を通った場合は false。生成後の追加実体の保護に使う。
    [[nodiscard]] FBZZ_ENGINE_API bool CanReuseSceneCache() const;

private:
    std::unique_ptr<PrefabInstantiationContext> m_context; ///< 準備済みのプレファブ定義と名前索引を持つ内部状態。
};

/// @brief GUID と旧パスを共通のアセット解決口でディスク上のパスへ戻す。
/// @return GUID が未登録なら空文字列。
[[nodiscard]] FBZZ_ENGINE_API std::string ResolvePrefabAssetPath(const std::string& reference,
                                                const std::string& projectRoot = {});

/// @brief 解決できる旧パスを GUID 参照へ正規化する。
/// @return .meta を確保できなければ元のパス。
[[nodiscard]] FBZZ_ENGINE_API std::string CanonicalPrefabAssetRef(const std::string& reference);

/// @brief パスヒントに依らない比較キー。解決できるアセットは GUID のみを返す。
[[nodiscard]] FBZZ_ENGINE_API std::string PrefabAssetKey(const std::string& reference);

/// @brief コンポーネント内の内部参照だけを指定の識別子へ振り替える。
/// @note トップレベルの instanceId / parentInstanceId は呼び出し側が扱う。
FBZZ_ENGINE_API void RemapPrefabObjectReferences(toml::table& object,
                                  const std::unordered_map<std::string, std::string>& guidMap);

/// @brief プレファブ定義とインスタンスの差分 1 件。
/// @note path は GO テーブル内のドット区切りパス (例 `transform.position`, `LightComponent.intensity`)。
struct PrefabOverride {
    std::string prefabSourceId; ///< プレファブ側 GO の instanceId (対応キー)
    std::string instanceGuid; ///< インスタンス側 GO の instanceId
    std::string objectName; ///< 表示用 (インスタンス側の名前)
    std::string path; ///< 差分のあったプロパティパス
    std::string prefabValue; ///< 表示用の元値
    std::string instanceValue; ///< 表示用の現在値
};

/// @brief 1 インスタンス階層ぶんの差分と、パッチ適用に必要な現在値のスナップショット。
struct PrefabOverrideSet {
    std::string prefabAssetPath; ///< GUID 参照。旧パスも読み取る。
    std::vector<PrefabOverride> entries; ///< 差分の一覧。
    bool hasStructuralOverrides = false; ///< 子の追加・削除・親変更は自動更新で失わないよう拒否する。
    /// @brief prefabSourceId → そのインスタンス GO の現在のシリアライズ表現。
    /// @note entries は「どのパスが違うか」しか持たないため、値の書き戻しはここから引く。
    std::unordered_map<std::string, toml::table> instanceTables;

    /// @brief 差分もなく構造の変更もないか返す。
    [[nodiscard]] bool Empty() const { return entries.empty() && !hasStructuralOverrides; }
};

/// @brief ドット区切りパスで node を引く。
/// @return 見つからなければ nullptr。
[[nodiscard]] FBZZ_ENGINE_API const toml::node* FindNodeAtPath(const toml::table& table, const std::string& path);

/// @brief ドット区切りパスへ node を書き込む。
/// @return 途中のテーブルが無い場合は作らず false。
FBZZ_ENGINE_API bool SetNodeAtPath(toml::table& table, const std::string& path, const toml::node& value);

/// @brief 差分で取り除いたコンポーネントまたはプロパティを削除する。
FBZZ_ENGINE_API bool RemoveNodeAtPath(toml::table& table, const std::string& path);

/// @brief 差し替え後の実体へ、シーンに残る非所有参照を振り替える。
/// @note 削除された対象は EntityID::INVALID へ振り替える。
FBZZ_ENGINE_API void RemapScenePrefabEntityReferences(Scene& scene,
                                       const std::vector<std::pair<EntityID, EntityID>>& replacements);

/// @brief 通常の追記で復元されないコンポーネントだけを補完し、一時 Scene の参照を振り替える。
FBZZ_ENGINE_API void CopyPreparedPrefabComponents(Scene& source, Scene& destination,
                                    const std::vector<std::pair<EntityID, EntityID>>& replacements);

/// @brief 複製 forest 内だけを型付き参照として再対応し、外部参照を Scene 間で安全に扱う。
/// @note 同一 Scene の範囲外参照は保持し、別 Scene の範囲外参照は ObjectReference の GUID を残して EntityID を失効させる。
FBZZ_ENGINE_API void RemapCopiedObjectReferences(Scene& source, Scene& destination,
                                 const std::vector<std::pair<EntityID, EntityID>>& replacements,
                                 std::span<const EntityID> copiedOwners);

/// @brief プレファブアセットを展開してシーンへ追加する。
/// @param[in] path 絶対パスまたはプロジェクトルートからのパス。拡張子が無ければ .prefab を補う。
/// @param[in] overrides 渡すと展開後に該当プロパティだけをその値で上書きする (個別調整を保ったまま作り直す用)。
/// @param[in] preserveGuids プレファブ側 instanceId → 生成後に名乗らせたい instanceId。Revert/Apply の作り直し経路で使う。
/// @note GPU が無い場合はデータだけを復元する。既存実体の差し替えは ReplacePrefabInstanceAsset を使う。
/// @note 渡した guid が既にシーンで使われていないことは呼び出し側の責任。表に無い分は新規採番する。
FBZZ_ENGINE_API bool InstantiatePrefabAsset(Scene& scene,
                            const std::string& path,
                            std::vector<EntityID>& outRootEntities,
                            const PrefabOverrideSet* overrides = nullptr,
                            const std::unordered_map<std::string, std::string>* preserveGuids = nullptr);

/// @brief 新しい階層を検証・追加した後に旧階層を差し替える。
/// @return 読み込み・構造・容量の不備なら false。旧階層は変更しない。
/// @note 単一ルートのアセットと両階層を同時に保持できる空き容量が必要。旧 EntityID は無効になり、保存対象のシーン内参照は新 EntityID へ移す。
/// @see Docs/design/prefab-safety.md
FBZZ_ENGINE_API bool ReplacePrefabInstanceAsset(Scene& scene,
                                 EntityID rootEntity,
                                 const std::string& reference,
                                 std::vector<EntityID>& outRootEntities,
                                 const PrefabOverrideSet* overrides = nullptr);

/// @brief レビュー済みのメモリ上の文書と、その元になった実際のテンプレート基準。
struct ReviewedPrefabDocument {
    const toml::table& document; ///< 置き換えに使う階層の文書。安定したソース ID を持つ単一ルート。
    const std::string& sourceSnapshot; ///< document 内のローカル上書きを含まない、実際のテンプレート基準。
};

/// @brief レビュー済みのメモリ上の階層を、アセットと同じ準備、追加、参照再割り当て、破棄のトランザクションで置き換える。
/// @note reviewed.sourceSnapshot は reviewed.document 内のローカル上書きを含まない、実際のテンプレート基準。
/// @note preserveGuids にインスタンス固有のキーを含め、保持するローカル個体の保存 ID を保つ。
/// @pre reviewed.document は安定したソース ID を持つ単一ルート。公開前に呼び出し側でレビュー結果とソースを再検証する。
FBZZ_ENGINE_API bool ReplacePrefabInstanceDocument(Scene& scene,
                                    EntityID rootEntity,
                                    const std::string& reference,
                                    const ReviewedPrefabDocument& reviewed,
                                    const std::unordered_map<std::string, std::string>& preserveGuids,
                                    std::vector<EntityID>& outRootEntities);

}
