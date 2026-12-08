/// @file    ScriptProfiler.hpp
/// @brief   スクリプト別計測と世代を所有する診断 snapshot。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <Engine/Api.hpp>

#include <Core/Profiler/Profiler.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/Scripting/ScriptCallbackKind.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::scene {

class Script;
class Scene;
enum class ScriptProfileMode : uint8_t { EDIT, PLAY };

struct ScriptProfileContext {
    uint64_t executionContextId = 0; ///< スクリプトの実行文脈を識別する ID。
    uint64_t runtimeEpoch = 0; ///< ランタイムの世代番号。
    uint64_t sceneGeneration = 0; ///< シーンの世代番号。
    uint64_t dllGeneration = 0; ///< ゲーム DLL のロード世代番号。
    ScriptProfileMode mode = ScriptProfileMode::EDIT; ///< 文脈が編集中か再生中か。
};

struct ScriptProfileDescriptor {
    uint64_t sampleKey = 0; ///< 計測サンプルを識別するキー。
    uint64_t executionContextId = 0; ///< 所属する実行文脈の ID。
    uint64_t typeId = 0; ///< スクリプト型の ID。
    ScriptCallbackKind callbackKind = ScriptCallbackKind::UNKNOWN; ///< 計測したコールバックの種別。
    EntityID objectEntity; ///< スクリプトを持つエンティティ。
    std::string inspectionId; ///< スクリプトの検査用 ID。
    std::string instanceId; ///< ゲームオブジェクトのインスタンス ID。
    std::string objectName; ///< ゲームオブジェクトの名前。
    std::string typeName; ///< スクリプト型の名前。
    std::string callbackLabel; ///< コールバックの表示名。
};

struct ScriptProfileSnapshot : profiler::ProfileSnapshot {
    bool transitionFrame = false; ///< 文脈の切り替えがあったフレームか。
    std::vector<ScriptProfileContext> contexts; ///< このスナップショットに含まれる実行文脈。
    std::vector<ScriptProfileDescriptor> descriptors; ///< サンプルの説明情報。
};

/// @note 両 checkpoint は自身の Script token を含む境界。Recover は子だけを中断する。
struct ScriptProfileInvocation {
    profiler::ProfileToken token; ///< 計測の開始を示すトークン。
    profiler::ProfileCheckpoint scriptCheckpoint; ///< スクリプト側の計測の境界。
    profiler::ProfilerCheckpoint performanceCheckpoint; ///< パフォーマンス計測側の境界。
};

/// @pre 全操作は main thread。Script と Scene のレイアウトには profiler 状態を追加しない。
class ScriptProfiler {
public:
    /// @brief スクリプトの計測を記録中か。
    FBZZ_ENGINE_API static bool IsRecording();
    /// @brief 記録の開始または停止を要求する。次のフレーム境界で反映する。
    /// @param[in] recording true なら開始、false なら停止。
    FBZZ_ENGINE_API static void RequestRecording(bool recording);
    /// @brief 蓄積した計測を消すことを要求する。
    FBZZ_ENGINE_API static void RequestClear();
    /// @brief フレームの計測を始める。
    /// @param[in] applicationFrameSerial アプリケーションフレームの通し番号。
    /// @param[in] frameStartMs フレーム開始の時刻 [ms]。
    FBZZ_ENGINE_API static void BeginFrame(uint64_t applicationFrameSerial, double frameStartMs);
    /// @brief フレームの計測を終え、結果を確定する。
    FBZZ_ENGINE_API static void EndFrame();
    /// @brief 最後に確定した計測結果を返す。次の EndFrame まで有効。
    FBZZ_ENGINE_API static const ScriptProfileSnapshot& GetSnapshot();
    /// @brief スクリプトのコールバック 1 回の計測を始める。
    /// @param[in] script 呼び出されるスクリプト。
    /// @param[in] kind コールバックの種別。
    /// @param[in] label 表示名。
    /// @return EndInvocation へ渡す計測の識別情報。
    FBZZ_ENGINE_API static ScriptProfileInvocation BeginInvocation(const Script& script, ScriptCallbackKind kind, const char* label);
    /// @brief コールバック 1 回の計測を終える。
    /// @param[in] invocation BeginInvocation が返した識別情報。
    /// @param[in] succeeded 例外なく終えたか。
    /// @note callback 後に対象を参照せず、token だけで区間と障害を確定する。
    FBZZ_ENGINE_API static void EndInvocation(ScriptProfileInvocation invocation, bool succeeded);
    /// @brief コールバック種別の表示名を返す。
    /// @param[in] kind 種別。
    FBZZ_ENGINE_API static const char* GetCallbackName(ScriptCallbackKind kind);
    /// @brief モードの表示名を返す。
    /// @param[in] mode モード。
    FBZZ_ENGINE_API static const char* GetModeName(ScriptProfileMode mode);
    /// @brief ランタイムの世代番号を進める。
    /// @param[in] advanceDllGeneration true ならゲーム DLL の世代番号も進める。
    /// @note プロジェクト切替と実体再生成を伴う DLL 更新試行で呼ぶ。rollback も旧 epoch へ戻さない。
    FBZZ_ENGINE_API static void AdvanceRuntimeEpoch(bool advanceDllGeneration = false);
    /// @brief ランタイムの世代番号を返す。
    FBZZ_ENGINE_API static uint64_t GetRuntimeEpoch();
    /// @brief ゲーム DLL のロード世代番号を返す。
    FBZZ_ENGINE_API static uint64_t GetDllGeneration();
    /// @brief 編集中か再生中かを設定する。
    /// @param[in] inPlayMode true なら再生中。
    FBZZ_ENGINE_API static void SetExecutionMode(bool inPlayMode);
    /// @brief 計測の対象とするシーンを登録する。
    /// @param[in] scene 対象のシーン。
    FBZZ_ENGINE_API static void ObserveScene(const Scene& scene);
    /// @brief スクリプトの実体を寿命表へ登録する。
    /// @param[in] script 対象のスクリプト。
    /// @note 実体の寿命表だけを更新する。無効時に descriptor と名前は解決しない。
    FBZZ_ENGINE_API static void RegisterInstance(const Script& script);
    /// @brief 登録済みの実体の世代やモードが現在と違えば、登録し直す。
    /// @param[in] script 対象のスクリプト。
    FBZZ_ENGINE_API static void RebindInstance(const Script& script);
    /// @brief 実体を寿命表から外す。
    /// @param[in] script 対象のスクリプト。
    FBZZ_ENGINE_API static void ForgetInstance(const Script& script);
    /// @brief 計測の説明情報から現在のスクリプトを引く。
    /// @param[in] scene 探索するシーン。
    /// @param[in] descriptor 引く対象の説明情報。
    /// @param[in] context 説明情報を記録したときの文脈。
    /// @return 全世代と UUID/Entity/InspectionId が一致する現在の対象。無ければ nullptr。
    FBZZ_ENGINE_API static Script* ResolveTarget(Scene& scene, const ScriptProfileDescriptor& descriptor, const ScriptProfileContext& context);
};

} // namespace fbzz::scene
