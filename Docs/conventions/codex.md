<!-- @file    codex.md -->
<!-- @brief   Codex のプロジェクト設定と FBZZ Engine の検証手順。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-04 -->
# FBZZ Engine を Codex で開発する

Codex は [AGENTS.md](../../AGENTS.md) を読み、Claude Code と同じ `AgentLint`、`AgentBuild.ps1`、Editor MCP を使う。目的に近い実装とテストは [ソースの読み順](../source-reading-guide.md) から探す。

## ローカル Codex の設定

1. Node.js 24.10 以降を用意する。Editor MCP のビルド方法は [Editor MCP の README](../../Projects/EditorMcp/README.md#前提とビルド) を参照する。
2. Editor の **AI 設定 → Codex → Codex の MCP 設定をコピー** で、現在の Editor 用の接続設定を取得できる。その設定をリポジトリの `.codex/config.toml` に追加し、Codex で信頼済みプロジェクトとして開く。既存の `fbzz_editor` 接続がある場合はその登録を使う。
3. `/hooks` を使える Codex では、AgentLint のコマンドを確認してフックを有効にする。新しいセッションで `editor_get_state` と `authoring.context` の応答を確認する。

編集フックも使う場合は `hooks.PostToolUse` を追加する。下の設定例を使う場合はクローン先に合わせて該当するパスを置き換える。

```toml
[mcp_servers.fbzz_editor]
command = "node"
args = ["K:/FBZZ_Engine/Projects/EditorMcp/dist/stdio.js"]
env_vars = ["FBZZ_EDITOR_PIPE"]

[mcp_servers.fbzz_editor.env]
FBZZ_MCP_PERMISSION = "read"

[[hooks.PostToolUse]]
matcher = "^apply_patch$"

[[hooks.PostToolUse.hooks]]
type = "command"
command = 'node "K:/FBZZ_Engine/Projects/DevTools/AgentLint/lint.mjs" --codex-hook'
timeout = 30
statusMessage = "FBZZ Engine の変更を検査"
```

- `read` では状態照会・ログ・画像・既存の Playtest 結果を取得できる。`dry-run` は対応操作の引数と実行条件の確認に使う。実際の変更や Playtest の開始が必要な作業では、対象 Editor を照合してから `write` に設定する。
- `FBZZ_EDITOR_PIPE` を省略すると `\\.\pipe\FBZZEditorCommandBus` に接続する。Editor が見つからない場合は対象 Editor の **AI Settings** で Command Bus が有効かとパイプ名を確認し、別名で起動した Editor には同じ `FBZZ_EDITOR_PIPE` を渡す。
- 編集フックは `apply_patch` が触れたファイルを検査し、増えた指摘だけを返す。フックの指摘後も編集結果はファイルに残る。フックのない環境やシェル経由の編集は `node Projects/DevTools/AgentLint/lint.mjs <ファイル...>` で確認する。

[Codex の設定](https://developers.openai.com/codex/config-basic) · [MCP](https://developers.openai.com/codex/mcp) · [フック](https://developers.openai.com/codex/hooks)

## 作業別の検証

| 作業 | 確認手順 |
| --- | --- |
| C++ | 機能や不具合に対応するテストを先に確認する。`AgentBuild.ps1` の `check`、`tidy`、`build`、`test` に `-Preset release` を渡す。対象構成と `RESULT` 行のログを確認する。詳細は [ビルド・テストの規約](project-workflows.md#verification)。 |
| HLSL | [アセット規約](project-workflows.md#assets)に従ってシェーダーの全コピーを確認する。対応するシェーダーテストと Editor のキャプチャで変更を検証する。 |
| C# スクリプト | `script_api_catalog` で公開 API を確認し、`csharp_analyze` で診断する。`build_run(target="managed")` の要求 ID を `build_get_status` に渡して `applied` を確認する。詳細は [AI 向けの制作手順](../design/ai-script-workflow.md)。 |
| Scene / Editor | `editor_op_query(id="authoring.context")` で接続先と SDK、`editor_get_state` で Play 状態を確認する。`editor_op_list` で操作の引数を調べ、変更の前後を `scene_validate`、`viewport_capture` などで観測する。Playtest は `scenario_run` 後に `scenario_status` で今回の実行結果を読む。詳細は [Playtest と検証](../design/ai-verification-loop.md)。 |
