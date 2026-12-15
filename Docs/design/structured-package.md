<!-- @file    structured-package.md -->
<!-- @brief   Windows 配布物の起動・配置・ユーザー保存とビルド結果の読み方。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-15 -->
# Windows ゲームの配布形式

Build Settings の **Package Layout** で配布形式を選ぶ。既存設定を開くときの既定値は Flat。Structured を選ぶと、ゲーム名の EXE と Data フォルダーを配布先の直下に置く。プロジェクトに `Packaging/readme.txt` があれば直下の `readme.txt` にコピーする。配布時はフォルダー全体を渡す。

## 配布先の構成

| 役割 | Flat | Structured |
| --- | --- | --- |
| 利用者が起動するファイル | 製品名.exe | 製品名.exe |
| ゲーム本体 | 製品名.exe | Data/Binaries/Win64/GameRuntime.exe |
| DLL、D3D12、Managed | ルート | Data/Binaries/Win64 |
| .fbzz_proj、Assets、EngineAssets、Library/Baked | ルート | Data/Content |
| ProjectSettings.toml、Input.inputactions | プロジェクト設定の相対パス | Data/Config |
| ライセンス・告知 | EngineLicenses | Data/Licenses |
| マニフェストとビルドレポート | ルート | Data/Manifest |

Structured では SDK の Editor に同梱した FBZZPackageLauncher.exe がゲーム本体を絶対パスで起動し、コマンドライン引数と終了コードを引き継ぐ。ゲーム本体から見たアセットの相対パス、D3D12 の配置、C# ホストの配置は維持する。C# の実行には従来と同じ .NET ランタイムが必要。ランチャーや設定ファイルの一部だけを旧 SDK の配布物に移しても起動できない。

## 保存先と再配布

Structured は `%LOCALAPPDATA%/FBZZ/<project_id>/` に Saves、Config、Logs、Saved/Crashes と Cache を作る。開発版・Flat は既存の保存場所を使う。ゲームを改名しても進行を引き継ぐには、プロジェクトの `.fbzz_proj` にある `[project].project_id` を維持する。ID は 1〜96 文字の半角英数字とハイフン、アンダースコア、ピリオドを使う。先頭・末尾のピリオドと Windows 予約名は不可。古いプロジェクトで ID が未設定または無効なら、プロジェクト名から求めた固定ハッシュを使う。

旧版の `Saves/save0.toml` と `Config/settings.toml` が配布ルートにある場合、起動時にユーザー領域に存在しないファイルだけを移行する。配布時にテスト用の個人データを含めない。再ビルドは出力先全体を置き換えるため、セーブや設定が残る旧版を出力先に指定すると事前確認で拒否される。

## AI Operator からの操作

1. `authoring.context` と `editor_get_state` で対象と編集状態を確認する。
2. 次の設定を `editor_op_query` の `build.package_check` に渡し、`valid` と `canStart` を確認する。
3. 同じ設定を `build_run` の `package` に渡し、`target` を `package` にする。ビルド後にゲームを起動する場合だけ、開始時の設定に `runAfterBuild: true` を加える。
4. 返された `packageRequestId` を `build_get_status` へ渡す。該当する `package` の `state` が `done` かつ `outputReady` が true になれば完了。起動用は `outputExe`、内部のゲーム本体は `runtimeExe`、レポートは `buildReport` を参照する。

```json
{
  "packageLayout": "structured",
  "outputDirectory": "Builds/Windows",
  "productName": "MyGame",
  "developmentBuild": false,
  "stripEditorAssets": true,
  "generateBuildReport": true
}
```

**Generate Build Report** は既定で有効。`build-report.json` はレポート自身を除くファイル数と合計容量、拡張子別の内訳、容量上位 10 件とシーン一覧を記録する。パスは配布ルートからの相対表記。無効にすると出力しない。

**Strip Editor Assets** が有効なら、開発用のスクリプト・編集用原本・シンボル・C# 生成ツールなどを除外する。動的に参照するゲーム素材は保持する。シーン一覧は Assets 外の追加シーンも収録できるようにする設定で、Assets 配下の収録範囲は限定しない。
