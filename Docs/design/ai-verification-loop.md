<!-- @file    ai-verification-loop.md
@brief   AI による変更・ビルド・実行検証と操作契約の整合確認。
@author  Hasegawa Jin
@date    2026-09-17 -->
# AI 検証ループ

## 目的

AI がエディターを操作する口 (Command Bus / MCP / Operator) は揃った。欠けていたのは、AI が**自分の変更の合否を自分で出す**口。
「変更 → ビルド → プレイ → 絵の確認」を人の手を介さずに一周できるようにする。

| # | 欠けていたもの | 足したもの |
|---|---|---|
| 1 | エンジン C++ をコンパイルできない | `Tools/AgentBuild.ps1` (1 ファイル単位のコンパイル・ターゲットビルド・ctest を file:line で要約) |
| 2 | プレイの合否をコードで判定できない | Playtest シナリオ (`*.playtest.json`) と `PlaytestRunner`。固定 dt のロックステップ・待機・表明・入力の記録/再生 |
| 3 | 絵の回帰を判定できない | `ImageCompare` と基準画像。シナリオの `compareImage` 手順と `visual.compare` |
| 4 | エディターを起動しないと何もできない | `FBZZEditor --batch <scenario>`。窓を出さずにシナリオを回し、終了コードとレポートを返す |
| 5 | 規約が文章のまま | `Projects/DevTools/AgentLint/lint.mjs` を Claude Code の PostToolUse フックに掛ける。複数ファイル手順は `.claude/skills/` |
| 6 | バスが 8000 行の if 連鎖 | 領域ごとのファイルへ分け、型名 → ハンドラーの表で引く。表と MCP 契約の食い違いはテストで落とす |

## 1. AgentBuild

- 検証ログの保存先は `build/agent/`。手動で標準出力・標準エラーを保存する場合もこの配下へ絶対パスで指定し、リポジトリ直下へ `*-console.log` を生成しない。通常は `RESULT` 行の `log=` を使い、ログを重複保存しない。
- **ターミナルからのビルド禁止は «VS 開発者環境を知っているのが `VcBuild.ps1` だけ» が理由。** `AgentBuild.ps1` は同じ `Import-VisualStudioEnvironment` を通るので規約と両立する。AI が叩いてよいビルドの入口はこれだけ。
- `check <files...>`: 所有する `.vcxproj` を探して `ClCompile` + `SelectedFiles` でコンパイルだけ行う (リンクしない = 起動中のエディターが DLL を掴んでいても通る)。ヘッダーを渡すと、それを include する `.cpp` を最大 3 本選んで代わりにコンパイルする。どの `.vcxproj` にも無いファイルは GLOB が古いので 1 度だけ再 configure する。
- `build <target>` / `test [-Filter]`: `cmake --build` / `ctest`。LNK1168 はエディター起動中として分類して返す。
- Editor の起動確認は `build FBZZSDK -Preset <preset>` で同構成を公開してから `SDK/<version>/tools/<Config>/Editor/FBZZEditor.exe` を使う。compile check と単体テストは build の作業ツリーを使う。起動先・更新の正本は [共有 Engine SDK](shared-engine-sdk.md) に従う。
- `build <target> -Preset debug -BuildDirectory GreenWare/Build/VS`: 構成済み SDK consumer を同じ入口でビルドする。相対パスはリポジトリ基準。ビルド先と `CMAKE_HOME_DIRECTORY` はリポジトリ内の実在ディレクトリだけを許可し、リンク経由の参照も拒否する。既存 Visual Studio cache のビルド先と指定構成の一致を要求し、自動 configure は行わない。`-BuildDirectory` は build 専用で、通常の preset 選択と全体 BUSY 検査は維持する。
- 出力は `ERROR path:line:col CODE message` の 1 行形式に畳み、重複を落とす。全文は `RESULT` 行の log= (最新は `build/agent/last-<verb>.txt` が指す)。終了コード 0 = 成功 / 1 = コードのエラー / 2 = 環境の失敗。
- 構成ツリーは `development → debug → release` の順で CMakeCache のあるものを使う。
- **ビルドは同時に 1 本だけ。** SDK 公開、人のタスク、AI の検証は `build/VisualStudio` を共有する。重なった MSBuild は中間ファイルを奪い合い、C1041 / C1083 / LNK1104 / MSB3491 という «コードのエラー» の形で落ちる。AI がそれを直そうとして正しいコードを壊すのを防ぐため、AgentBuild は始める前に `cl.exe` / `link.exe` / `MSBuild.exe` (ノード再利用の待機を除く) / `cmake.exe` / `ctest.exe` を探し、あれば `RESULT busy` (終了コード 2) で断る。途中で重なった形跡は `HINT CONTENDED` で返す。上書きの引数は持たせない (逃げ道があると常に使われる)。対処は verify-cpp スキルの «ビルドが重なったとき»。
- **ゲームの C# ビルドだけは C++ のビルドと並行して進める。** `managed-build` にエンジンの `Projects/` 以外の csproj を渡した場合が対象で、Editor の C# ビルドはこれに当たる。出力はゲームの `obj` と `Library/` だけなので、`build/VisualStudio` を取り合わない。C++ のビルドを待つ設計では、ビルドが続く間 Editor が BUSY の再試行を繰り返し、C# ビルドが完了しなかった。待つ相手は、同じ csproj かこのエンジンの C# をビルドする `dotnet`、使っている SDK を書き換える `cmake --install`、同じ入口から始まった別の C# ビルドに限る。ビルド用 task (`Fbzz.ManagedBuildTasks`) の作り直しが要るときは、C++ のビルドと `obj` を共有するので、その 1 回だけ共有の入口が空くのを待つ。コンパイル中に ScriptApi などの入力が変わった場合は、入力ハッシュの照合が FBZZ0102 で検出し、Editor が再試行する。

