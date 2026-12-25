<!-- @file    render-graph.md -->
<!-- @brief   描画パスの依存解決、寿命解析、DX12 との責務分担。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-09-16 -->

# RenderGraph の依存解決と責務

Engine が Scene を `RenderScene` へ抽出し、Graphics の `RenderPipeline` がパスを登録・実行する。`RenderGraph` は資源アクセスから実行計画とパスごとのバリアの並びを導く (宣言・計画・実行・ブラックボードの 4 クラスに分かれている: [graphics-library.md 6.2.3](graphics-library.md))。API のバリアへの変換・グラフの外の資源の状態・GPU への記録はバックエンドが扱う。 [RenderGraph](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraph.hpp) · [RenderPipeline](../../Projects/Graphics/src/Features/Pipeline/RenderPipeline.cpp) · [Graphics の境界](graphics-library.md)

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
| `SHADER_READ` | 読む | 描画先・テクスチャ・バッファ (描画先は色と深度の両方の面) |
| `COLOR_READ` | 読む | 描画先だけ。色の面だけを読む (深度の面は切り替えない) |
| `DEPTH_READ` | 読む | 描画先だけ。深度の面だけを読む (色の面は切り替えない) |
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

フレームごとに実体が入れ替わる資源は、名前を固定して実体の方を回す。名前が回ると構成が毎フレーム変わり、
計画の省略が一度も効かない (2026-12-24: TAA の位相履歴を位相の番号で呼んでいたため、TAA を使うビューはどれも
毎フレーム計画を作り直し、一時資源の置き場所を描画スレッドへ問い合わせる待ちまで毎フレーム乗っていた)。
位相履歴は `TaaHistoryResources::PhaseHistoryByAge` で «何フレーム前の位相か» の番号へ直して申告する。
`TransientMemoryMeasureTest.PlanIsReusedWhileTaaPhaseHistoriesRotate` が固定する。GPU のパス別の計測も
計画の世代が続くことを前提にするので、同じ条件で効く。

### バリアの事前計算 (T4、2026-12-12)

バリアは計画が申告から決め、実行のときは決めた並びを描画器へ渡すだけにした。描画器は束縛のたびにグラフの資源の状態を決め直さない (二重に決めない)。

**計画で作るもの** (`RenderGraphPlanner::PlanBarriers`、[RenderGraphBarriers.cpp](../../Projects/Graphics/src/Frame/RenderGraph/RenderGraphBarriers.cpp)。型は [GraphBarrier.hpp](../../Projects/Graphics/include/Graphics/RHI/Commands/GraphBarrier.hpp))

- `RenderGraphExecutionReport::passBarriers` (パスの添字 → そのパスの直前に出す並び) と `exitBarriers` (最後のパスの後)。資源は寿命の一覧の添字で指す。
- 使い方 (`GraphResourceUse`) は申告から決まる。描画先は書くなら `RENDER_TARGET` (色は描画先、深度は深度の書き込み)、読むなら `SHADER_READ`。テクスチャは書くなら `UNORDERED_ACCESS`、読むなら `SHADER_READ`。`SHADER_READ` はどの段階 (ピクセル・コンピュート・レイ) が読んでも切り替え直さない形 (従来の状態ではピクセルとそれ以外の両方の読み取り)。
- **面ごとに追う (T4b、2026-12-12)**: 計画は資源の面 (`GraphResourcePlane` の `COLOR`・`DEPTH`) ごとに使い方を追い、バリア 1 本 (`RenderGraphBarrier`・`GraphBarrierCommand`) は面 1 つを指す。描画先の色の面が複数 (MRT) でも 1 つの `COLOR` として扱う。資源が持つ面は宣言から決まる (`colorCount` が 0 なら深度だけ、`withDepth` が無ければ色だけ、テクスチャは `COLOR` だけ)。
  - 読む申告は目的で面を選べる。`Read(id, Purpose::COLOR_READ)` は色の面だけ、`Read(id, Purpose::DEPTH_READ)` は深度の面だけを読み取りへ切り替え、もう片方の面は前のパスが残した使い方のまま。目的を書かない読み (と `SHADER_READ`) は両方の面。例: ブルームは HDR の色だけ、TAA・デカールの深度のコピーは HDR の深度だけを読むので、HDR の深度の面は描画先のまま残り、次に HDR へ描くパスの前で戻す切り替えが要らない。
  - 書く申告は面を選べない。描画先を束縛すると色と深度の両方が出力になるため。
  - 同じパスが同じ面を何度か申告したら 1 つにまとめ、書く使い方を優先する (色だけ読む + 深度だけ読む = 両方の面を読む)。
  - 影のアトラスとライトクッキーのアトラスを読む申告は `DeclareLightAtlasReads` (`Features/Geometry/Lighting/LightAtlasReads.hpp`)、水の媒質のアトラスと水面の境界のマスクは `DeclareWaterMediumRead`・`DeclareWaterInterfaceRead` (`Features/Geometry/Surfaces/WaterOpticsReads.hpp`) の 1 か所にまとめた。クッキー・水のアトラスは色の面だけを読む。
