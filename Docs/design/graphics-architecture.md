<!-- @file    graphics-architecture.md -->
<!-- @brief   Graphics の 3 層 (Features・Frame・RHI)、1 フレームの流れ、主要なクラスと読む順番をまとめた設計ガイド。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-08 -->
# Graphics の設計ガイド

FBZZ Graphics を初めて読む人 (と、しばらく離れていた自分) が、30 分で全体の形をつかむための文書。細部は各節の「読む場所」から本文へ降りる。

- 対象: `Projects/Graphics` (C++20 / DX12) と、それを呼ぶ `Projects/Engine/src/Rendering`
- 前提: D9〜D15・D12・D13 のリファクタ (2026-12-06〜08) の後の形

## 1. 一枚で見る

Graphics は 3 つの層だけでできている。依存は **上から下への一方向だけ**。逆向きの include は AgentLint のルールとテストで止まる。

```mermaid
flowchart TB
    Engine["Engine (Rendering)<br/>シーンを読み、描画入力を作り、ビューごとに描画を頼む"]
    subgraph Graphics
        Features["Features — 何を描くか<br/>パス (影・水・地形・後処理…)、機能ごとの資源の持ち主、<br/>パスを並べる組み立て (ViewPipeline)、拡張点 (IRenderExtension)、<br/>ビューごとの描画状態 (RenderResources)、RayTracing 拡張"]
        Frame["Frame — 1 フレームを描く土台<br/>RenderGraph、パスの文脈、シーン入力、カメラと設定、<br/>可視性 (空間索引・カリング)、共通資源"]
        RHI["RHI — GPU とのやりとり<br/>資源 (ResourceManager と Store)、コマンドと描画スレッド、<br/>シェーダー・状態・メッシュ・材質、DX12"]
    end
    Engine --> Features
    Engine --> Frame
    Engine --> RHI
    Features --> Frame --> RHI
```

覚えておくことは 3 つ。

1. **パスは Features にあり、Frame の道具 (RenderGraph・文脈・入力) と RHI の資源を使って描く。** Frame や RHI はどのパスがあるかを知らない。
2. **資源は「持ち主」が持つ。** 機能の資源はその機能の持ち主 (`IGpuResourceOwner`) が、GPU 資源の実体は `ResourceManager` の登録簿が持つ。パスは毎フレーム作り直されるので何も持たない。
3. **レイトレーシングは外付け。** 通常の経路 (Features の組み立て) は `IRenderExtension` という口しか知らない。Frame と RHI は RT も拡張点も知らない。RT を外しても通常の描画はそのまま動く。

## 2. 1 フレームの流れ

```mermaid
sequenceDiagram
    autonumber
    participant RS as Engine RenderSystem
    participant EX as 抽出 (Engine)
    participant VP as ViewPipeline (Features)
    participant RG as RenderPipeline (Features) + RenderGraph (Frame)
    participant P as 各パス (Features)
    participant IR as IRenderer (RHI)
    participant RT as 描画スレッド → DX12
    RS->>RS: SyncRenderSceneState (材質・粒子などを揃える)
    RS->>EX: 抽出 → RenderInputs (不変のスナップショット)
    RS->>VP: PrepareViewRenderPlan (どの方式・効果で描くか)
    RS->>VP: BuildViewPipeline (使うパスを並べる)
    VP->>RG: パスを登録
    RG->>P: Setup (読む/書く資源の申告)
    RG->>RG: Plan (依存・順序・資源の寿命。構成が変わらなければ前回の結果を使う)
    RG->>P: Execute (計画の順に実行)
    P->>IR: DrawCall / Dispatch を記録
    IR->>IR: 初めて見る描画の組なら PSO をワーカーで先回りして作る (PrecompileDraw)
    IR->>RT: コマンドを積んで描画スレッドへ渡す (記録時は PSO を引くだけ)
```

