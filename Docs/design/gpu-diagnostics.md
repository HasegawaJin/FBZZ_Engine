<!-- @file    gpu-diagnostics.md -->
<!-- @brief   GPU 資源の名前、GPU クラッシュの記録 (パスの目印と DRED)、検証メッセージの出力の契約と使い方。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-30 -->
# GPU の不具合を調べる仕組み

GPU の不具合は、起きた場所と気付く場所が離れている。どの資源の・どのパスの・どの呼び出しかを、ログだけで絞れるようにする。

| 環境変数 | 値 | 動作 |
|---|---|---|
| `FBZZ_PASS_MARKERS` | 未指定 / `0` | 止まったパスの名前を残す、自前の目印。`0` は停止 |
| `FBZZ_DRED` | 未指定 / `0` / `full` | D3D12 による GPU クラッシュの記録。未指定は PIX の区間だけ、`full` は命令ごと、`0` は停止 |
| `FBZZ_GPU_VALIDATION` | 未指定 / `0` / `1` | D3D12 の検証レイヤー。Debug は既定で有効、Development は `1` で有効。Release には入っていない |

`FBZZ_PASS_MARKERS` はデバイスを作るたびに、残りの 2 つは最初のデバイスを作る前に 1 回だけ読む。

## 資源の名前

すべての D3D12 オブジェクトに `ID3D12Object::SetName` で名前を付ける。PIX、検証メッセージ、GPU クラッシュの記録が同じ名前を表示する。Release でも付ける。

| 対象 | 名前 |
|---|---|
| 名前を指定しない資源 | 種類と作った場所。`VertexBuffer (MeshFactory.cpp:120)` |
| パスで読んだテクスチャ | アセットのパス。中身の差し替えの後は、検索に使う小文字のパス |
| 描画グラフの一時資源 | 論理名。`SceneColor Color`、`SceneColor Depth`。色が複数枚なら `GBuffer Color0` のように番号が付く |
| パイプライン | シェーダーのパス |
| キュー・リスト・フェンス・ヒープ | 役割。`Graphics Queue`、`Frame Graphics List`、`Bindless Descriptors` |

- 既定の名前は `ResourcePool::Insert` の 1 か所で付ける。`SetDebugName` を持つ型だけが対象で、新しい資源の型は `SetDebugName` を実装すれば自動で名前が付く
- より分かりやすい名前がある所 (`TextureStore`、`TransientResources`) は、登録した後に付け直す
- 資源を包んだだけのテクスチャ (描画先の色を読むためのもの) は、元の資源の名前を変えない

## GPU クラッシュの記録

GPU が応答しなくなると、D3D12 はデバイスを失う。失ったことに気付いた場所 (表示・提出・フェンスの待ち・パイプラインの作成) で、`dred::ReportIfDeviceRemoved` がログへ次を出す。同じデバイスについて 1 回だけ出す。

- 失った理由と、GPU の名前・ドライバーの版
- **目印**: キューごとに、止まったパスを外側の区間から並べた名前、続けて始まっていたパス、最後に終わったパス、まだ始まっていないパス
- **DRED**: 終わっていないコマンドリストとキューの名前、終わった命令の数、止まったときに開いていた PIX の区間、前後の命令
- 不正なアドレスを読み書きしたときは、そのアドレスと、そこにある資源・解放した資源の名前

クラッシュレポートはログの末尾を含むので、その後にプロセスが落ちれば [report.txt](crash-report.md) にも残る。

DRED は止まった命令まで分かるが、失い方によっては何も残さない。目印はパスまでしか分からないが、残り方が D3D12 に左右されない。両方を既定で使い、目印を先に出す。

### パスの目印

`DX12PassMarkers` が、PIX の区間 (描画グラフのパスごとにある) の始まりと終わりで、通し番号を GPU に書かせる。書き込み先は `VirtualAlloc` で取った CPU のメモリを `OpenExistingHeapFromAddress` で GPU に見せたもので、デバイスを失っても消えない。番号とパスの名前の対応は CPU 側 (`DX12PassMarkerTrack`) が覚える。

```text
  "Graphics Queue" stopped inside: Frame physical=812 device=1 > View=1 ... > ShadowPass
    also started: GBufferPass
    last finished: DepthPrepass
    not started: LightingPass
```

