<!-- @file    render-graph.md -->
<!-- @brief   描画パスの依存解決、寿命解析、DX12 との責務分担。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-09-16 -->

# RenderGraph の依存解決と責務

Engine が Scene を `RenderScene` へ抽出し、Graphics の `RenderPipeline` がパスを登録・実行する。`RenderGraph` は資源アクセスから実行計画を導く (宣言・計画・実行・ブラックボードの 4 クラスに分かれている: [graphics-library.md 6.2.3](graphics-library.md))。DX12 の資源状態と GPU への記録はバックエンドが扱う。 [RenderGraph](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraph.hpp) · [RenderPipeline](../../Projects/Graphics/src/Features/Pipeline/RenderPipeline.cpp) · [Graphics の境界](graphics-library.md)

---

## 担っていること

### 実行順を依存から導く

登録順が持つ役目は 2 つだけ。

1. 同じリソースへ複数のパスが書くときの **世代の順序**（Sky は Geometry の上に描く）
2. 依存が何も言っていないときの **タイブレーク**（`SchedulePolicy::RegistrationOrder`）

どちらも意図であって偶然ではないので、そこだけは登録順に従う。それ以外の順序は
申告された依存が決めるため、生産者を消費者より後ろに登録しても正しく並ぶ。

RAW / WAW / WAR はリソースの「世代」の上で張り分ける。生存判定（デッドパスカリング）は
**RAW だけ**を辿る — WAW / WAR は順序の制約であって必要性ではないため。

### 申告と実体を同じ名前で結ぶ

`PassBuilder`（Setup）で申告した名前だけが `PassResources`（Execute）から引ける。
名前 → 実ハンドルの対応は `RenderPipeline::DeclareTarget` / `DeclareTexture` が
申告と一緒に受け取り、`Execute()` の冒頭で登録簿へ流す。
**申告と実体を別々に書く経路は残っていない。**

### Plan のキャッシュ

構成（リソース記述・出力・パス名・accesses・allowCulling・スケジュール方針）の
FNV-1a 指紋が前フレームと一致すれば、依存解決・カリング・寿命解析をまるごと省略して
前フレームの結果を注入する。指紋に混ぜ忘れた項目は「変わっても同じ鍵」になり、
古い実行順を使い回す故障になる。`RenderPipelineTests` が項目ごとに固定している。

---

## 意図的に作っていないこと

### グラフ駆動のリソース状態遷移（バリア）

DX12 の `DX12StateTracker` がリソースごとの状態を追跡する。束縛時に `QueueTransition` で集め、必要な時点で `ResourceBarrier` にまとめて発行する。 [DX12StateTracker](../../Projects/Graphics/src/RHI/Platform/DX12/Commands/DX12StateTracker.cpp)

非同期コンピュートへ渡すための一括 `COMMON` 遷移では、保留中の遷移を先に更新し、残りの追跡中リソースを一巡して追加する。既存遷移の順序を保ち、各リソースを処理するたびに保留列を探し直さない。

グラフ駆動のバリアはこの上に乗る **最適化**（冗長な遷移の除去、split barrier、
パス跨ぎのバッチ）であって、欠けている土台ではない。現状で正しく動いているものを
二重化する利得が無いので作っていない。

やるとすれば `ExecutionReport` に遷移列を足し、DX12 側でそれを消費して
`DX12StateTracker` の束縛時追跡を置き換える形になる。**着手の条件は
「冗長なバリアが実測でフレーム時間に出ていること」**。

### 一時資源のヒープ配置 (オフセット詰め)

1 ビューの中間資源 (HDR・LDR・ブルーム・AO・速度など) はグラフが所有し、寿命の重ならないものどうしを同じヒープの同じ領域へ置く。
置き場所の計算は `PackTransientItems` (RenderGraphPacking.hpp) で、GPU に触らない純粋関数。大きいものから順に、寿命が重なる相手と衝突しない最も低い位置へ置く。
形や種類が違っても共有してよい。配置の単位は D3D12 の要求に合わせ 64KiB (MSAA は 4MiB)。
ヒープは Tier 2 なら全種類をまとめて 1 つ、Tier 1 なら種類別 (RT/DS・非 RT/DS テクスチャ・バッファ) に 1 つずつ。
実体 (`CreatePlacedResource`) とヒープは、計画の指紋 (資源の記述・出力・パスの構成) が変わったときだけ作り直す。毎フレームの確保は無い。
共有する資源の最初の使用では、エイリアシングバリアを出し、描画先と深度は Discard してから使う。構成テキストの `heap=` / `offset=` / `placed=` / `shared` と `peak=` で配置を確かめられる。

非同期コンピュートで使う資源は同じキューの中でしか共有できないため、領域の共有を許さない (`allowAliasing=false`)。キューをまたぐ共有は今後の課題。
GBuffer はグラフの外 (デバッグ表示・レイ反射・パストレース) からも読まれるので、ビューが所有し、必要な設定のときだけ確保する。

`SchedulePolicy::MinimizeLifetimes` は同時生存数を減らす方向へ実行順を寄せるので、ヒープの最大使用量を下げる。

### `LambdaPass` の全廃

**到達不可能なので目指さない。**
選択輪郭やユーザーシェーダーの登録では、ホストから渡された `std::function` や効果ごとの名前をラムダ経路へ渡す。
Composite や FXAA などの型付きパスには、組み立て時に確定したリソース名を渡し、`Setup()` で申告する。
LDR チェーンは、上書きで無効になった効果を外したあとに中継先と最終の書き手を決める。

`LambdaPass` は移行中の足場ではなく **恒久的な第 2 の登録形式**。

ただしエンジン自身のパスは型付き（`IRenderPass`）にする。理由は美意識ではない:

> ラムダで登録すると申告が `RenderSystem.cpp` に残り、本体のあるファイルから
> 200 行以上離れる。本体が新しいテクスチャを読み始めても申告を直す場所が視界に入らない。

実際に `TerrainRenderPass` と `DeferredLighting` で「読んでいるのに申告していない」が
起き、どちらも型付きへ移す作業の中で見つかった（`TerrainRenderPass::Setup` のコメント参照）。
**申告を本体の隣へ置けるものは置く**、が方針。

---

## 変更したときの確かめ方

`RenderGraph::DescribeLastPlan()` は直前の Plan を「差分の取れるテキスト」にする
（実行順・カリング・エイリアス割り当て。計測値は入れない — 毎フレーム変わると差分が
意味を失うため）。`RenderPipeline::LastPlanDescription()` から取れ、
構成が変わったフレームだけ更新される。

パスを移設・整理したときは **前後で 1 回ずつ保存して差分を見る**。
同一なら挙動不変が証明でき、違っていればそれが申告漏れ。
絵を見ても「実行順が変わったこと」は分からないので、これが唯一の手掛かりになる。

エディターからは `Render Pass Viewer` の 3 タブで見る。

| タブ | 見えるもの |
|---|---|
| Passes | 実行順・CPU / GPU 時間・選択パス直後の画像・パス単位の上書き |
| Graph | 依存の深さを列にしたノード図。辺は申告から導出した RAW 依存 |
| Resources | フレーム末尾の全リソース。申告と実体の食い違いをバッジで表示 |
