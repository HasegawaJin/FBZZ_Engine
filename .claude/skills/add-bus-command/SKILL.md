---
name: add-bus-command
description: FBZZ Editor の AI Command Bus (MCP から Editor を操作する口) に Query / Command を 1 つ足す手順。「AI から〇〇できるようにして」「MCP ツールを追加」「editor bus に型を足す」のときに使う。編集操作は Operator を足して薄い口を 1 行、照会はハンドラー、型名一覧は C++ の登録から生成する。
---

# Command Bus に型を足す

**操作の定義は Operator が持つ。** バスは引数を読んで Operator を呼ぶ薄い口で、編集の実体 (検証・command の組み立て・Undo) をハンドラーに書かない。まず次のどれかを決める。

| 足すもの | 足す先 |
| --- | --- |
| Editor の状態を変える操作 (メニュー / ホットキー / パレットにも出るもの) | **Operator** (`Projects/Editor/src/Op/`)。`editor_op_invoke` で AI からも呼べる。専用のバス型が要るのは、MCP ツールに専用の引数名・結果の形を持たせたいときだけ → 手順 A |
| AI にだけ要る読み取り・構造化された結果 | バスの **Query** → 手順 B |
| 副作用が Undo に載らず Operator の概念に収まらない照会付きの実行 (Play の開始・ビルド等) | 既存の Operator があればそれを呼ぶ **Command** → 手順 B (直接実行) |

## A. 編集操作を Operator で足し、バスは薄い口にする

1. **Operator を足す** (`Projects/Editor/src/Op/<領域>/…Operators.cpp`)。
   - 引数は `OpParam` で宣言する (型・必須・`enumValues`・`hasRange`)。型検査は `ReadOpArg`、範囲・列挙は `ValidateArgs` が登録簿の入口で行うので、exec に書き写さない。
   - Undo 可能にするなら `deferredApply = true` を宣言し、exec は **適用前の** command を `result.command` に載せて `result.commandApplied = false` を返す。適用はレジストリ (UI は `Invoke`) とバス (`Build` の結果を `UndoStack::Execute`) が行う。履歴の名前は `c.source == OpInvocationSource::AUTOMATION` のとき `AI: ` を付ける。
   - 登録関数を `OperatorGroups.hpp` に宣言し、`RegisterBuiltinOperators` (`BuiltinOperators.cpp`) からの呼び出し連鎖に足す。
2. **バスの口を 1 行足す** (その領域の `Projects/Editor/src/Ai/Bus/<領域>Handlers.cpp`)。
   - 領域の対応表 (`constexpr OperatorBinding XXX_BINDINGS[]`) に 1 件: `{バス型, Operator ID, 引数の対応, Operator の登録関数}`。引数の対応は `{payload のキー, Operator の引数名}` の配列。表で書けない payload (配列の展開・既定値の補完) は `readArguments` に関数を渡す。
   - Undo 可能な型は `AddOperatorBuilders(table, XXX_BINDINGS)`、Undo を残さない直接実行は `AddOperatorCommands(table, XXX_BINDINGS)` で `Register<領域>Handlers` から登録する (`OperatorBacked.hpp`)。
   - 登録関数は、登録簿が結線されていない文脈 (テスト・起動途中) でバス専用の登録簿を作るのにも使う。エディター本体と同じ関数を渡す。
   - 変化なしを `NO_CHANGE` にしたいときは `noChangeMessage` を付ける。作った対象の id を応答に返す型は `returnsCreatedId = true` にし、Operator は `data["createdId"]` に載せる (適用前に分かる副作用は `data["detail"]`)。
   - バスは対象 (NodeId) を必ず明示させる。Operator の「省略すると選択中」は暗黙に使わない (対応表の処理が `NODE_NOT_FOUND` にする)。
3. 契約と MCP ツール → 手順 C。

## B. Query / 直接実行 Command のハンドラー (`Projects/Editor/src/Ai/Bus/<領域>Handlers.cpp`)

- 無名 namespace に `OpResult DoXxx(BusCall& call)` を書く。成功は `OkJson(json)`、失敗は `OpResult::Err("CODE", "説明")`。結果型は Operator と同じ `OpResult` 1 つ。
- 同じファイルの `Register<領域>Handlers` に 1 行:
  - 副作用なし → `table.AddQuery("area.name", DoXxx);`
  - 直接実行 (dryRun は自分で扱う) → `table.AddCommand("area.name", DoXxx);`
- 守ること: `ctx.activeScene` 等は nullptr がありうる (Play 中の遷移)。必ず `OpResult::Err("NO_SCENE", ...)` を返す。dryRun では何も変えない。
- 他の Operator や service が既に持つ処理を書き写さない (呼ぶ)。照会が Operator の Query (`kind = Query`) に収まるなら、バス型を足さず `editor_op_query` を使う。
- 共有の補助は `Bus/BusInternal.hpp` (StringField / ReadVec3 / DryRunPreview …)。パス解決は `Op/Asset/ProjectFileResolve.hpp` の `ResolveProjectFile`、payload の引数写しは `Bus/PayloadArgs.hpp`。
- 新しい領域ファイルを作ったら `BusInternal.hpp` に `Register…` を宣言し、`EditorBusDispatcher` のコンストラクタで呼ぶ (自己登録の静的初期化子は STATIC ライブラリで捨てられるので使わない)。

## C. 契約と MCP ツール

1. **型名一覧は生成物。** C++ の登録を足したら、`FBZZ_UPDATE_BUS_CONTRACT=1` を付けて `BusContractGenerationTest` を実行し、`Projects/EditorMcp/src/generated/busRegistry.generated.ts` を再生成してコミットする (手で書かない。古いままだと同じテストが落ちる)。
2. **引数の契約 (手書き)** `Projects/EditorMcp/src/editorContracts.ts`: `EditorQuery` / `EditorCommand` の型の union に 1 行、対応する zod スキーマに 1 行。型名は C++ と一字一句同じ。生成物と食い違うと `BUS_CONTRACT_MATCHES_REGISTRY` が tsc で落ちる。
3. **MCP ツール** `Projects/EditorMcp/src/Tools/<領域>Tools.ts`: Query は `RegisterQueryTools`、Command は `RegisterCommandTools` (`run(...)` が権限と dryRun を処理する)。description に «いつ使うか・前提・次に呼ぶツール» を書く。非同期なら poll 先を書く。ツール名は既存と衝突しないこと (起動時に `already registered` で落ちる)。

## D. テスト

- `Projects/Tests/Editor/Auto/Ai/Bus/EditorBusDispatcherTests.cpp` の全型走査 (シーン無し・空シーン・dryRun で落ちないこと) は登録から自動で拾う。
- 薄い口なら、バスと Operator の両方から同じ要求を行い状態・履歴が一致することを `OperatorBackedBusTests.cpp` に足す。
- 振る舞いのテストが要るなら同じディレクトリに `TEST_F` で足し、`Projects/Tests/CMakeLists.txt` に登録する。

## E. 検証

```
powershell -NoProfile -ExecutionPolicy Bypass -File Tools/AgentBuild.ps1 check Projects/Editor/src/Ai/Bus/<領域>Handlers.cpp -Preset release
cd Projects/EditorMcp && npm test
```

C++ のテストは `verify-cpp` スキルの手順で `FBZZTestsEditorAuto` を回す (`-Filter "EditorBusDispatcher|BusContractParity|BusContractGeneration|OperatorBackedBus"`)。