| 段 | 何をするか | 主な型・関数 |
|---|---|---|
| 同期 | 抽出とパスが読む材質・粒子・診断用の状態を、抽出の前に 1 回だけ揃える | `SyncRenderSceneState` |
| 抽出 | シーンから描画入力を作る。結果は不変のスナップショットで、パスは読むだけ | `RenderInputs`、`PrepareViewRenderInputs` |
| 計画 | ラスター / ハイブリッド / パストレースのどれで、どの効果を使うかを決める | `PrepareViewRenderPlan`、`ResolvedRenderPlan` |
| 組み立て | 計画に合わせてパスを並べる。拡張 (RT) はここでパスを足す | `BuildViewPipeline`、`IRenderExtension` |
| グラフ | `RenderPipeline` がパスの申告を集め、`RenderGraph` が宣言 → 計画 → 実行する。資源の確保と解放の時期もここで決まる | `RenderPipeline`、`RenderGraph` (`RenderGraphDeclaration` / `RenderGraphPlanner` / `RenderGraphExecutor`) |
| パス | `Setup` で申告、`Execute` で描く。PSO は描画器が描画から先回りして作るので、パスは意識しない。新しいパスは `RenderPassWith<Self>` で書き、読む部品を `Plan` (有効判定と申告。中身が前回と同じなら計画を省く) と `Inputs` (記録) に型で並べる。記録 (`Run`) は結果の書き先 `RenderPassOutputs` (統計・スキニングの受領票・静的影キャッシュの結果) を別の引数で受ける。`RenderViewInputs` 全体はパスの部品にできない | `IRenderPass`、`RenderPassWith`、`RenderViewInputs`、`RenderPassOutputs`、`PassBuilder` |
| 記録 | DrawCall を IRenderer に渡す。描画スレッドが有効なら積むだけで戻る。初めて見る描画の組は PSO をワーカーで先回りして作る | `IRenderer`、`ThreadedRenderer`、`RenderCommandTransport`、`DX12PsoCache` |
| GPU | 描画スレッドが DX12 のコマンドリストに記録して提出する | `DX12Renderer`、`DX12Context` |

## 3. Features — 何を描くか

- **パス**: `IRenderPass` を実装する。`Setup` (読み書きする資源の申告) → `Execute` (描画) の 2 段。PSO の作成は描画器の仕事 (graphics-library.md 6.1.2)。パスはフレームごとに作られるので、状態を持たない。
- **機能ごとの資源の持ち主**: 影なら `ShadowResources`、粒子なら `ParticleResources` のように、機能ごとに 1 つ。`resources.Lifetime().AcquireOwnedSystem<ShadowResources>()` で引く。初めて引いたときと Reset のときに資源を作り、Reset・終了のときに返す。
- **パスが触れるデバイス**: `RenderViewInputs` は `IRenderer` 全体を持たない。`commands` (`IRenderContext`: 描画・コンピュートの記録、描画先の束縛)、`info` (`IRendererInfo`: 寸法・能力の読み取り)、`resourceOps` (`IRenderResourceOperations`: 読み戻し・空の畳み込み・資源更新の記録)、`rayTracing` (`IRayTracingDevice`: 加速構造の構築) の 4 つの窓口だけを持ち、4 つとも構築に渡した 1 つのデバイス (描画スレッドが有効なら `ThreadedRenderer`) を指す。フレームの開始・終了、GPU 計測のビュー設定は組み立て側 (`RenderSystem`・`ViewPipeline`・`RenderPipeline`) が `IRenderer` / `IGpuProfiler` を明示的に受け取って行い、パスには渡さない。パスの計測区間だけは `gpuScopes` (開始・終了のフック) で渡す。
- **パスの間の受け渡し**: 計画時に決まる値は `RenderViewInputs` の機能別の状態 (`RenderScreenSpaceState` など。ビューを組む側だけが書く) に、実行結果 (前のパスが作った深度ピラミッドなど) は RenderGraph のブラックボードに型付きのキー (`BlackboardKey<T>`) で置く。
- **大きい機能はクラスに分けてある**: 地形 (`TerrainHeightFieldProof`・`TerrainGpuResources`…)、インスタンス (`InstancePassExecutor`・`InstanceSetSubmitter`・`InstanceCpuSelector`・`InstanceGpuCuller`)、水 (`WaterPatchVisitor`・`WaterMediumViewState`・`WaterSceneCapture`)。
- **組み立て** (`Features/Pipeline/`): `ViewPipeline` が計画 (`ResolvedRenderPlan`) を見て使うパスを並べ、`RenderPipeline` がパスの申告を集めて `RenderGraph` に渡す。「どの機能をどの順で使うか」は機能側の知識なので、ここ (Features の最上段) に置いている。描画方式の計画 (`ResolvedRenderPlan`) と、拡張点 `IRenderExtension` (`Features/Pipeline/View/`。フックの引数がすべて Features の型なので、ここに置く) もここ。
- **ビューごとの描画状態**: `RenderResources` (`Features/Pipeline/Resources/`) が、ビューごとの中間ターゲット・履歴を持つ。他の機能の持ち主と同じく `resources.Lifetime().AcquireOwnedSystem<RenderResources>()` で引く `IGpuResourceOwner` で、ビューの解放 (`ReleaseView`)・出力先の返却 (`OnRenderTargetReleased`)・Reset と終了 (`ReleaseResources`) で資源を返す。

