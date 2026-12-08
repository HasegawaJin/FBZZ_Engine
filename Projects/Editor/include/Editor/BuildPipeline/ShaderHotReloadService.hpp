/// @file    ShaderHotReloadService.hpp
/// @brief   HLSL ソースの変更を監視し、差分コンパイルと実行中のシェーダー再読み込みを進める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/BuildPipeline/Compiler.hpp>
#include <Editor/EditorContext.hpp>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>

namespace fbzz::editor {

/// @brief プロジェクトの Assets/Shaders を監視し、変更を 500 ms まとめてから compile_shaders.ps1 を非同期に走らせ、成功したら ResourceManager のシェーダーを読み直す。
/// @note EditorApp が所有する。Editor の状態 (EditorContext) は呼び出しのたびに受け取り、このクラスは保持しない。
class ShaderHotReloadService {
public:
    /// @brief プロジェクトを開いた直後に、監視先のシェーダーツリーとコンパイルスクリプトを決め直す。
    /// @note 実行中のコンパイルは中断し、前のプロジェクトの検知結果は捨てる。共有 SDK 側へ解決された場合は監視も再コンパイルも行わない。
    /// @param[in,out] ctx hlslSourceDir を更新し、buildConsole へ中断を通知する。
    void OnProjectOpened(EditorContext& ctx);
    /// @brief 保留中のコンパイルの開始、実行中コンパイルの進行、完了後の再読み込みを進める。毎フレーム、シーン監視より先に呼ぶ。
    /// @param[in,out] ctx hotReload* の表示状態を更新する。buildConsole と packageBuild と resources を借りる。
    void TickCompile(EditorContext& ctx);
    /// @brief ソースツリーの指紋を一定間隔で非同期に取り、変化があればデバウンス付きでコンパイルを予約する。
    /// @param[in,out] ctx packageBuild と playMode を見て、配布ビルド中や Play 中は何もしない。
    void PollSources(EditorContext& ctx);
    /// @return コンパイルの予約または実行中なら true。C# ビルドや配布ビルドが競合を避けるために見る。
    [[nodiscard]] bool IsBusy() const { return m_compilePending || m_compiler.GetState() == Compiler::State::Building; }
    /// @return 実行中のコンパイルがあれば true (予約中は含まない)。
    [[nodiscard]] bool IsCompiling() const { return m_compiler.GetState() == Compiler::State::Building; }

    /// @brief HLSL/HLSLI と統合スクリプトのパス・更新時刻・サイズから決定的なツリー指紋を作る。
    /// @note 追加・更新・削除・改名を 1 つの比較で検知する。compiled と compiled_dx12 は監視対象から除く。
    /// @param[in] root 走査するシェーダーツリーのルート。
    /// @return 指紋。対象ファイルが 1 つも無ければ 0。
    [[nodiscard]] static std::uint64_t ComputeSourceFingerprint(const std::filesystem::path& root);
    /// @brief 再コンパイル結果を renderer の実際の読込先 (カレントディレクトリ下の Assets/shaders) へ同期する。
    /// @param[in] sourceDir コンパイル結果を持つシェーダーツリーのルート。
    /// @return 1 つでも同期できたら true。
    [[nodiscard]] static bool SyncCompiledToRuntimeAssets(const std::filesystem::path& sourceDir);

private:
    void SetHotReloadState(EditorContext& ctx, EditorContext::HotReloadState state, const std::string& msg = "");

    std::filesystem::path    m_sourceDir; ///< プロジェクト側の Assets/Shaders。監視不可なら空。
    std::filesystem::path    m_compileScript; ///< プロジェクトまたは SDK の compile_shaders.ps1。
    Compiler                 m_compiler; ///< HLSL ビルドの子プロセスと出力を管理する。
    bool                     m_compilePending = false; ///< 変更検知からコンパイル開始までの間に保留している HLSL 更新。
    float                    m_debounceTimer = 0.0f; ///< 連続する HLSL 変更をまとめるための待機時間 [s]。
    float                    m_dirtyPollTimer = 0.0f; ///< HLSL ツリー監視を毎フレーム走らせないための間隔管理 [s]。
    std::future<std::uint64_t> m_sourceScan; ///< 走査は最大 1 件。worker はパスのコピーだけを読み、Editor の状態には触れない。
    std::uint64_t            m_sourceFingerprint = 0; ///< HLSL ソースツリーの内容フィンガープリント。前回値との差分でホットリロードを判定する。
};

} // namespace fbzz::editor