- `stopped inside` が原因の第一候補。GPU は前のパスを待たずに次を始めるので、`also started` は巻き込まれただけのことが多い
- `finished every pass it had started` のキューは止まっていない。別のキューを待っている、コピーキューで止まった、区間の外で止まった、のどれか
- 始まりは「前の命令が始まった後」(`MARKER_IN`)、終わりは「前の命令がすべて終わった後」(`MARKER_OUT`) に書かれる
- 描画キューと非同期コンピュートキューが対象。コピーキューには区間が無いので書かない
- 覚えるのは 1 つのキューにつき直近の 4096 区間。番号は 32 bit で一周するが、最後に渡した番号との差で読むので取り違えない
- GPU が対応していない、または PIX の GPU キャプチャーを読み込んでいるときは使わない。描画には影響しない
- 負荷は 200 区間のフレームで約 0.03 ms (消去だけのとき。RTX 4070 / Release、2026-12-30)。前のパスと重なって動く計算を並べても、重なりは崩れず、差はばらつきの範囲だった。小さいので既定で使う。ゲームの画面では測っていない

### DRED

- 既定では PIX の区間の始まりと終わりだけを記録する。区間は描画グラフのパスごとにあるので、D3D12 が記録を残せば、止まったパスまでは既定のまま分かる。命令まで絞るときに `FBZZ_DRED=full` を使う
- 負荷は、消去だけを行う 200 区間のフレームで、DRED を止めたときより 1 フレームあたり約 0.04 ms 長い (RTX 4070 / Release、2026-12-30)。`full` もこの条件ではほぼ同じだった
- PIX の GPU キャプチャーを読み込んでいるときは記録しない。計測に余分な命令を混ぜないため
- 記録がまだ読めないときは、20 ms 間隔で最大 3 秒ほど読み直し、待った時間もログに出す
- **止まったパスの名前が出ないことがある。** RTX 4070 (ドライバー 610.88、2026-12-30) で終わらない計算を流すと、理由は `DXGI_ERROR_DEVICE_RESET` になり、3 秒待っても進み具合は空だった。試験用の `ID3D12Device5::RemoveDevice` でも同じく空になる。どちらの場合も、自前の目印は残って止まったパスを示した (終わらない計算の方は、組み込む前の試作で確かめた)

## 検証メッセージ

検証レイヤーのメッセージは、`ID3D12InfoQueue1::RegisterMessageCallback` で受け取り、起きた瞬間にログへ出す。誤用した呼び出しと同じスレッドで届くので、前後のログからどの処理が原因かが分かる。

- デバッガーの出力窓へは書かせない (1 件ごとにミリ秒級の費用がかかる)。`SetMuteDebugOutput` は絞り込みに従う受け取りまで止めるので、`D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS` で登録し、情報だけのメッセージは受け取った側で捨てる
- 番号も本文も同じものは 3 件、番号が同じものは 32 件まで出し、残りは数だけ数えて終了時に出す
- デバッガーを付けているときは、エラー以上でその呼び出しの場所に止まる
- 随時の受け取りに対応しない古い検証レイヤーでは、終了時にまとめて出す

## テスト

- CPU だけで動くもの: `ResourceDebugNameTest`・`DX12DeviceRemovedReportTest`・`DX12PassMarkerTrackTest`・`ValidationMessageFilterTest`
- 実 GPU が要るもの (`FBZZTestsGraphicsStandalone`): `DX12ObjectNamingTest`・`DX12DiagnosticsTest`
  - 止まったパスの名前は、約 0.25 秒ぶんの短い計算の途中で `RemoveDevice` を呼んで確かめる。GPU は固めない。1 回の長い計算では、`RemoveDevice` が終わりまで待つので試せない
  - 検証メッセージは Development で `FBZZ_GPU_VALIDATION=1` を付けて動かす
  - 本物のハングは `FBZZ_TEST_ALLOW_GPU_HANG=1` を付けたときだけ試す。画面が数秒から 20 秒ほど止まり、ほかのアプリが落ちることもあるので、作業中のものを保存してから動かす

## 参考

- [Use DRED to diagnose GPU faults](https://learn.microsoft.com/en-us/windows/win32/direct3d12/use-dred)
- [Device Removed Extended Data (DRED)](https://microsoft.github.io/DirectX-Specs/d3d/DeviceRemovedExtendedData.html)
- [D3D12_WRITEBUFFERIMMEDIATE_MODE](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_writebufferimmediate_mode)
- [ID3D12Device3::OpenExistingHeapFromAddress](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device3-openexistingheapfromaddress)
- [ID3D12InfoQueue1::RegisterMessageCallback](https://learn.microsoft.com/en-us/windows/win32/api/d3d12sdklayers/nf-d3d12sdklayers-id3d12infoqueue1-registermessagecallback)
- [ID3D12Object::SetName](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12object-setname)
