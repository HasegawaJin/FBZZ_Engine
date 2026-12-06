@AGENTS.md

- リファレンスは実装のコメントにも記載する。参考にした論文・公式仕様・公式ドキュメントの URL と題名・節名を、対応する数式・アルゴリズム・API 契約の直近に `/// @see <URL>` で残す。設計文書や作業報告だけへの記載で済ませない。

## Claude Code での作業

- まず検索で場所を特定し、読むのは関連範囲だけ。独立した調査は並行呼び出しでまとめる
- 局所修正は Write ではなく Edit。**圧縮された読み取り結果を `old_string` にしない** (非圧縮で読み直す)
- 実装の入口は [README のフォルダ構成](README.md#フォルダ構成)、C# ゲームスクリプトの契約は `Docs/csharp-start.md` と `Docs/design/csharp-authoring.md` を参照する
- C++ を変えたら `AGENTS.md` の Release 検証手順に従い、`Tools/AgentBuild.ps1 check <files> -Preset release` でコンパイルを通してから報告する。`cmake` / `msbuild` を直接叩かない。実行中の DLL がロックされて Editor の再起動が必要な場合はユーザーに依頼する
- `AgentBuild.ps1` はサブエージェントや `run_in_background` で並べない。前の `RESULT` 行を読んでから次を出す。`RESULT busy` が出たら Monitor で `cl.exe` / `MSBuild.exe` / `cmake.exe` が消えるのを待つか、ユーザーに確かめる (`taskkill` しない)
- 編集のたびに PostToolUse フック (`Projects/DevTools/AgentLint/lint.mjs --hook`) が規約違反を返す。ERROR は直してから先へ進む
- 手順の決まった作業は `.claude/skills/` (スクリプト追加・プロキシ追加・バス型追加・Playtest) を使う
- 公開 API を調べるときはヘッダーより先に `build/docs/api/<Module>/<Header>.md` (索引 `build/docs/api/index.md`) を読む。無ければ `doxygen Docs/Doxyfile` → `python Projects/DevTools/ApiReference/ApiReference.py` で生成。コメント規約は `Docs/conventions/comments.md`