## 4. Frame — 1 フレームの土台

- **RenderGraph**: 宣言 (`RenderGraphDeclaration` と `PassBuilder`)、計画 (`RenderGraphPlanner`: 依存の解析と順序と検査)、実行 (`RenderGraphExecutor`: 資源の束縛と各パスの実行) の 3 つに分かれ、`RenderGraph` はそれを束ねる窓口。ブラックボードも RenderGraph が持つ。
- **シーン入力**: `RenderInputs` (メッシュ・照明・エフェクトのビュー入力)。Engine が組み立て、Graphics は const で読む。粒子・デカール・水などの入力の値型も `Frame/RenderData/Effects/` にある (値型は読む層のうち最も下に置く)。拡張が要る追加の入力は `RenderExtensionPayloads` の箱に入る (材質も使うので箱の型は RHI にある)。
- **パス文脈の窓口**: `RenderPassBinding` (`Frame/Passes/Context/`) が上の 4 つの窓口と `RenderGpuScopes` を持つ。`RenderFacadeRegistry` は `IRenderContext` を鍵にするので、`IRenderer&` でも `IRenderContext&` でも同じ登録を引ける。Engine の `scene::RenderViewInputs` も `IRenderer&` を保持しない (コンストラクターは `IRenderer&` から 4 つの窓口を作るだけ)。フレーム制御・GPU 計測・準備済みスキニングの backend 照合が要る組み立て側 (`RenderSystem`・`ExecuteSkinningComputePass`・`GpuOutputDemandScope`) は、`IRenderer&` を引数で別に受け取る。コンパイル時の検査は `Tests/Graphics/Auto/Pipeline/RenderViewInputsNarrowingTests.cpp` と `Tests/Engine/Auto/Rendering/Passes/EngineRenderViewInputsNarrowingTests.cpp`。
- **カメラ・設定・ライト入力**: `Camera`、`RenderSettings`、`RenderLightingInput`、`RenderEnvironment`。
- **可視性**: `RenderMeshSpatialIndex` (索引の構築と更新) と、問い合わせ (`RenderMeshFrustumQuery` など)、カリング。
- **共通資源**: 複数の機能が本当に共有するものだけ (`CommonRenderResources`: フレーム・物体・光源の定数バッファ、既定の PSO、コピー用シェーダー、拡張の状態)。
- **拡張の箱**: `RenderExtensionState` (拡張がビュー・共有で預ける状態)、`RenderExtensionDemands` (拡張が通常経路へ求める要求)。拡張点そのもの (`IRenderExtension`) は Features、抽出のフック (`IRenderExtractionExtension`) は Engine にある。
- **空の照明の状態**: `EnvironmentResources` (ベイク結果のハンドルと dirty の制御。`RenderEnvironmentState` が借用で指し、Features の Sky パスと Engine が使う)。畳み込みの結果の型 (`SkyLightingBakeResult`) もここに定義する。