プロセス検査のCIMがホストの権限で利用できない場合は、AgentBuildは名前によるプロセス列挙へ戻す。コマンド行が読めないMSBuildとdotnetも実行中として扱い、ノード再利用やcompiler serverの例外を適用しない。共有mutexと競合検出を省略しない。

## 2. Playtest

### ロックステップ

`Time::SetLockstepDelta(dt)` が 0 より大きい間、`Time::Tick` は実時間を測らず固定 dt を返し、FPS キャップの待機もしない。
シナリオは既定で `1/60` を掛ける。«N フレーム後» と «N/60 秒後» が一致し、描画が遅い機械 (WARP・CI) でもゲーム内の進みが同じになる。
終了・中断時は必ず 0 へ戻す (戻し忘れるとエディターの時間が実時間から外れる)。

### シナリオ形式

```json
{
  "name": "Stage01 起動",
  "scene": "Assets/Scenes/Stage_01.scene",
  "lockstep": 0.016666667,
  "steps": [
    { "do": "play" },
    { "do": "frames", "count": 30 },
    { "do": "bus", "request": { "t": "input.inject", "kind": "key", "key": "W", "pressed": true } },
    { "do": "waitUntil", "query": { "t": "scene.find", "name": "Player" }, "path": "nodes.0.name", "op": "exists", "timeoutFrames": 600 },
    { "do": "assert", "query": { "t": "console.logs", "minLevel": "error" }, "path": "entries", "op": "length==", "value": 0 },
    { "do": "compareImage", "view": "game", "baseline": "Stage01_start", "maxMeanDiff": 0.02, "maxBadPixelRatio": 0.01 },
    { "do": "stop" }
  ]
}
```

