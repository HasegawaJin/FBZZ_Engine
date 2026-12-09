/// @file    SceneManager.hpp
/// @brief   シーン遷移とアクティブ Scene 管理。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note LoadScene 要求を保持し、フレーム境界で安全に切り替える。
/// @note Scene の所有は manager が持ち、利用側は非所有参照で扱う。
#pragma once
#include <Engine/Api.hpp>
#include "Scene.hpp"
#include "Engine/Asset/Streaming/AssetLeaseSet.hpp"
#include "Engine/Core/Scheduler/SystemScheduler.hpp"
#include <Physics/World/World.hpp>

namespace fbzz::audio { class AudioManager; }
#include <functional>
#include <memory>
#include <string_view>
#include <string>
#include <unordered_map>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

/// @brief シーン遷移とアクティブ Scene 管理。
class SceneManager {
public:
    /// @brief シーンを持たない状態で作る。
    FBZZ_ENGINE_API SceneManager();

    using SceneFactory = std::function<std::unique_ptr<Scene>()>;

    /// @brief 名前に Scene の生成関数を登録する。
    /// @param[in] name 登録名。
    /// @param[in] factory LoadScene で呼ぶ生成関数。
    FBZZ_ENGINE_API void Register(const std::string& name, SceneFactory factory);

    /// @brief .fbzz ファイルからシーンを登録する。
    /// @param[in] name 登録名。
    /// @param[in] path シーンファイルのパス。
    /// @param[in] resources 読み込み時に使う資源管理。
    /// @note .fbzz ファイルからシーンを登録する。ロードは LoadScene 呼び出し時に行う
    FBZZ_ENGINE_API void RegisterFromFile(const std::string& name, const std::string& path,
                          renderer::ResourceManager& resources);

    /// @brief 次フレームの先頭でシーンを切り替える。未登録の名前なら要求を受け付けず false を返す (エラーはログへ)。
    /// @note 遷移はフェードアウトの後に呼ばれることが多く、失敗を黙って捨てると「暗転したまま何も起きない」形で気付かれずに止まる。
    FBZZ_ENGINE_API bool LoadScene(const std::string& name);

    /// @brief 外部所有 Scene を実行対象にする。
    /// @param[in] scene 外部 Scene。nullptr なら LoadScene で作った Scene へ戻る。
    /// @note 外部所有シーンをバインドする。null を渡すと LoadScene で作成した m_active を使用する
    FBZZ_ENGINE_API void SetScene(Scene* scene);
    /// @brief 描画先の資源管理を設定する。
    /// @param[in] resources ホストの資源管理。
    /// @note ホストが描画先を明示する。別 Manager の生成・破棄で更新先を切り替えない。
    FBZZ_ENGINE_API void SetResourceManager(renderer::ResourceManager* resources);
    /// @brief 設定済みの資源管理を返す。
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceManager* GetResourceManager() const;

    /// @brief 外部所有 Scene と Manager 所有 Scene を両方破棄し、遷移要求も取り消す。
    /// @note 外部 Scene と Manager 所有 Scene の両方に残る Script を同じ操作で破棄する。
    FBZZ_ENGINE_API void ClearScenes();

    /// @brief LoadScene で作った Manager 所有 Scene だけを破棄し、保留中の遷移要求も捨てる。
    /// @note Editor は Stop で外部 Scene へ戻るが、遷移先の Scene は誰も Update しないまま Script ごと生き残る。保留要求も残すと、Stop の次フレームに外部バインドがもう一度外れて編集シーンが動かなくなる。
    FBZZ_ENGINE_API void ReleaseOwnedScene();

    /// @brief 最後に LoadScene で切り替えた登録名を返す。
    /// @note 最後の LoadScene で切り替えた登録名。外部 Scene をバインドし直すと空に戻る。
    [[nodiscard]] const std::string& ActiveSceneName() const { return m_activeName; }

    /// @name シーン単位の先読みと利用権
    /// @see Docs/design/asset-streaming.md «シーン切り替え・停止・復旧»
    /// @{
    /// @brief RegisterFromFile で登録したシーンが参照するテクスチャ・モデル・マテリアルを非同期で読み始める。
    /// @param[in] name 登録名。
    /// @return ファイル登録でない (本文が無い) シーンなら false。
    /// @note 切り替えは待たない。GetScenePrefetchProgress が揃ってから LoadScene すれば同期ロードが起きない。
    FBZZ_ENGINE_API bool PrefetchScene(const std::string& name);
    /// @brief シーン先読みの進み具合を返す。
    /// @param[in] name 登録名。
    [[nodiscard]] FBZZ_ENGINE_API asset::AssetLeaseSet::Progress GetScenePrefetchProgress(const std::string& name) const;
    /// @}

    /// @brief 物理の固定タイムステップ周波数を設定する。
    /// @param[in] hz 周波数 [Hz]。
    /// @note 固定タイムステップの Hz (デフォルト 60)
    FBZZ_ENGINE_API void SetPhysicsHz(int hz);

