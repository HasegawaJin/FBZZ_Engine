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

### 申告と実体を同じ ID で結ぶ

資源は種別つきの ID (`GraphResourceId<Tag>`、[GraphResourceId.hpp](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/GraphResourceId.hpp)) で指す。
`PassBuilder`（Setup）で申告した ID だけが `PassResources`（Execute）から引ける。
ID → 実ハンドルの対応は `RenderPipeline::DeclareTarget` / `DeclareTexture` などが
申告と一緒に受け取り、`Execute()` の冒頭で登録簿へ流す。
**申告と実体を別々に書く経路は残っていない。**
グラフの内部 (宣言・計画・寿命・構成テキスト) はこれまでどおり ID の名前で照合するので、型付きにしても計画の結果は変わらない。

#### ID の種別と口

種別は実体のハンドルと同じタグで表す。宣言の口と取り出し口は、種別の合う ID だけを受ける (テクスチャの口にバッファの ID を渡すとコンパイルが止まる)。

| 種別 | ID の型 | 宣言 (RenderPipeline) | 取り出し (PassResources・登録簿) |
|---|---|---|---|
| 描画先 | `GraphTargetId` | `DeclareTarget`・`DeclareTransientTarget` | `Target` |
| テクスチャ | `GraphTextureId` | `DeclareTexture`・`DeclareTransientTexture` | `Texture` |
| バッファ | `GraphBufferId` | `DeclareBuffer` | `Buffer` |
| 構造化バッファ | `GraphStructuredBufferId` | `DeclareStructuredBuffer` | `StructuredBuffer` |
| 加速構造 | `GraphAccelId` | `DeclareAccelerationStructure` | `AccelerationStructure` |

申告 (`Read`・`Write`・`ReadWrite`) はどの種別も受けるが、目的 (`PassBuilder::Purpose`) は種別に合うものだけを受ける (`IsGraphAccessAllowed`)。

| 目的 | 向き | 使える種別 |
|---|---|---|
| 書かない | 読む・書く・読み書き | 加速構造以外 |
| `SHADER_READ` | 読む | 描画先・テクスチャ・バッファ |
| `UAV` | 書く・読み書き | テクスチャ・バッファ |
| `TRACE_READ` | 読む | 加速構造 |
| `BUILD_INPUT` | 読む | バッファ・加速構造 (TLAS が読む BLAS) |
| `AS_WRITE` | 書く | 加速構造 |

`SetAutoTarget` は `GraphTargetId` だけを受ける (加速構造やテクスチャを描画先にできない)。`SetOutputs(a, b, ...)` は種別の混ざった ID を並べられる。

#### ID の作り方

- **名前付きの定数にする**: `inline constexpr GraphTextureId BLOOM{"Bloom"};` のように 1 か所に置き、使う側は定数を渡す。ビュー共通は `resname::` ([ResourceNames.hpp](../../Projects/Graphics/include/Graphics/Frame/Resources/ResourceNames.hpp))、レイ追跡は [RayResourceNames.hpp](../../Projects/Graphics/include/Graphics/Features/RayTracing/RayResourceNames.hpp)、1 ファイルだけで使う資源はそのファイルの `constexpr` 定数。呼び出しの場で `GraphTextureId{"..."}` と書くと AgentLint の `graph-resource-literal` が ERROR にする (テストは対象外)。
- **実行時に数が決まる資源は番号付きの並び**: `GraphResourceSeries<Tag>` (`BLOOM_CHAIN`・`TAA_PHASE_HISTORIES`・`RAY_READ_BUFFERS`・`RAY_BOTTOM_LEVELS` など)。`At(i)` が `"BloomChain3"` のような名前の ID を返す。番号ごとに別の資源として宣言・申告するので、宣言の数は今までと同じ。名前はプロセスの終わりまで生きる表に登録されるので、返った ID は保存してよい。
- **前フレームの面と組になる資源**: `GraphHistoryId<Tag>` (`RAY_REFLECTION_SURFACE`・`RAY_REFLECTION_HISTORY`・`RAY_GAME_HISTORY`)。`Current()` が今フレームに書く面、`Previous()` が前フレームに書いた面。2 つは別の資源として宣言し、毎フレームの入れ替えは実体の持ち主が行う (名前は入れ替えない)。
- ID は名前を借りるだけで持たない (`std::string_view` と同じ)。定数と番号付きの並びの名前は消えないので保存してよい。外部から受け取った文字列 (Render Pass Viewer が選んだ名前など) から作る ID は、その場で使い切る。
- ID から名前を取り出す口は `Name()` だけ。名前で扱う外部 (Render Pass Viewer・撮影・構成テキスト・保存されたパスの上書きの `extraReads`) はこれを使う。