## 5. RHI — GPU とのやりとり

### 資源: `ResourceManager`

`ResourceManager` は部品を持つだけの組み立て役。

```mermaid
flowchart LR
    RM["ResourceManager"] --> REG["ResourceRegistry<br/>Get / Release / Update / IsLive<br/>(ResourceTraits#lt;Tag#gt; のテンプレート)"]
    RM --> TS["Textures()<br/>TextureStore"]
    RM --> SL["Shaders()<br/>ShaderLibrary"]
    RM --> BS["Buffers()<br/>BufferStore"]
    RM --> RTS["RenderTargets()<br/>RenderTargetStore"]
    RM --> PS["Pipelines()<br/>PipelineStateStore"]
    RM --> LT["Lifetime()<br/>持ち主・Reset・epoch"]
    RM --> DG["Diagnostics()<br/>生存資源・リーク監視"]
```

- 作る: `rm.Textures().Load(path)`、`rm.Buffers().CreateVertex(...)`、`rm.Pipelines().Create(desc)`
- 引く・返す: `rm.Get(handle)`、`rm.Release(handle)` (どの種類のハンドルでも同じ書き方)
- 寿命: `rm.Lifetime().AcquireOwnedSystem<T>()` で機能の持ち主を引く。ハンドルの有効性は `ResourceEpoch` で照合する (Reset をまたいだ古いハンドルは無効になる)。
- ResourceManager はビューごとの描画状態を持たない (RHI は Features の型を知らない)。それは Features の持ち主 `RenderResources` で、RHI との接点は `IGpuResourceOwner` の契約だけ。`ReleaseResources` は Reset・終了のとき、`OnRenderTargetReleased` はレンダーターゲットが返される直前に、登録簿が全持ち主へ知らせる。

### 描画スレッド

```mermaid
flowchart LR
    Caller["呼び出し側<br/>(メインスレッド)"] --> TR["ThreadedRenderer<br/>IRenderer の代行"]
    TR --> TP["RenderCommandTransport<br/>記録・公開・Sync・待ち"]
    TP --> TH["描画スレッド"]
    TH --> DX["DX12Renderer<br/>(ネイティブの IRenderer)"]
```

- `ThreadedRenderer` は `ThreadedRendererCalls` の表 (名前・種類・持ち主) に従って、呼び出しを「積むだけ」か「同期して結果を待つ」かに振り分ける。
- `RenderCommandTransport` は描画器を知らない。コマンドの受け渡しとスレッドの同期だけを持つ。

### DX12

- `DX12Context` = デバイス + 4 つの部品: `DX12FrameSync` (キュー・フェンス・フレームの枠・遅延解放)、`DX12SwapChain`、`DX12DescriptorHeaps` (バインドレスのヒープ)、`DX12UploadQueue` (COPY キュー)。
- `DX12Renderer` = 描画と計算の記録 + 3 つの部品: `DX12GpuProfiler`、`DX12PipelineResolver` (PSO の解決とキャッシュ)、`DX12RenderTargetState` (束縛中の描画先・ビューポート)、`DX12RootBindingCache` (ルートの重複キャッシュ)。
- 終了の順序は「フェンスを流してから解放」。部品の宣言順がそのまま破棄順になるように並べてある。

## 6. レイトレーシング (外付けの拡張)

