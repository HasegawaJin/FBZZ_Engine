# クラッシュレポート

落ちたときに «どこで・何が» を残し、次に起動したときに知らせる。エディターでも配布したゲームでも同じ仕組みで動く。

## 1. 残すもの

```
<根>/Saved/Crashes/<YYYY-MM-DD_HH-MM-SS>_<pid>/
  crash.dmp     ミニダンプ (Visual Studio / WinDbg で開くと落ちた行とスタックが出る)
  report.txt    例外コード・落ちた場所 (モジュール+オフセット)・版・コマンドライン・ログの末尾 200 行
  reported      次回起動で知らせ終えた印 (中身は空)
```

| 起動の仕方 | `<根>` |
|---|---|
| エディター (`FBZZEditor.exe` / `Sandbox.exe`) | プロジェクトのルート |
| 配布したゲーム | exe のあるディレクトリ (`game.log` と同じ場所) |
| 開発中の Standalone | プロジェクトのルート |

- 入口はどれも «作業ディレクトリ» (`.fbzz_proj` が exe の隣にあれば exe のディレクトリ、無ければプロジェクトのルート) を `<根>` に渡す
- `Saved/` は Git の対象にしない (`.gitignore` の `**/Saved/`)

## 2. 捕まえるもの

| 落ち方 | 受け口 |
|---|---|
| アクセス違反・ゼロ除算・スタックオーバーフローなどの SEH 例外 | `SetUnhandledExceptionFilter` |
| `abort()` (Debug の `assert` 失敗も最後はここへ来る) | `signal(SIGABRT)` |
| 純粋仮想関数の呼び出し | `_set_purecall_handler` |
| CRT 関数への不正な引数 | `_set_invalid_parameter_handler` |
| 落ちてはいないが続けられない (デバイスの消失など) | `CrashHandler::WriteReport(reason)` を呼び出し側が呼ぶ |

- デバッガーを付けているときは OS が先にデバッガーへ渡すので、この仕組みは動かない (そのまま止まって調べられる)
- CRT は `abort` と不正引数のときに独自に WER (Windows エラー報告) を呼ぶ。上の 3 つを差し替えるのはそのため

GPU が応答しなくなったときの原因 (止まったパス・資源の名前) は、Graphics がログへ出す。
ログの末尾に含まれるので、続けて落ちれば `report.txt` にも残る。中身は [gpu-diagnostics.md](gpu-diagnostics.md) を参照。

## 3. 書き方

- ダンプとレポートは**別スレッドで書く**。スタックオーバーフローで落ちたスレッドには関数を呼ぶだけのスタックが残っていないため。落ちたスレッドは書き終わるまで待ち、`TerminateProcess(例外コード)` で終わる
  - メインスレッドには `SetThreadStackGuarantee` で 64 KB を確保し、スレッドを作るぶんのスタックを残す
  - スレッドを作れない、または 30 秒で終わらないとき (ローダーロックを持ったまま落ちたとき) は、落ちたスレッドで直接書く
- 落ちた後はヒープが壊れているかもしれない。レポートを書く経路ではヒープを使わない。パスとログの末尾は `Install` の時点で固定長の領域に置き、ファイルは `CreateFileW` / `WriteFile` で直接書く
- `dbghelp.dll` は `Install` のときに System32 から読んでおく。落ちてからの `LoadLibrary` は避ける
- ダンプの種類は `MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules`。スタックと、スタックから指されている周辺のメモリまで含む。数 MB に収まる (全メモリは含まない)
- 同じプロセスで 2 つ目のスレッドが落ちても、1 つ目のレポートを書き終えるまで待たせる (ダンプは 1 つだけ)

## 4. 次の起動で知らせる

- 入口は `Install` の直後に `CrashHandler::NotifyUnreported(<根>, アプリ名, interactive)` を呼ぶ
- `reported` の印が無いレポートがあれば、件数と最新の 1 行 (例外コードと場所) をダイアログで出し、«はい» でそのフォルダを開く。答えがどちらでも印を付ける
- `--batch` で起動したときはダイアログを出さない (CI が人のクリックを待って止まるため)。Logger に WARN を出すだけにして、印は付けない

## 5. 配布版のダンプを関数名で読む

ダンプに入るのはアドレスだけで、関数名とソースの行は、**配ったものと同じビルドの PDB** が無いと出ない。
同じソースからビルドし直した PDB は署名が違い、使えない。そのため PDB は配布版を作るたびに手元へ残す。

### PDB を作る