- **手順の語彙は Command Bus そのもの。** `bus` / `waitUntil` / `assert` はバスの要求をプロセス内で `EditorBusDispatcher::Handle` へ流す。シナリオ専用の問い合わせ API を作らないので、MCP で読めるものは全部シナリオで表明できる。
- `path` はドット区切り (`nodes.0.name`)、または `/` 開始の [JSON Pointer](https://www.rfc-editor.org/rfc/rfc6901#section-4) (`/fields/Namespace.Type.observedSeconds`)。後者は完全修飾キーのドットを保持し、`~0` / `~1` をそれぞれ `~` / `/` に単回復号する。不正なエスケープ・範囲外添字・配列添字の先頭ゼロは未解決とする。空文字は応答全体。`op` は `exists` / `missing` / `==` / `!=` / `<` / `<=` / `>` / `>=` / `contains` / `length==` / `length>=`。
- `waitUntil` は毎フレーム評価し、`timeoutFrames` を越えたら失敗。`frames` は単に進める。
- `forceViewportRendering` は既定で `true`。実時間の計測で通常のパネル構成を使う場合は `false` を指定できる。撮影と画像比較は個別に描画を要求する。
- `waitSeconds` は `seconds`（0〜3600）の実時間を単調時計で待ち、描画を継続する。FPS、simulation time、timeScale、lockstep に依存しない。完了した手順の result に requestedSeconds・elapsedSeconds・clock を残す。描画準備完了を確認する waitUntil の後に置けば、その成立後の待機時間を保証できる。
- `bus` / `assert` / 成立した `waitUntil` は `"capture":{"plan":"planToken"}` で成功応答の指定パスを保存できる。空パスは応答全体を保存する。後続の要求と比較値に `{"$ref":"plan"}` を置くと、文字列・数値・配列・null の型を保って値を渡す。例えば Configure preview の plan token を apply へ渡し、build.run の managedRequestId をその要求の build.status へ渡せる。
- 保存名は英数字と underscore の 64 文字以内、最大 64 名・合計 1 MiB。各 Start で消去する。未取得の参照、曖昧な `$ref` オブジェクト、不正 capture は手順を失敗させ、未取得の参照を含む要求はバスへ送らない。失敗応答は保存しない。保存対象の command 応答もレポートへ残す。
- `replay` は記録した入力列 (`*.inputrec.json`) をフレーム番号どおりに注入する。
- 手順が 1 つ失敗した時点で打ち切り、Play を止めてレポートを書く (後続の手順は前提が崩れているため)。

### 入力の記録と再生

- 記録はエディターの Play 中に `input.record` (start/stop) で行う。毎フレーム、キー 256 本・マウスボタン・マウス移動量・仮想軸/ボタンの**変化だけ**を `{ frame, inject }` で残す。
- 再生は同じ `input.inject` を同じフレーム番号へ当てる。ロックステップ下で記録すれば再生も同じ dt になる。
- **決定性は保証しない。** 乱数の種・非同期ロード・GPU パーティクルは揺れる。再生は «同じ操作を当てる» までで、結果の一致はシナリオの表明で見る。

### 実行の口

| 口 | 用途 |
|---|---|
| バス `playtest.run` / `playtest.status` / `playtest.cancel` / `playtest.list` (MCP `scenario_run` / `scenario_status` / `scenario_cancel` / `scenario_list`) | エディター起動中に AI が回す。非同期で、状態を問い合わせて待つ |
| `FBZZEditor --project <p> --batch <scenario> [--report <json>] [--update-baselines] [--skip-images] [--hidden] [--warp]` | エディターを人が使わずに回す。終了コード 0 = 全合格 / 1 = 不合格 / 2 = 起動・読込の失敗 |

- レポートは `<Project>/Library/Playtests/<name>/report.json`。実画像・差分画像も同じ場所 (Library は追跡しない生成物の置き場)
- 手順の実行は `IModule::OnInputPolled` (OS 入力の読み取り後、`InputActionMap::Update` の前)。注入した入力が同じフレームのアクション層に届く
- MCP には以前から `playtest_run` (MCP 側で実時間待機する簡易版) がある。こちらはフレーム単位で進みファイルに残せる別物なので `scenario_*` と名付けた
- バッチは再起動系 (`RelaunchOutsideKillOnCloseJob` / エンジン鮮度チェック) とモーダルを飛ばす。再起動すると呼び出し側が受け取る終了コードが «0 で抜けた親» になるため

## 3. 絵の回帰


- 基準画像は `<Project>/Tests/Golden/<name>.png`。`Assets/` の外に置く (`.meta` が付かず、アセットとして読まれない)。
- 比較は RGB の画素ごとの差 (0..1)。`meanDiff` (全画素平均) と `badPixelRatio` (差が `pixelThreshold` 既定 0.1 を越えた画素の割合) の両方で判定する。平均だけだと小さな欠け (HUD が 1 個消えた) を見逃し、割合だけだとトーンの全体ずれを見逃す。
- 基準画像が無ければ実画像だけ出して **失敗** (`missing-baseline`)。`--update-baselines` のときだけ実画像で基準を書き、`updated` として手順は通す。作った絵は人か AI が目で確かめてから commit する
- 単発の下見は `visual.compare` (MCP `visual_compare`)。差分画像を応答に載せる
- 寸法が違えば比較せず失敗。
- 差分画像は差を赤で強調した PNG。AI はこれを読んで «どこが変わったか» を言える。
- TAA のジッター・時間で動くシェーダーがあるため、固定カメラ・ロックステップ・一定フレーム後で撮る。

## 4. バッチ実行

- `--batch` は通常のエディター起動と同じ `EditorApp` を使う (別の «ヘッドレス実装» を作ると、エディターで通る/通らないが食い違う)。違うのは: 窓を出さない (`--hidden`)、AI バスを開かない、モーダル確認を出さない、シナリオ完了で `Application::Quit`。
- Game View は非表示でも描く (`aiViewportRenderUntilFrame` をシナリオの間延ばし続ける)。
- `--warp` で DX12 を WARP (ソフトウェア) アダプターに落とす。GPU の無い CI 用。WARP の絵は GPU と一致しないので、画像比較は `--skip-images` で飛ばすか WARP 専用の基準画像を持つ。

### Editor MCP の実機スモークテスト

CI の `Run Editor MCP smoke test` は `FBZZEditorLauncher` をビルドし、テスト用プロジェクトを `build/agent/editor-mcp-smoke/` に複製する。Editor を `--hidden --warp --no-viewports` で起動し、MCP の stdio と Named Pipe を経由して接続する。最初に接続先のプロジェクトとシーンを照合する。

`--no-viewports` は画像を必要としない Editor 自動検証用の起動引数。Scene / Game の Render Target 確保と描画を省く。Editor のフレーム更新、Command Bus、Playtest Runner でシーン編集とゲーム進行を検証できる。Scene / Game の撮影は `NO_VIEWPORT` を返す。

テストは同じ GUID のオブジェクトを改名して保存し、シーンの再読込で名前が保持されることを確認する。続けて `scenario_run` と `scenario_status` で Play 中にもそのオブジェクトが存在することと、Stop 後に復元が完了することを検証する。Editor のログと Playtest レポートは CI の `editor-mcp-smoke` 成果物に残る。

## 5. 規約の機械化

### C++ の可読性を調べる

VS Code では調べたい C++ ファイルを開き、タスク **C++: clang-tidy (Current File)** を実行する。AI は同じ解析をリポジトリのルートから呼べる。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Tools/AgentBuild.ps1 tidy Projects/Core/src/Profiler/PerformanceDescriptorTable.cpp
```

`tidy` は Visual Studio の C++ Clang ツールを使い、構成済みプロジェクトの定義とインクルードパスで指定した翻訳単位を解析する。ヘッダーを指定すると `check` と同じ方法で読み込み元の C++ ファイルを選ぶ。自作ヘッダー内の指摘もファイル名・行番号付きで表示する。可読性の警告は助言として扱い、解析や構文のエラーは失敗を返す。通常のビルド時間には影響しない。[Visual Studio の Clang-Tidy](https://learn.microsoft.com/cpp/code-quality/clang-tidy)

検査項目は [ルートの .clang-tidy](../../.clang-tidy) にある。命名、数値リテラル、条件の複雑さ、三項演算子の入れ子、波括弧を確認する。変数の説明が正しいか、空行が処理の段階を表しているかは差分を読んで確認する。[コメントの規約](../conventions/comments.md)

### AgentLint

- `node Projects/DevTools/AgentLint/lint.mjs <files...>` / `--changed` (git の差分)。PostToolUse フックでは編集したファイル 1 本を見る。コメント規約の詳細は `Docs/conventions/comments.md`
- 共有するのは `.claude/settings.json` (フックと AgentBuild / lint の許可) と `.claude/skills/` (verify-cpp / playtest / add-bus-command / add-script-proxy / add-script)。`settings.local.json` は個人設定なので追跡しない
- **error** (フックが止める): `new` / `delete` 式、`throw`、`dynamic_cast`、`std::ranges`、`import` モジュール、ヘッダーの `<Windows.h>`、エンジンヘッダーの `using namespace`、`.generated.hpp`、禁止ライブラリの include、生成物 (`ScriptList.inl` / `DataAssetList.inl`) の手編集、4 行ヘッダーの欠落、シェーダー複製の不一致、ツール置き場 (`Tools/` / `Projects/DevTools/` / `<Project>/Tools/`) の索引 `README.md` に無いファイル (`tool-unlisted`。拡張子を問わない)、ASCII 以外を含むのに BOM の無い `.ps1` (`ps1-bom`。Windows PowerShell 5.1 が CP932 で読んで構文エラーになる)。
- **warn** は宣言に付いた通常コメント、方向のない `@param`、`reinterpret_cast`（定数バッファ転送のみ可）、テスト `.cpp` の CMake 登録漏れを知らせる。関数本体の `//` は実装を読むためのコメントとして扱う。
- 判定はコメントと文字列リテラルを空白に潰してから行う (`= delete` と «new» という単語を誤検出しない)。

## 6. バスの分割

- `Projects/Editor/src/Ai/Bus/` に領域ごとのファイル (`SceneHandlers.cpp`, `AssetHandlers.cpp`, …) を置く。各ファイルは `RegisterXxxHandlers(BusHandlerTable&)` を公開する。
- **自己登録の静的初期化子は使わない。** FBZZEditor は STATIC ライブラリで、参照されない .obj の初期化子はリンカーに捨てられる。`EditorBusDispatcher` のコンストラクタが登録関数を明示的に順に呼ぶ。
- 表は `{ type, kind (Query/Command), handler }`。同じ型の二重登録は assert。`editor.bus.list` で型名の一覧を返す。
- **操作の定義は Operator に一本化する (2026-12-08, Roadmap 6-5)。** Undo 可能な編集系の型は、ハンドラーに実体を書かず各ハンドラーファイルの `OperatorBinding` 表 (`{バス型, Operator ID, payload 引数 → Operator 引数}`) 1 行で Operator を呼ぶ。Operator は `deferredApply` を宣言し、適用前の command を返す。バスは `OperatorRegistry::Build` で受け取り、`UndoStack::Execute` (dryRun は破棄、transaction は束ねる) で適用する。UI は同じ Operator を `Invoke` で呼ぶ。Operator を通る型は、Undo できる編集の全型 (シーン・コンポーネント・マテリアル・Prefab・ビヘイビアツリー・アニメーション・地形・ナビメッシュ・スプライト・VFX・.fluid) と、Undo に載らない直接実行の編集 (流体の焼き / プレビュー / 取消、選択 `selection.set`、ビューポートカメラ `viewport.camera`、アセット取り込み `asset.import`、シーンの開閉・保存、Animator の制御、Avatar Mask)。payload の読み取りは `Ai/Bus/PayloadArgs.hpp` の寛容な読み取り (型の合うキーだけ写す) 1 箇所で、projectRoot 配下のパス解決 (`Op/Asset/ProjectFileResolve.hpp`)・コンポーネントの反射 (`Op/Scene/ComponentReflection.hpp`)・履歴名の接頭辞 `HistoryLabel` (`Editor/Op/EditorOperator.hpp`) は Op 層に 1 つだけ置き、バスも同じ実装を呼ぶ。バスに意図して残すもの: (1) 照会 (Query)。副作用が無く、Operator を通す利点が無い。(2) `editor.undo` / `editor.redo` / `build.run` / `play.control`。内部で Operator を呼ぶが、wire 固有の応答形式・状態遷移の待ち合わせ・dryRun の扱いをバスが持つ。(3) 検証ループの道具 `playtest.*` / `input.*` / `visual.compare`。UI の操作ではなく、AI が実行結果を観測・再現するための機能で、対応する Operator が無い。(4) プロトコルのメタ命令 (`editor.op.*`、トランザクション、reliability)。型の一覧は `EditorBusDispatcher::DescribeTypes` が出す。
- **結果型は `OpResult` 1 つ。** 旧 `Outcome` と `OperatorBridgeResult` は削除した。成功の値は `OpData` で運び、ハンドラーが組み立てる JSON は `OkJson` で包む。応答の直前に `ResultJson` で wire 形式へ戻す (`Editor/Ai/Serialization/OpDataJson.hpp`)。
- **契約の型名は C++ の登録表から生成する。** `Projects/EditorMcp/src/generated/busRegistry.generated.ts` は `EditorBusDispatcher::DescribeTypes` から `GenerateBusRegistryTypeScript` が出す (型名・種別・transaction 可否)。`BusContractGenerationTest.CheckedInRegistryMatchesTheHandlerTable` が古さを検知し、`FBZZ_UPDATE_BUS_CONTRACT=1` を付けて同じテストを実行すると書き換える。`editorContracts.ts` の `BUS_CONTRACT_MATCHES_REGISTRY` が型検査 (tsc) で契約の型名の集合と生成物の一致を強制する。引数ごとの zod スキーマは手書きのまま (ハンドラーが JSON を直接読み、C++ に引数宣言が無いため)。Operator の引数は `editor.op.list` が実行時に返す。
- `EditorAuto` の `BusContractParityTest` は `Projects/EditorMcp/src/editorContracts.ts` の型宣言と実行時スキーマを Query / Command ごとに別々に読み、相互の一致・二重定義・native 登録表との双方向の一致・操作種別・プロトコルを検査する。native の `undoable` は wire の `command` に対応する。

### MCP の領域分割と共有入力ケース

`Projects/EditorMcp/src/tools.ts` は登録入口と権限による公開面の切り替えだけを持つ。`src/Tools/` の Editor / Scene / Script / Asset / BehaviorTree / Rendering / Animation / Physics / World / Build / Playtest / Fluid が Query と Command を明示登録し、既存の reliability は独立したまま使う。`ToolSupport.ts` は応答・Scene 差分・Command 入力検証と dry-run 強制を共有する。Scene snapshot 等の可変状態は登録呼び出しごとに保持し、セッション間で共有しない。

`src/tests/fixtures/EditorContractCases.json` は MCP と native の共有入力例である。`ContractParity.test.ts` は Zod と実際の MCP 呼び出しを検査し、`BusContractParityTest.SharedInputCasesMatchNativeDryRun` は同じ JSON を実際の dispatcher へ送る。必須値・真偽値・文字列・整数の境界と範囲外・固定長ベクトルを扱い、不正な MCP 入力が Editor へ転送されないことも確認する。現段階の共有例は Scene / Node / Transform が対象で、全操作の引数仕様を完全に照合するものではない。契約変更時は該当する共有例を追加し、両方のテストを通す。

MCP の検証は `Projects/EditorMcp` で `npm test`、native は `Tools/AgentBuild.ps1 build FBZZTestsEditorAuto` 後に `Tools/AgentBuild.ps1 test -Filter BusContractParityTest` を使う。稼働中 MCP の再ビルドを避けたい場合は `Scratch/` の隔離コピーで同じ npm 検証を行い、常駐サーバーや SDK は更新しない。

## 検証

- AgentBuild: `check` で既知のエラーを 1 つ入れた TU が `ERROR` 行を返し、直すと 0 で終わること。
- Playtest: `ScenarioPath` / `JsonPath` / 比較演算 / 画像比較 / 入力記録の差分抽出を EditorAuto で確認する。ロックステップは CoreAuto。
- バス分割: 既存の `EditorBusDispatcherTests` がそのまま通ること + 契約の突き合わせテスト。
- 実機: GreenWare で `--batch` を回し、終了コードとレポート・差分画像を確認する。

## Named Pipe の終了境界

NamedPipeServer の Start／Stop／DrainRequests は所有スレッドで呼ぶ。Start 成功は最初のパイプを作成済みであることを意味する。listener が接続 worker を単独所有し、完了済み worker を join して回収する。Stop は停止イベントを通知し、listener を join して新規 worker が増えないことを確定してから全 worker を join する。実行数ゼロや detach を終了保証に使わない。

要求・応答は従来の1接続1 NDJSON のまま。共有 Pending は要求を受ける worker と処理する所有スレッドの間だけで共有し、停止イベントでも応答待ちを解除する。handler 内の Stop、未完の要求、未処理キュー、読まれない応答からも停止できる。取消しを要求した I/O は完了まで OVERLAPPED・イベント・バッファを保持する（[CancelIoEx](https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelioex)）。通常応答はクライアントの切断まで cancellable な read で接続を保ち、相手の読取りを同期的に待つ FlushFileBuffers は使わない（[Named Pipe Operations](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-operations)）。

NamedPipeServerTest は実パイプで大きな応答の完全受信、部分要求の停止と再起動、未読の大きな応答、handler 内の停止、並行接続、デストラクタによる終了を確認する。タイミング調整の sleep は使わない。