```mermaid
flowchart TB
    subgraph Engine
        EXT["IRenderExtractionExtension<br/>RayTracingExtractionExtension"]
    end
    subgraph "Graphics 通常経路 (Frame・RHI)"
        PAY["RenderExtensionPayloads<br/>(入力の箱)"]
        ST["RenderExtensionState<br/>(ビュー・共有の状態の箱)"]
    end
    subgraph "Features"
        IFX["Pipeline/View/IRenderExtension<br/>(拡張点)"]
        RTX["RayTracing/RayTracingRenderExtension"]
    end
    EXT -- 材質・光源・環境・エフェクトの RT 入力 --> PAY
    RTX -- 実装 --> IFX
    RTX -- 読む --> PAY
    RTX -- 持つ --> ST
```

- 拡張点 `IRenderExtension` は Features (`Features/Pipeline/View/`、`ViewPipeline` の隣) にある。フックの引数がすべて Features の型 (`RenderPipeline`・`RenderViewResources`・`ResolvedRenderPlan` など) で、Frame・RHI は使わないため。Frame と RHI は箱 (`RenderExtensionPayloads`・`RenderExtensionState`) だけを知り、中身の型は RT 側だけが知っている。
- 描画方式 (ハイブリッド / パストレース) の決定も拡張が受け持つ。拡張が登録されていなければラスターに戻し、理由 (`RENDER_MODE_EXTENSION_UNAVAILABLE`) を返す。
- 加速構造などの RT のデバイス機能は `IRayTracingDevice` に分けてある。

## 7. 読む順番 (最短ルート)

パスは `Projects/` からの相対。`include/Graphics/…` は公開ヘッダー、`src/…` は Graphics の内部。

| # | 読むもの | 分かること |
|---|---|---|
| 1 | `Engine/src/Rendering/RenderSystem.cpp` | 1 フレームの段の並び (同期 → 抽出 → 計画 → 組み立て → 実行) |
| 2 | `Graphics/src/Features/Pipeline/View/ViewPipeline.cpp` の `BuildViewPipeline` | どのパスをどう並べるか |
| 3 | `Graphics/src/Features/Pipeline/RenderPipeline.cpp` | Setup → Plan → Execute の順序 |
| 4 | `Graphics/include/Graphics/Frame/RenderGraph/RenderGraph.hpp` → `Graphics/src/Frame/RenderGraph/RenderGraphPlanner.cpp` | 依存の解析と資源の寿命 |
| 5 | `Graphics/include/Graphics/Frame/Passes/IRenderPass.hpp`、`RenderPassWith.hpp`、`RenderViewInputs.hpp` | パスの契約と、パスが部品を型で受け取る書き方 (Plan / Inputs)、ビューの入力の束 |
| 6 | パスを 1 つ: `Graphics/src/Features/Geometry/Lighting/ShadowPass.cpp` か `Graphics/src/Features/Geometry/Surfaces/TerrainRenderPass.cpp` | 実際のパスの形 |
| 7 | `Graphics/include/Graphics/RHI/Resources/ResourceManager.hpp` と同じ場所の Store のヘッダー | 資源の作り方と寿命 |
| 8 | `Graphics/src/RHI/Commands/ThreadedRenderer.hpp` → `RenderCommandTransport.hpp` | 描画スレッド |
| 9 | `Graphics/src/RHI/Platform/DX12/DX12Renderer.hpp` → `DX12Context.hpp` | GPU 側 |
| 10 | `Graphics/include/Graphics/Features/Pipeline/View/IRenderExtension.hpp` → `Graphics/include/Graphics/Features/RayTracing/RayTracingRenderExtension.hpp` | 拡張の口と RT の実装 |

### ディレクトリ早見表