- 配布に入る部品 (`FBZZ*.dll`、`imgui.dll`、起動用の `FBZZPackageLauncher.exe`、ゲームの exe) は Release でも PDB を作る。設定は [FBZZSymbols.cmake](../../CMake/SDK/FBZZSymbols.cmake) の 1 か所にあり、ゲーム側は `fbzz_stage_runtime` を呼ぶだけで同じ設定になる
- 実行時の速さは変わらない。PDB を作る前と後で配布に入る 8 つの DLL と exe を比べると、命令の違いは番地のずれと、標準ライブラリの短い関数 1 つだけだった (2026-12-31)
- Editor とテストは配らないので、Release では作らない。普段のビルドを遅くしないため
- PDB は SDK の `bin/Release` に DLL と並べて置き、ゲームのビルドで exe の隣へ写る

### 手元に残す

配布版を作ると、Editor が最後に照合と保管を行う ([SymbolArchive](../../Projects/Editor/include/Editor/BuildPipeline/SymbolArchive.hpp))。

```
<Project>/Saved/Symbols/
  FBZZEngine.pdb/<GUID と世代>/FBZZEngine.pdb
  FBZZEngine.dll/<リンク時刻と大きさ>/FBZZEngine.dll
```

- 置き方は [SymStore の形](https://learn.microsoft.com/en-us/windows/win32/debug/using-symstore)と同じ。版が増えても前の PDB は消えず、変わっていない部品は二重に持たない。1 版で約 180 MB (2026-12-31、エンジンの部品が全部入れ替わった場合)
- PDB が無い、または別のビルドのものなら、配布版の作成を**失敗**にする。配った後では作り直せないため
- 配布物には PDB を入れない。開発用の配布 (Development) は作り直す回数が多く、PDB がビルド先に残るので保管しない
- `Saved/` は Git の対象外で、控えはこの PC にしか無い。公開した版のぶんは、別のディスクにも写しておく

### 開き方

1. 受け取った `crash.dmp` を Visual Studio で開く
2. 「ツール > オプション > デバッグ > シンボル」に `<Project>/Saved/Symbols` を足す
3. 「ネイティブのみでデバッグ」を押すと、落ちた行とスタックが出る

- WinDbg では `.sympath+ srv*<Project>/Saved/Symbols` の後に `.reload` を打つ
- `report.txt` の `FBZZEngine.dll+0x…` だけでも、同じ PDB から関数名と行を引ける
- 中身が同じ関数は、リンカーが 1 つにまとめる (`/OPT:ICF`)。短い関数では、まとめられた別の関数の名前が出ることがある
- assimp や dxcompiler など他社の DLL は PDB を持っていないので、公開名とオフセットまでになる

## 6. やらないこと (今は)

- クラッシュ時のダイアログやアップロード: 別プロセスのレポーター (Crashpad や UE の CrashReportClient のような形) が要る。配布先が増えてから
- PDB を配るサーバー: 1 人で開くので、手元のフォルダーで足りる。§5 の置き方はサーバーと同じなので、必要になればそのまま置ける

## 7. 致命経路の自動検証

ログ保持の件数・順序・UTF-8 の境界は内部の `CrashLogTail` を直接検証する。
この単体テストではコンソール出力やミニダンプ生成を行わない。
Logger からレポートへの配送とダンプ生成は既存の `CrashHandlerTests`・
`CrashReportContentTests`・`CrashHandlerFatalTests` の統合テストで検証する。

`CrashHandlerFatalTests.cpp` は同じテスト exe の子プロセスで異常終了させ、親が終了コード・
`report.txt` の理由とログ・ミニダンプの署名を検証する。保存先は親の `TestKit::TempDir` が所有し、
子が終了しても回収できる。子の終了は期限付きで待ち、期限超過は失敗にしてその子だけを終了する。

アクセス違反とスタックオーバーフローは実際に発生させる。ただし OpenCppCoverage のような
デバッガー下では最上位例外フィルターが自動配送されないため、テストの SEH フィルターから
Install が登録したコールバックへ `GetExceptionInformation()` を渡す。この検証は診断・保存・
終了処理を対象とし、OS が未処理例外を自動配送することの検証とは区別する。
abort・purecall・不正引数は通常の Trigger から CRT の登録済みハンドラーを通す。
例外名とアクセス種別の網羅は合成レコードでも検証する。

PDB の検証は 2 つに分ける。`CrashHandlerFatalTests` は、落ちた場所のオフセットから関数名とソースの行を引けることを見る。
`SymbolArchiveTests` は、保管の置き方と、PDB が無い・別のビルドのときに失敗することを見る。

C0 計測では `--cover_children` が必要。親の成功だけでは子が通った行は集計されない。
分母を減らすための除外は追加しない。
