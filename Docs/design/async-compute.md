# 非同期コンピュートキュー

画面空間の Compute (AO・Bloom・SSR) を描画キューと別のキューへ出し、ジオメトリ描画と重ねて走らせる。

## 1. 今の形

DX12 のキューは 3 本ある (`DX12FrameSync.hpp` の `GetCommandQueue` / `GetComputeCommandQueue`、転送は `DX12UploadQueue`)。

| キュー | 用途 |
|-------|------|
| `m_commandQueue` (DIRECT) | 描画と、描画グラフが描画キューに割り当てた Compute |
| `m_computeQueue` (COMPUTE) | 描画グラフが非同期コンピュートに割り当てたパス (今は AO だけ) |
| `m_copyQueue` (COPY) | テクスチャの非同期転送だけ |

どのパスをどのキューで走らせ、どこで受け渡し・待つかは描画グラフの計画が決める (2026-12-13、T5)。正本は [render-graph.md「キューの割り当て」](render-graph.md)。ここには、列を割る理由と DX12 の制約だけを残す。

## 2. 重ねるには列を割る必要がある

キュー間の同期は「投入した順」でしか効かない (`ID3D12CommandQueue::Wait`)。描画を最後に 1 回投入するだけでは、

- コンピュートを先に投入 → 描画がその完了を待つ → **直列のまま**
- 描画を先に投入 → コンピュートは描画の完了を待つ → **直列のまま**

にしかならない。重ねるには、描画の列を **[生産者] | [重ねる描画] | [消費者]** に割り、その間でコンピュートを走らせる。

```
描画キュー   : [ Shadow → GBuffer ]─Signal(F)─[ DepthCopy → ContactShadows ]─Wait(G)─[ Lighting → ... ]
                                     ↘ Wait(F)                  Signal(G) ↗
コンピュート :                       [ AO → AOBlur ]
```

計画の `QUEUE_BEGIN` が 1 つ目の割れ目 (描画の Signal とコンピュートの Wait)、`QUEUE_END` がコンピュートの Signal、`QUEUE_WAIT` が 2 つ目の割れ目 (ここまでの描画を投入してから描画の Wait) になる。
`SplitGraphicsList()` が «閉じて投入し、同じアロケーターで開き直す» を行う。アロケーター自体は
フレーム末まで Reset しないので、投入済みのリストが参照している記録メモリは生きたまま残る。

### 列を割ると消えるもの

`ID3D12GraphicsCommandList::Reset` はパイプライン状態を全部落とす。**描画先・ビューポート・シザー・
ルートシグネチャ・PSO・ディスクリプタヒープが既定へ戻る**。`DX12Renderer` は「直前に何を束縛したか」を
覚えて冗長な設定を省いているので、割った直後にその記憶を捨て (`DX12RootBindingCache::Invalidate`)、
描画先のビューを状態を変えずに張り直す (`DX12RenderTargetBinder::RebindAfterListSplit`)。

## 3. キューをまたぐリソースの状態

COMPUTE キューが扱える状態は限られている。`PIXEL_SHADER_RESOURCE` / `RENDER_TARGET` /
`DEPTH_WRITE` はコンピュートキューでは**遷移も使用もできない**。

@see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-layout-compatibility «Command Queue Layout Compatibility»

以前は区間へ入る前に追跡中のリソースをまとめて `COMMON` へ落としていた («全部 COMMON»)。今は描画グラフの申告から、
区間が触る面だけを描画キューの側で区間の使い方へ切り替えてから渡す (宣言漏れは状態の追跡が «申告漏れ» として数えて警告する)。
規則は [render-graph.md「キューの割り当て」の「受け渡しのバリア」](render-graph.md)。

## 4. どの区間を非同期にするか

最初に載せたのは AO (`SSAO` / `GTAO` とそのブラー)。入出力が曖昧さなく、CS だけで閉じているため。
パスは Setup で `UseQueue(GraphQueue::ASYNC_COMPUTE)` と望むだけで、重なる窓 (どの描画と並べ、どこで待つか) は計画が依存から決める。
得になるかは §5 の測定で決める。重なる窓が足りなければ、区間を動かすのではなく**パス順の方**を見直す (AO を Shadow と重ねる等)。

## 5. 既定は無効

`RenderSettings::asyncCompute` は既定 false。環境変数 `FBZZ_ASYNC_COMPUTE=0` でも落とせる。

- 重ねても**絵は 1 ピクセルも変わらない**こと (Playtest の基準画像が on / off で一致する) が先
- 速くなったかは on / off の GPU 時間で比べる。既定で入れるのはその数字が出てから
- 検証レイヤー (`FBZZ_GPU_VALIDATION`) を有効にして、キューをまたぐ状態遷移の警告が 0 であること

## 6. やらないこと

- **コマンドリストの並列記録**。ここで足すのは「列を割る」までで、割った各列は今までどおり 1 スレッドが
  順に記録する。並列記録は `IRenderer` を `ICommandContext` ベースへ作り替える別の話で、40 ある描画パス
  すべての API が変わる
- **コンピュートキューの GPU 計測**。タイムスタンプはキューごとに別のクエリヒープと周波数が要る。
  区間の得失は当面「フレーム全体の GPU 時間」で見る

## @see

- `Docs/design/render-graph.md` — パスの依存申告。どの区間が独立かはここが正本
- `Docs/design/gpu-instancing.md` — 同じ «測ってから既定にする» 手順
- [Multi-engine synchronization](https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization) — キュー間のフェンスと状態の契約