| ディレクトリ | 中身 |
|---|---|
| `Features/Pipeline/` | ViewPipeline・RenderPipeline・ResolvedRenderPlan・IRenderExtension・RenderResources (パスの組み立てと、ビューごとの描画状態) |
| `Features/Geometry/` | 幾何のパス。`Animation`・`Effects` (粒子・デカール・軌跡)・`Instancing`・`Lighting` (影・空・プローブ)・`Surfaces` (地形・水・ファイバー) |
| `Features/PostProcess/` | 後処理のパスと持ち主 (雲・霧・TAA など) |
| `Features/RayTracing/` | RT の拡張 (パス・シーン・パストレース・反射) |
| `Frame/RenderGraph/` | RenderGraph と宣言・計画・実行 |
| `Frame/Passes/` | IRenderPass・RenderViewInputs・RenderPassOutputs・ブラックボードのキー |
| `Frame/RenderData/` | シーン入力 RenderInputs と各機能の入力の値型 |
| `Frame/View/` | カメラ・描画設定・ライト入力 |
| `Frame/Visibility/`・`Frame/Culling/` | 空間索引・視錐台の問い合わせ・カリング |
| `Frame/Resources/`・`Frame/Constants/` | 共通資源・パスのハンドル・資源名・定数バッファの構造体 |
| `RHI/` (直下) | IRenderer 系のインターフェースと生成 |
| `RHI/Resources/` | ResourceManager・Registry・Store・Lifetime・Diagnostics |
| `RHI/Commands/` | DrawCall・描画スレッド (ThreadedRenderer・RenderCommandTransport) |
| `RHI/Platform/DX12/` | DX12 の実装 |
| `RHI/Geometry`・`Materials`・`Shaders`・`State`・`Text`・`UI`・`Diagnostics` | メッシュ・材質・シェーダー・パイプライン状態・文字・ImGui・診断 |

## 8. 規則

- **層の向き**: Features → Frame → RHI 以外の include はエラー。AgentLint のルール `graphics-layer` (編集のたびにフックで走る) と、ctest の `GraphicsLayerDependencies` (全ファイル) で止まる。検査本体は `Projects/DevTools/AgentLint/graphicsLayers.mjs`。
- **値型は使う層のうち最も下に置く**: 上の層の型を下の層が読みたくなったら、型を下へ移す。
- **持ち主の規則**: 資源を作ったものが返す。パスは資源を持たない。
- **転送だけの関数を置かない**: 窓口クラス (ResourceManager・DX12Context・RenderGraph) は部品への入口 (`Textures()` など) を返し、部品の関数を写した関数を持たない。
- **前方宣言の例外は置かない**: 下の層が上の層の型を名前だけで参照することもしない (層の例外は 0)。上の層の状態を下の層が保持したくなったら、下の層には `IGpuResourceOwner` のような型を知らない契約だけを置き、実体は上の層の持ち主にする。
- **ファイル名は中身に合わせる**。

## 9. 何が変わったか (2026-12-06〜08 のリファクタ)

前の形を知っている人向けの対応表。