- **使わない申告を出さない (T4b)**: 計画は申告どおりに切り替えるので、束縛しない資源の申告はそのまま無駄なバリアになる。条件によって使わない資源は、その条件で申告を分ける。
  - `LightCookiePass` は焼き直しが要るフレームだけグラフに載る (`IsEnabled(const Inputs&)`)。焼き直しの要否は前回焼いた内容との比較で決まり Plan の部品に置けないので、Plan を持たず毎フレーム判断する。焼かないフレームはクッキーのアトラスを描画先へ切り替えない。
  - `DecalPass` は、受けるレイヤーを絞るデカールがあるときだけ `DECAL_MASK` を書くと申告する (Inputs のデカールの一覧を見る)。
  - ブルームの足し戻しの連鎖は最小段を使わないので、`kBloomUpChainCount` (= `kBloomMipCount - 1`) 段だけを宣言・申告する。
  - 申告の変化は計画の指紋 (accesses の目的を含む) に入るので、申告が変わったフレームは計画を作り直し、同じ申告が続くフレームは計画を省く。`TransientMemoryMeasureTest.CookieAtlasIsSwitchedOnlyOnBakeFramesAcrossSkippedPlans` が «焼く → 焼かない (作り直す) → 焼かない (省く) → 焼き直す» を固定する。
  - 影のアトラスは影のパスが毎フレーム消去で束縛し、読むパスも描くものがあれば束縛するので、条件を付けずに申告する。空のシーンでは読むパスが束縛しないので切り替えが無駄になるが、これは描画が無いときだけの偏り。
- 並べ方: 前のパスが残した使い方と同じなら何も出さない (読み → 読み、描画先 → 描画先)。UAV → UAV の書き込みの順序は、Dispatch ごとに描画器が出す UAV バリアが受け持つ。同じパスの前の並びは 1 回の呼び出しで出す。
- ヒープへ置いた資源 (一時資源) は、最初に使うパスの直前に `ALIASING` → `TRANSITION` (`UNDEFINED` → 最初の使い方) → `DISCARD` (最初の使い方が描画先のときだけ) の順で並ぶ。共有ヒープも専用ヒープも毎フレーム同じ並び (計画をフレームで変えないため。専用ヒープの資源の中身はグラフの中で書いてから読むので、毎フレーム捨ててよい)。
- 加速構造はレイアウトを持たないので、遷移ではなく同期 (`AS_SYNC`) だけを並べる。`AS_WRITE` で構築したあと、`TRACE_READ` か `BUILD_INPUT` で読む最初のパスの直前に 1 本 (何本構築しても 1 本)。読まれないまま終わった構築は `exitBarriers` に 1 本。構築ごとに出していた UAV バリア (`DX12AccelerationStructure::Build`) は消した。
- `exitBarriers` は、取り込んだ資源と専用ヒープの資源を外の状態 (`EXTERNAL`) へ返す。共有ヒープの資源は次の持ち主が領域を引き継ぐので返さない。
- バッファ (頂点・インデックス・間接引数・構造化バッファ) は計画しない。申告なしに束縛されることが多く、状態も申告から決まらない (間接引数・頂点など) ので、状態の追跡 (`DX12StateTracker`) が束縛のたびに決める。
- 計画の省略 (Plan のキャッシュ) で計画を使い回すフレームは、並びも作り直さずに使い回す (並びは report の一部)。構成テキストの `barriers <実行順の位置> ...` と `exit ...` の行で並びを確かめられる (`T:面:前>後`・`A:面`・`D:面`・`S`。面は色なら資源名、深度なら `資源名.depth`)。

