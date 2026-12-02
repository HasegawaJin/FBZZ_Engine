<!-- @file    sequence-movie.md -->
<!-- @brief   Sequence に記録した走行や演出を連番画像と MP4 へ書き出す。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-01 -->
# Sequence の映像書き出し

1. 撮影シーンに Sequence Player を置き、Sequence アセットと参照先を設定してシーンを保存する。ゲームの走行を撮る場合は、固定更新で記録した車体・車輪などの状態を Transform トラックへ焼く。
2. DX12 と Developer Mode を有効にして、Editor の **Sequence Movie** パネルを開く。
3. `Scene` と `Sequence` に `Assets/` から始まるパスを指定する。固定カメラを使う場合は `Camera` にシーン内のカメラ GUID を指定する。空欄では有効なメインカメラを使う。カットは Activation トラックからカメラの有効状態を切り替える。
4. 解像度、FPS、開始フレーム、フレーム数、画素あたりのサンプル数を指定する。Preview は同じ条件の先頭から最長2秒を出力する。出力名には既存フォルダーと重ならない名前を指定する。
5. `Library/Movies/<出力名>/` の `Frame000000.png` など、`Movie.mp4`、`Settings.toml`、`Frames.csv` を確認する。フレームログには出力位置、Sequence 時刻、カメラ、蓄積サンプル数を保存する。

## 固定刻み

開始フレームを (s)、保存済みの枚数を (n)、出力 FPS を (f) とし、評価時刻を ((s+n)/f) 秒とする。撮影シーンは Editor が独立して所有する。フレームの最初に Sequence を評価して姿勢を確定し、Reference Path Tracer の履歴をリセットする。保存後に次の時刻へ進むので、描画時間や一時的な資源待ちによって映像の尺は変化しない。離散イベントや物理の副作用は収録時のゲーム側に置く。

キャンセル時は保存済み PNG とフレームログが残る。最終 MP4 はエンコードが正常に完了した時点で公開する。Reference Path Tracer の対象外のメッシュや光源が残る場合、撮影用シーンを作り、必要な見た目を対応形式のメッシュ・マテリアル・光源へ置き換える。

## 同じ条件で再実行する

```powershell
FBZZEditor.exe --project <ProjectRoot> --developer --hidden --movie-settings <Settings.toml>
```

設定ファイルを別名で保存して実行すると、そのファイル名が出力フォルダー名になる。設定に `name` を指定した場合は、指定した名前が優先される。

## タイトルや UI で使う

`UIImage.texturePath` にポスター画像、`UIImage.videoPath` にプロジェクト内の MP4 を指定する。Play 中の Game View と製品実行で動画をループ再生する。先頭フレームを GPU に転送するまではポスターを使う。デコードはワーカーで行い、ビューのシーン遷移や Play 終了でデコーダーとテクスチャを解放する。