| 前 | 今 |
|---|---|
| `Renderer/`・`Pipeline/`・`Passes/`・`Effects/`・`RenderData/`・`RenderGraph/`・`RayTracing/` の 7 つが互いに読み合う | `Features` → `Frame` → `RHI` の 3 層、一方向だけ |
| `RenderGraph` 1 クラス (ヘッダー 864 行) | 宣言・計画・実行の 3 クラス + 束ねる窓口 |
| `ResourceManager` に 100 関数 (`LoadTexture`・`CreateVertexBuffer`…、`Get`×8 の多重定義) | 登録簿 (テンプレート) + Store 5 つ + 寿命 + 診断。`rm.Textures().Load()` |
| `RenderSharedResources` (データ約 155) を全パスが共有 | 機能ごとの持ち主 20 種 + 本当に共有する `CommonRenderResources` |
| `DX12Context`・`DX12Renderer` が何でも持つ | Context = デバイス + 4 部品、Renderer = 記録 + 3 部品 |
| `ThreadedRenderer.cpp` 1475 行に受け渡し・代行・フック・ImGui | `RenderCommandTransport` ほか役割ごとのクラス |
| RT の型と分岐が通常経路の 26 ファイルに散る | `IRenderExtension` の向こうへ。通常経路の RT の include は 0 (DX12 の実装 1 つを除く) |
| `TerrainRenderPass.cpp` 2111 行、`InstanceRenderPasses.cpp` 2043 行、`WaterRenderPass.cpp` 1625 行 | 描き方ごとのクラスとファイル (地形 13・インスタンス 21・水 20) |
| パスの間の受け渡しが `RenderViewInputs` の可変フラグ | 実行結果は型付きのブラックボード、計画値は ctx |
| PSO を記録中に遅延作成 | 描画を積んだ時点でワーカーが先回りして並列に作り、記録では引くだけ (2026-12-07 の手書きの事前要求は 2026-12-10 に廃止) |
| `RenderViewInputs::renderer` (`IRenderer` 全体) | `commands`・`info`・`resourceOps`・`rayTracing` の 4 つの狭い窓口。フレーム制御・計測のビュー設定は組み立て側の引数 |
| `RenderSettings.hpp` (930 行) に全機能の設定構造体。1 項目を構造体・`CopyOwned`・`Reflect`・`[render]` 節の 3〜4 か所で重複管理 | `Frame/View/Settings/*.hpp` へ機能ごとに分割。項目リスト (`SettingField`、キー・メンバーポインター・持ち主・範囲・ProjectSettings 側の別名) を構造体の直下に 1 つ置き、コピー (`CopySettingFields`) と保存 (`util::ReflectSettingFields`) をリスト駆動にした。書き漏れは `static_assert(IsCompleteSettingFieldList<S>(...))` が検出する。散在する 26 個のメンバーは次の段階で同じ仕組みへ移す。残りの節 (IBL・SSR・体積光・Froxel フォグ・自動露出・TAA・モーションブラー・GTAO・接触影・レンズフレア・LUT・postProcess とその入れ子) も項目一覧を持ち、Volume の効果 (`VolumeOverrides.cpp` の表) のキー・既定値・範囲・表示名・説明文は項目の `EnablesEffect` / `InEffect` から、`ApplyVolumeSettings` は持ち主 `Volume` の項目のコピーから、`ApplyQualityPreset` は項目ごとの値の表から動く |

主なコミット (feature/csharp-script): RenderGraph 分割 `16fd1f19`、RT の拡張化 `016d214d`・`38acf0bd`・`d94f8310`、ResourceManager `f2c56283`・`bb4716f1`、DX12 `a8480b24`、描画スレッド `9bfc5be0`、共有資源の解体 `33954e8b`、大きいパス `29787ad8`・`3d90a4dd`・`e839b1e9`、3 層 (このガイドと同じコミット)。

## 10. 残っている課題

- **大きいファイル**: `ParticlePass.cpp` と `ShadowPass.cpp` は役割ごとのファイルへ分割済み (それぞれ約 180 行・約 280 行の振り分けだけが残る)。
- **スキニングの IRenderer**: Engine のパス文脈からは `device` を外した。prepared-skinning のバックエンド登録が `IRenderer` の同一性で引くため、`SupportsCapturedSkinning` とスキニング準備は `IRenderer&` のまま組み立て層 (`RenderSystem`) から引数で受け取る。`IRenderContext` へ狭めるには登録の鍵を変える必要がある。
- **テストの揺れ**: `ManagedDataAssetAuthoringTest.LargeAssetSaveReopenLaterLeafAndUndoRetainBeyond16MiB` (Editor 側) は、一時的な共有違反を再試行するようにしてから全件実行で通っている。再発したら失敗メッセージの手順名と Win32 エラーで原因を確定する。
- **Editor のリファクタ**: Roadmap Phase 6 は 6-1〜6-4 が完了。6-5 は結果型の統一と TS 契約の生成まで済み、Undo 付きバスビルダー 53 型と直接コマンド 22 型の Operator への移行が残る。