**実行**

- `RenderPipeline` が持つ `GraphBarrierSubmitter` が、パスの直前とグラフの最後に、資源の名前から今フレームの実体を引いて `IRenderGraphCommands::SubmitGraphBarriers` へ渡す (パスが使う窓口 `IRenderContext` には無い)。実体の無い資源は飛ばす。`ThreadedRenderer` は並びを写して描画スレッドへ積む。
- DX12 (`DX12RendererBarriers.cpp`) は、バリアが指す面の D3D12 の資源 (色の面なら色の各面の資源、深度の面なら深度の資源) ごとに `DX12StateTracker` へ溜め、束縛で溜まっていた分を先に出してから、グラフの分を 1 回で出す。この描画器は描画先の色と深度を別々の D3D12 の資源として作るので、面の切り替えはその資源の全サブリソース (従来の `ALL_SUBRESOURCES`、Enhanced の全範囲) への切り替えになる。深度の資源のステンシルも深度の面に含む。
- Enhanced Barriers (`ID3D12GraphicsCommandList7::Barrier`) は `DX12DeviceFeatures::UsesEnhancedBarriers` が真の機械だけ。対応していても環境変数 `FBZZ_DX12_LEGACY_BARRIERS=1` で従来の `ResourceBarrier` に固定できる (起動ログ `DX12Context: Resource Heap Tier N / Enhanced Barriers=...` に出る)。
- 従来のバリアと Enhanced Barriers を同じ資源に混ぜない ([仕様の Interop with legacy ResourceBarrier](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#interop-with-legacy-resourcebarrier))。Enhanced Barriers で切り替えるのは、`UNDEFINED`・`COMMON`・Enhanced のレイアウトにある資源 (主に一時資源) だけ。従来の状態にある取り込み資源は従来のバリアで切り替える。Enhanced のレイアウトにある資源へグラフの外の束縛・«全部 COMMON» が来たら、先に Enhanced Barrier で `COMMON` へ戻す。
- 領域の引き継ぎは、従来のバリアでは面ごとの aliasing barrier・遷移・`DiscardResource`。Enhanced Barriers には aliasing barrier が無いので、全体の同期 (前の持ち主の書き込みの完了と書き戻し) 1 本と、`UNDEFINED` からの遷移 (`D3D12_TEXTURE_BARRIER_FLAG_DISCARD` つき) で表す ([Resource Aliasing](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#resource-aliasing))。加速構造の同期は、従来のバリアでは資源を指さない UAV バリア、Enhanced Barriers では全体の同期 (`SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE` / `ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE` → `READ`)。
- 前の状態は計画ではなく `DX12StateTracker` が追っている実際の状態から取る。非同期コンピュートやパスの完了フックの読み戻しがグラフの外から状態を変えても、正しく切り替える。

**状態の追跡の役目** ([DX12StateTracker](../../Projects/Graphics/src/RHI/Platform/DX12/Commands/DX12StateTracker.hpp))

- グラフの外の資源 (UI・ImGui・アップロード・グラフの外のパス・バッファ) は、従来どおり束縛のたびに遷移させる。
- グラフが状態を決めた資源は «保持中» で、束縛のときは自動の遷移を出さない。計画の状態で使えない束縛は申告漏れとして数え (`undeclaredUses`)、資源ごとに 1 度だけ警告を出し、保持を外して従来どおり遷移させる (絵は壊さない)。グラフの最後の `EXTERNAL` で保持を外す。
- キューをまたぐ受け渡しも計画の並び (`QUEUE_*`) で行う (下の「キューの割り当て」)。以前の «全部 COMMON» (`QueueTransitionAllToCommon`) は消した。

**数え方**

`DX12StateTracker` が 1 フレームのバリアを、計画から出したもの (graph) と束縛のたびに出したもの (outside) に分け、遷移・aliasing・UAV (加速構造の同期を含む)・Discard・呼び出し回数で数える (`GpuBarrierStats`)。GPU プロファイラーのスナップショットに載り、Profiler の Render Stats と AI バスの `profiler.snapshot` の `barriers` で見られる。`FBZZ_DX12_BARRIER_DIAGNOSTICS=1` なら毎フレーム `DX12_BARRIER_JSON` を標準エラーへ出す。

**split barrier は使っていない**: 前の使い方を始めたパスと切り替えるパスの間が空いている切り替えは少なく (偽の描画器で 1 ビューあたり既定 3 本・高品質 10 本が上限。`Scratch/ReadabilityAudit/Measure-TransientBarriers.md` §6)、分けると呼び出しが増える。GPU の重なりは実機でしか測れないので、T5 (非同期コンピュート) の後に PIX で測ってから決める。

**確かめ方 (キュー)**: 下の「キューの割り当て」の確かめ方を参照。

**確かめ方**: `RenderGraphBarrierTest` (並びの中身・読み → 読みの省略・色だけ / 深度だけを読むパスでもう片方の面を切り替えないこと・同じパスの面の申告のまとめ方・触った面だけを外へ返すこと・面を選ぶ目的は描画先の読みだけ・領域の引き継ぎの順序・加速構造の同期の数・構成テキスト)、`GraphBarrierSubmissionTest` (WARP のデバイスで、保持中の資源に自動の遷移が出ないこと・申告漏れの数え方・従来と Enhanced Barriers の出し分け)、`TransientMemoryMeasureTest` (実際のビューの構成で申告漏れが 0、計画の使い回しで並びも使い回すこと、クッキーを焼くフレームだけアトラスを切り替えること、バリアの数の前後。空のシーンと、影とクッキーを使う物を置いたシーンの両方で、T4 の前の規則・従来のバリア・Enhanced Barriers の 3 通りに数え、«切り替えたのに束縛しなかった面» をパスごとに出す)。

### キューの割り当て (T5、2026-12-13)

パスが走るキュー (描画キュー `GRAPHICS` か非同期コンピュート `ASYNC_COMPUTE`) をグラフが持ち、キューをまたぐ依存とその受け渡し (フェンスの signal / wait とバリア) を計画が決める。描画キューが «本線» で、ほかのキューのパスは本線から «区間» として受け渡されて走る。型は [GraphBarrier.hpp](../../Projects/Graphics/include/Graphics/RHI/Commands/GraphBarrier.hpp) の `GraphQueue`、計画は [RenderGraphQueues.cpp](../../Projects/Graphics/src/Frame/RenderGraph/RenderGraphQueues.cpp)。

**宣言と解決**

- パスは Setup で `builder.UseQueue(GraphQueue::ASYNC_COMPUTE)` と «望む» だけ (`RenderGraphPass::queue`)。今は AO (`GTAOPass`・`SSAOPass`) だけが望む。
- 使えるかはビューを組む側が組み立てのたびに 1 回だけ決める: `RenderPipeline::SetAsyncComputeQueue(設定の geometry.asyncCompute && GraphicsCapabilities::asyncComputeQueue)` (`ViewPipeline.cpp`)。`asyncComputeQueue` は DX12 がコンピュートキューを作れたか (`FBZZ_ASYNC_COMPUTE=0` で止まる)。パスの撮影 (Render Pass Viewer) をするフレームは使わない (撮影はパスの直後に描画キューで写すため)。
- 計画 (`RenderGraphPlanner::PlanQueues`) が `passQueues` (パス → 実際のキュー) を決める。使えない構成と、描画先へ書くパス (コンピュートキューは描画先を扱えない) は `GRAPHICS`。すべて `GRAPHICS` なら、実行順・寿命・配置・バリアの並び・構成テキストは望まないときと 1 文字も違わない。
- 使えるかどうかと望むキューは計画の指紋に入る (`queue:AsyncCompute` / `queue:GraphicsOnly`、`HashPass` のキュー)。

**実行順 (重ねる)**

- 別のキューのパスを `MarkQueueLeaders` が印にし、実行できるようになりしだい (依存元がすべて並んだら) 先に並べる (`PickReadyIndex`)。別のキューへ早く渡すほど、後に並ぶ依存の無い描画キューのパスと重なって走る時間が延びる。印が無ければ実行順は今までと同じ。
- 描画キューのパスは今までどおり登録順の若いものから並べる (別のキューのパスの依存元をまとめて前へ動かすことはしない)。申告に出ない順序の前提 (例: `SkinningCompute` は何も申告しないが、登録順で GBuffer より前に走る) を崩さないため。
- 例 (高品質・GTAO): `... TerrainGBuffer → GTAO (コンピュート) → DeferredDepthCopy → ContactShadows → (待つ) DeferredLighting`。GTAO と同じ GBuffer を読むだけのパスは待たずに重なる。

**区間と待つ位置** (`RenderGraphExecutionReport::queueRuns`)

- 同じキューで続くパスは 1 つの区間にまとめる (受け渡しは区間ごとに 1 回)。
- 描画キューは、区間と資源を取り合う (どちらかが書く資源を共有する) 最初のパスの直前でだけ待つ。両方が読むだけの資源は取り合わない。グラフの最後まで取り合わなければ最後に待つ (次のビュー・フレームへ持ち越さない)。まだ待っていない区間がいくつあっても待ちは 1 回 (キューの中は投入順に終わる)。
- 計画の並びに入る受け渡し: 区間の最初のパスの直前に `QUEUE_BEGIN` (描画キューが signal、コンピュートキューが wait)、区間の後の最初のパスの直前に `QUEUE_END` (コンピュートキューが signal)、待つパスの直前に `QUEUE_WAIT` (描画キューが wait)。構成テキストでは `pass N 名前 queue=ASYNC_COMPUTE` と `Q>:` `Q<:` `W:`。

**受け渡しのバリア** (`RenderGraphBarriers.cpp` の `BarrierSequence`)

- 区間が触る面は、`QUEUE_BEGIN` の前に描画キューの側で、区間の中で最初に使う使い方へ切り替える (一時資源の領域の引き継ぎ `ALIASING` もここ)。区間から戻った面は、待った後に描画キューの側で次の使い方へ切り替える。描画キューはどの状態・レイアウトも扱えるが、コンピュートキューは描画先・深度・ピクセルシェーダーの読み取りを扱えないため ([Command Queue Layout Compatibility](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-layout-compatibility)・[Command Queue Sync Compatibility](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-sync-compatibility))。
- 区間が読むだけの面 (GBuffer) は、両方のキューが読める状態 (従来の状態はピクセルとそれ以外の読み取り、Enhanced は `SHADER_RESOURCE` レイアウト) のまま渡し、重なる間はどちらのキューも切り替えない。同じ状態の資源は複数のキューから読める ([Multi-queue resource access](https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization))。
- 区間が書く面は区間のキューだけが触るので、区間のキューの使い方として切り替える (`GraphBarrierCommand::queue`)。従来のバリアではシェーダーの読み取りをピクセル以外の読み取りにする (`LegacyStateOf(use, plane, queue)`)。コンピュートキューは `PIXEL_SHADER_RESOURCE` を含む状態から切り替えられないため。描画キューが後で読むときは、ピクセルの読み取りを足す切り替えを計画が並べる。
- キューの受け渡し自体の同期とキャッシュの書き戻しはフェンスが受け持つ ([Cross Queue Synchronization](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#cross-queue-synchronization))。COMMON への受け渡しは使っていない (上の規則で両側のキューが扱える状態だけを通るので、余分な遷移を足さない)。

**一時資源の寿命** (`ExtendLifetimesOverQueueRuns`)

- 区間が触る資源は、区間の最初のパスから、描画キューが待つパスの手前まで生きているものとして詰める。重なって走る描画キューのパスの一時資源と同じ領域へ置かない。待った後のパスは領域を使い回してよい。
- そのため AO の資源も共有ヒープへ置く (以前の「非同期コンピュートなら共有しない」特別扱いは消した)。グラフの最後で必ず待つので、後のビューと重ならない。

**実行** (DX12)

- `SubmitGraphBarriers` が並びを先頭から出し、`QUEUE_*` の前に溜めた分をそれまでのリストへ出し切ってから受け渡す (`DX12RendererBarriers.cpp`)。`QUEUE_BEGIN` は描画の列を割り (`SplitGraphicsList`)、コンピュートのリストを開く。`QUEUE_END` はコンピュートのリストを投入して signal するだけで、描画キューは待たない (`DX12FrameSync::EndComputeList`)。`QUEUE_WAIT` は、ここまでの描画を投入してから描画キューに wait を積む (`WaitForSubmittedCompute`)。待たないまま終わったフレームは `SubmitFrame` がフレームのフェンスの前で待つ。
- 列を割ると描画先の束縛が落ちるので、状態を変えずにビューだけ張り直す (`DX12RenderTargetBinder::RebindAfterListSplit`)。
- コンピュートキューを開けなかった (計画と描画器の能力が食い違う) ときは描画キューのまま記録する。区間のバリアも描画キューで出るが、描画キューはどの状態も扱えるので絵は変わらない。
- GPU の計測は、受け渡しで列を割ったパス (区間の最初のパスと待つパス) を未計測にする (別のリストのタイムスタンプは比べられない)。

**拡張点**: 別のパスを載せるには Setup で `UseQueue(GraphQueue::ASYNC_COMPUTE)` と書くだけ。計画 (区間・待つ位置・受け渡しのバリア・寿命) は申告から決まる。載せられるのは、描画先へ書かず、コンピュートキューで記録できる命令だけを使うパス。RT-1b (BLAS/TLAS の構築を compute へ) の手順は [graphics-library.md 8.15](graphics-library.md)。

**確かめ方**: `RenderGraphBarrierTest` (AO が区間になり依存するパスの前で待つ・依存の無いパスが重なる順に並ぶ・使えなければ計画が 1 文字も変わらない・区間の資源が重なるパスの資源と領域を共有しない・続くパスが 1 つの区間になりフェンスが最小・受け渡しのバリアが両側のキューで扱える・描画先へ書くパスは描画キュー・構成テキスト)、`GraphBarrierSubmissionTest.ComputeQueueReadsExcludePixelShaderState` (コンピュートキューだけが読む面の従来の状態)、`TransientMemoryMeasureTest.MeasureAsyncComputeQueue` (実際の高品質のビューで GTAO が区間になり、受け渡しの状態で束縛が足りる (申告漏れ 0)。数は `Scratch/ReadabilityAudit/Measure-TransientBarriers.md` §7)、`DX12RecordingTest.AbortedComputeFrameRejectsNewRecording` (区間を閉じずに終えたフレームの中断)。

### 一時資源のヒープ配置 (オフセット詰め)

中間資源 (HDR・LDR・ブルーム・AO・速度など) はグラフが所有し、寿命の重ならないものどうしを同じヒープの同じ領域へ置く。
置き場所の計算は `PackTransientItems` (RenderGraphPacking.hpp) で、GPU に触らない純粋関数。大きいものから順に、寿命が重なる相手と衝突しない最も低い位置へ置く。
形や種類が違っても共有してよい。配置の単位は D3D12 の要求に合わせ 64KiB (MSAA は 4MiB)。
ヒープは Tier 2 なら全種類をまとめて 1 つ、Tier 1 なら種類別 (RT/DS・非 RT/DS テクスチャ・バッファ) に 1 つずつ。
実体 (`CreatePlacedResource`) とヒープは、計画の指紋 (資源の記述・出力・パスの構成) が変わったときだけ作り直す。毎フレームの確保は無い。
ヒープへ置いた資源の最初の使用の前には、計画のバリアの並びが領域の引き継ぎ (aliasing) を出し、描画先と深度は Discard してから使う (上の「バリアの事前計算」)。構成テキストの `heap=` / `offset=` / `placed=` / `shared` と `peak=` で配置を確かめられる。

#### ビューをまたぐヒープの共有

ヒープは 2 種類ある (`RenderGraphHeapLayout::shared`)。
- **共有ヒープ**: Game View・Scene View・撮影など、同じグラフィックスキューへ順に提出されるビューが 1 組を使い回す。持ち主はビューではなく `TransientHeapPool` (`ResourceManager` ごとに 1 つ)。各ビューの計画が「自分の必要量」を申告し、ヒープの大きさは全ビューの必要量の最大。最大が変わったときだけ作り直し (前のヒープは GPU が使い終わるまで遅延解放)、そのヒープへ置いた各ビューの実体は、次の `TransientResources::Realize` が epoch の違いで気づいて置き直す。ビューの再計画 (`TransientResources::Reconcile` の置き直し) と解像度の変更 (`RenderPipeline::ReleaseForResize` → `TransientResources::ReleasePlacement`。パイプラインは作り直さずに持ち続ける) では、申告者の番号を持ち続けて必要量だけを置き換えるので、ビューが 1 つだけでも、必要量の最大が変わらなければ共有ヒープは作り直されない。申告を取り下げるのはビューの破棄 (`RenderPipeline::ReleaseViewResources` → `TransientResources::Release`) だけで、最後の申告者が去ると共有ヒープも返す。
- **専用ヒープ**: `allowAliasing=false` の資源だけ。そのビューだけが使い、他の資源ともビューとも領域を共有しない。

各ビューの配置は位置 0 から詰め、フレーム全体で寿命を解析し直すことはしない。ビューの境目では、共有ヒープの資源が最初の使用の前に毎フレーム aliasing barrier (と Discard) で活性化され、前のビューの資源から切り替わる。

共有してよい前提 (RenderSystem と DX12 の実装で確認済み):
- `RenderSystem` は 1 つのスレッドから 1 ビューずつ呼ばれ、描画命令は呼ばれた順に同じキューへ並ぶ。ビューの中の一時資源はそのビューの最後のパスで死ぬ。
- 非同期コンピュート (AO) の区間は、計画がそのビューのグラフの中 (遅くともグラフの最後) で描画キューに待たせるので、後のビューと重ならない。区間と重なって走る描画キューのパスとの領域の共有は、計画が寿命を延ばして避ける (上の「キューの割り当て」)。
- 別キュー・並列に実行するビューが現れたら共有してはならない (その資源は `allowAliasing=false` にする)。

グラフの後に読まれる資源は `allowAliasing=false` で宣言し、共有から外す。Render Pass Viewer の撮影 (プレビュー・ギャラリー) はパスの完了フックの中で自分の描画先へ写すので、共有のままでよい。
GBuffer はグラフの外 (デバッグ表示・レイ反射・パストレース) からも読まれるので、ビューが所有し、必要な設定のときだけ確保する。

`SchedulePolicy::MinimizeLifetimes` は同時生存数を減らす方向へ実行順を寄せるので、ヒープの最大使用量を下げる。

---

## 意図的に作っていないこと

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