    /// @brief シミュレーションの実行有無を設定する。
    /// @param[in] simulating false なら EditorOnly の System だけを実行する。
    /// @note false のとき EditorOnly System のみ実行する (エディタ停止中)
    FBZZ_ENGINE_API void SetSimulating(bool simulating);
    /// @brief Play セッションの継続状態を設定する。
    /// @param[in] playing Play 中なら true。
    /// @note Play セッションが続いているか。Pause 中も true のまま (simulating だけ false になる)。
    /// @note 呼ばない場合は simulating と同じ扱いになる (Standalone / プレビュー用途)。
    FBZZ_ENGINE_API void SetPlaying(bool playing);

    /// @brief AudioSystem に渡す AudioManager を設定する。
    /// @param[in] audioManager nullptr なら AudioSystem は実行されない。
    /// @note AudioSystem に渡す AudioManager を設定する（null を渡すと AudioSystem はスキップ）
    FBZZ_ENGINE_API void SetAudioManager(audio::AudioManager* audioManager);

    /// @brief 物理を 1 回だけ進めるかを設定する。
    /// @param[in] singleStep true なら accumulator を無視して 1 回実行する。
    /// @note true のとき accumulator を無視して physics を 1 回だけ実行する (frame step 用)
    FBZZ_ENGINE_API void SetSingleStep(bool singleStep);

    /// @brief PreScript から Cleanup までのフェーズを実行する。
    /// @param[in] dt フレーム時間 [s]。
    /// @param[in,out] world 物理ワールド。
    /// @note Phase::PreScript から Phase::Cleanup までを実行する。
    /// @note RenderSystem はゲームループ側から BeginFrame/EndFrame の間に直接呼ぶこと
    FBZZ_ENGINE_API void Update(float dt, physics::World& world);

    /// @brief LateUpdate フェーズだけを実行する。
    /// @param[in] dt フレーム時間 [s]。
    /// @param[in,out] world 物理ワールド。
    /// @note Phase::LateUpdate だけを実行する。
    FBZZ_ENGINE_API void LateUpdate(float dt, physics::World& world);

    /// @brief 現在実行中の Scene を返す。
    FBZZ_ENGINE_API Scene* GetActive();

    /// @brief 名前で System を取得する。
    /// @param[in] name System 名。
    /// @return 無ければ nullptr。
    /// @note 名前で System インスタンスを取得（エディタ統合用）。
    [[nodiscard]] ISystem* FindSystem(std::string_view name) const {
        return m_scheduler.FindSystem(name);
    }

private:
    /// @brief 外部 Scene を優先して現在の Scene を返す。
    FBZZ_ENGINE_API Scene* CurrentScene() const;
    /// @brief Scheduler へ渡す SystemContext を組む。フレーム時間はここで Time から 1 度だけ写す。
    /// @note System は Time を直接読まず、この写しだけを見る。
    [[nodiscard]] SystemContext MakeSystemContext(Scene& scene, physics::World& world, float dt) const;
    /// @brief System を登録して Scheduler を組み立てる。
    FBZZ_ENGINE_API void BuildScheduler();
    /// @brief シーン本文から参照を拾って利用権の束を作る。既にあれば優先度だけ上げる。
    FBZZ_ENGINE_API bool AcquireSceneLeases(const std::string& name, asset::AssetPriority priority);

    std::unordered_map<std::string, SceneFactory> m_factories; ///< 登録名から Scene 実体を作成するファクトリーの対応表。
    std::unordered_map<std::string, std::string>  m_scenePaths; ///< RegisterFromFile の本文の場所。先読みで参照を拾うのに使う。
    std::unordered_map<std::string, asset::AssetLeaseSet> m_sceneLeases; ///< シーンごとの利用権。切り替えが成功したら旧シーンの束だけを手放す (共有物は他の束が持ち続ける)。
    std::unique_ptr<Scene>                        m_active; ///< 現在実行する Scene を、このマネージャー内で所有する場合の実体。
    std::string                                   m_pendingLoad; ///< 安全な更新境界で読み込む登録シーン名。
    std::string                                   m_activeName; ///< 現在の登録シーンの名前。
    Scene*                                        m_externalScene  = nullptr; ///< ホストが所有し、このマネージャーが実行する Scene の非所有参照。
    uint64_t m_resourceOwner = 0; ///< シーンで使う描画資源管理器の生存期間 ID。
    bool                                          m_simulating     = true; ///< この更新でシミュレーション用システムを進めるか。
    bool                                          m_playing        = false; ///< 一時停止を含め、Play セッションが続いているか。
    uint64_t m_staticBakeValidationScene = 0; ///< 開始前に一度だけstatic bakeを検証し、runtime中の非追従TargetPoint移動を再Bake要求へ変えない。
    bool m_staticBakeValidationSucceeded = true; ///< 対象シーンの静的ベイクの開始時検証を通過したか。
    audio::AudioManager*                          m_audioManager   = nullptr; ///< AudioSystem に渡す音声管理器の非所有参照。

    SystemScheduler m_scheduler; ///< フェーズ順、固定更新、システムの登録を管理するスケジューラー。
};

} // namespace fbzz::scene