```cpp
// 宣言 (ビューを組む側)
pipeline.DeclareTransientTexture(resname::BLOOM, desc);
for (uint32_t i = 0; i < mips; ++i) {
    pipeline.DeclareTransientTexture(resname::BLOOM_CHAIN.At(i), mipDesc);
}
// 申告 (Setup)
builder.Read(resname::HDR).Write(resname::BLOOM);
builder.Read(resname::RAY_SCENE_TLAS, PassBuilder::Purpose::TRACE_READ);
// 取り出し (Execute)
const auto bloom = resources.Texture(resname::BLOOM);
```

### 加速構造の構築のパス (RT-1、2026-12-12)

BLAS・TLAS の構築は、TLAS を読むビューのグラフの中のパス (`RayBlasBuildPass`・`RayTlasBuildPass`、`src/Features/RayTracing/Passes/RayAccelerationBuildPasses.hpp`) で行う。入れ子に別のグラフを実行する口 (旧 `RenderPipeline::ExecuteNested`) は無い。

- 申告: BLAS の構築は頂点 (とインデックス) を `BUILD_INPUT` で読み BLAS を `AS_WRITE` で書く。TLAS の構築はすべての BLAS を `BUILD_INPUT` で読み TLAS を `AS_WRITE` で書く。レイを飛ばすパスは同じ TLAS の ID を `TRACE_READ` で読むので、RAW の依存だけで「BLAS → TLAS → トレース」の順に並ぶ。
- 加速構造は外部の資源として宣言する (external・非 transient・`allowAliasing=false`)。ヒープへ置かず、他の資源と領域を共有しない。
- 構築は 1 つの AS につき 1 度しか記録できないので、構築のパスは `AllowCulling()` が false (出力へ寄与しなくても除外しない)。
- 構築を予約するのはシーン単位の持ち主 `RayTracingScene` で、パスを足すのは「このフレームで最初にその TLAS を取り込むビュー」のグラフだけ (`RayTracingScene::AddPendingBuilds`。足した時点で予約を消す)。同じフレームの後のビューは構築済みの TLAS を `TRACE_READ` で読むだけ。
- 構築が拒まれた AS は未構築のまま残り、それを読むディスパッチはバックエンドが拒む (従来の反射・ラスタへ戻る)。次のフレームの準備が IsBuilt を見て作り直す。
- 確かめ方: `RayTracingSceneTest` (偽のデバイス `Tests/Graphics/Fixtures/FakeRayTracingDevice.hpp`) が、パスの順・2 つ目のビューに構築が入らないこと・AS がヒープへ置かれないこと・作る AS と表の中身を固定する。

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

中間資源 (HDR・LDR・ブルーム・AO・速度など) はグラフが所有し、寿命の重ならないものどうしを同じヒープの同じ領域へ置く。
置き場所の計算は `PackTransientItems` (RenderGraphPacking.hpp) で、GPU に触らない純粋関数。大きいものから順に、寿命が重なる相手と衝突しない最も低い位置へ置く。
形や種類が違っても共有してよい。配置の単位は D3D12 の要求に合わせ 64KiB (MSAA は 4MiB)。
ヒープは Tier 2 なら全種類をまとめて 1 つ、Tier 1 なら種類別 (RT/DS・非 RT/DS テクスチャ・バッファ) に 1 つずつ。
実体 (`CreatePlacedResource`) とヒープは、計画の指紋 (資源の記述・出力・パスの構成) が変わったときだけ作り直す。毎フレームの確保は無い。
共有する資源の最初の使用では、エイリアシングバリアを出し、描画先と深度は Discard してから使う。構成テキストの `heap=` / `offset=` / `placed=` / `shared` と `peak=` で配置を確かめられる。

#### ビューをまたぐヒープの共有

ヒープは 2 種類ある (`RenderGraphHeapLayout::shared`)。
- **共有ヒープ**: Game View・Scene View・撮影など、同じグラフィックスキューへ順に提出されるビューが 1 組を使い回す。持ち主はビューではなく `TransientHeapPool` (`ResourceManager` ごとに 1 つ)。各ビューの計画が「自分の必要量」を申告し、ヒープの大きさは全ビューの必要量の最大。最大が変わったときだけ作り直し (前のヒープは GPU が使い終わるまで遅延解放)、そのヒープへ置いた各ビューの実体は、次の `TransientResources::Realize` が epoch の違いで気づいて置き直す。ビューの再計画 (`TransientResources::Reconcile` の置き直し) と解像度の変更 (`RenderPipeline::ReleaseForResize` → `TransientResources::ReleasePlacement`。パイプラインは作り直さずに持ち続ける) では、申告者の番号を持ち続けて必要量だけを置き換えるので、ビューが 1 つだけでも、必要量の最大が変わらなければ共有ヒープは作り直されない。申告を取り下げるのはビューの破棄 (`RenderPipeline::ReleaseViewResources` → `TransientResources::Release`) だけで、最後の申告者が去ると共有ヒープも返す。
- **専用ヒープ**: `allowAliasing=false` の資源だけ。そのビューだけが使い、他の資源ともビューとも領域を共有しない。

各ビューの配置は位置 0 から詰め、フレーム全体で寿命を解析し直すことはしない。ビューの境目では、共有ヒープの資源が最初の使用の前に毎フレーム aliasing barrier (と Discard) で活性化され、前のビューの資源から切り替わる。

共有してよい前提 (RenderSystem と DX12 の実装で確認済み):
- `RenderSystem` は 1 つのスレッドから 1 ビューずつ呼ばれ、描画命令は呼ばれた順に同じキューへ並ぶ。ビューの中の一時資源はそのビューの最後のパスで死ぬ。
- 非同期コンピュート (AO) は `EndAsyncCompute` で描画キューがすぐ完了を待つので、後のビューと重ならない。ただしキューをまたぐ共有の順序づけは持たないので、その資源は専用ヒープに置く。
- 別キュー・並列に実行するビューが現れたら共有してはならない (その資源は `allowAliasing=false` にする)。

グラフの後に読まれる資源は共有から外す。デバッグオーバーレイ (パスビューア) が読む HDR・LDR は、`graph.passViewerEnabled` のときだけ `allowAliasing=false` で宣言し、`TransientResources::FindPersistentTarget` が専用ヒープの資源だけを返す。Render Pass Viewer の撮影 (プレビュー・ギャラリー) はパスの完了フックの中で自分の描画先へ写すので、共有のままでよい。
GBuffer はグラフの外 (デバッグ表示・レイ反射・パストレース) からも読まれるので、ビューが所有し、必要な設定のときだけ確保する。

`SchedulePolicy::MinimizeLifetimes` は同時生存数を減らす方向へ実行順を寄せるので、ヒープの最大使用量を下げる。

### `LambdaPass` の扱い

**描画パスの登録には使わない。** 名前や読み書きの先が実行時に決まるパスも、コンストラクター引数を持つ型付きパスで書ける。
ユーザーシェーダーの効果は効果ごとの名前と添字を持つ `CustomHdrPass`・`CustomPostProcessPass`、選択の輪郭はチェーンの中の読む先・書く先を持つ `SelectionOutlinePass` にした (どちらも 2026-12-12)。
Composite や FXAA などの型付きパスには、組み立て時に確定したリソース名を渡し、`Setup()` で申告する。
LDR チェーンは、上書きで無効になった効果を外したあとに中継先と最終の書き手を決める。

`LambdaPass` (`RenderPipeline::AddRawPass`) が残るのは、テストの観測用のパスだけ。最後まで残っていた RayTracing の BLAS・TLAS の構築も、RT-1 (2026-12-12) で `RayBlasBuildPass`・`RayTlasBuildPass` にした (下の「加速構造の構築のパス」)。
申告は型付きのパスと同じ `PassBuilder` へ書く関数で渡す (`AddRawPass(name, [](PassBuilder& builder) { builder.Read(...); }, body)`)。文字列の並びで申告する口は無い。
それ以外の場所でラムダ登録を書くと AgentLint の `raw-pass-registration` が ERROR にする (許可表は `Projects/DevTools/AgentLint/graphicsPassInputs.mjs`)。

型付きにする理由は美意識ではない:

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
