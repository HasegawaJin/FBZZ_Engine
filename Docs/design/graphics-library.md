<!-- @file    graphics-library.md -->
<!-- @brief   Graphics ライブラリの責務、描画方式の境界と段階的な分離設計。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-09-20 -->
# Graphics ライブラリと Forward / Deferred の境界

- 状態: Core / Graphics の物理分離、ライト・環境・機能固有入力の抽出を実装 (2026-09-21)。今回の境界と検証は §8.2。段 F の描画順変更は対象外。2026-12-06 に旧 `RenderScene` 互換口の撤去と置き場所の修正を行った (§8.4。ビルド・テスト・Playtest は未実施)。
- 決定案: Engine が Scene から描画データを抽出し、Graphics が描画方式・RenderGraph・GPU 実行を所有する。
- 対象: 同一リポジトリ内の `Projects/Graphics` / `FBZZGraphics`。Forward と Deferred は同じライブラリの内部構成とする。

## 1. 分離で保証すること

**Scene / GameObject / Component / AssetDatabase を持たないプログラムでも、Graphics へデータを渡して描画できる。** これを分離完了の基準にする。

DX12 の画面外バッチは既存の `SetRenderWhenOccluded(true)` で継続を明示する。この場合、バックバッファへの Clear・Draw・外部コマンド記録がないフレームは Present を省く。コマンドリストの送信、実フェンスの Signal、フレームスロットの再利用待ち、リソース退役、GPU 計測は維持する。描画先の再束縛だけでは表示更新とはしない。通常モードは毎フレーム Present し、継続モードでもバックバッファを更新すれば Present する。ImGui など外部記録は描画先を完全に追えないため、既存の状態変更通知で保守的に表示更新ありとする。[GPU キュー調査と計測](../benchmarks/2026-10-23-gpu-queue/Report.md)。

Engine 側のシーン構造と、Graphics 側の描画方式を別々に変更できるようにする。単に `Renderer/` を移してリンク対象を増やすだけでは、この境界は成立しない。

初期の対象外は、別リポジトリへの公開、他 OS 対応、DX11 の復活、描画スレッドの新設、RenderGraph の作り直し、GBuffer の拡張、OIT の導入。現行バックエンドは DX12 だけである ([dx11-removal.md](dx11-removal.md))。

## 2. 現状の結合点

2026-09-20 の作業ツリーを調べた結果。既存の未コミット変更を含むため、以下を実装完了の記録とは扱わない。

| 現在の場所 | 分離前に解くこと |
|---|---|
| `Engine/src/Rendering/RenderSystem.cpp` | Scene の走査、アセット解決、GPU 資源準備、方式選択、パス登録、UI・スクリプト呼び出しが集まっている |
| `RenderViewInputs.hpp` | `Scene&`、`physics::World*`、WaterComponent、Model、GPU 定数とビュー資源が同居している (`Scene&` と `physics::World*` は Engine の派生型 `scene::RenderViewInputs` が持つ。Graphics 側の型の分割は 8.6) |
| `Geometry/ForwardPasses.cpp` / `DeferredPasses.cpp` | 両方がコンポーネントを直接走査し、透明キューのソート・提出にも重複がある |
| `GeometryRoute.hpp` | 材質ごとの経路を一意に決める純粋関数が既にある。MaterialSlot から事実を集める overload は Engine 側に残す |
| `RHI/Resources/ResourceManager` | GPU 所有とファイルパスのキャッシュ・ロード、`Time`、全体の `Active()` が結び付いている |
| `RHI/Platform/DX12/Pipeline/DX12ShaderCompiler.cpp` | DXC 処理に Engine のアセットルート探索が混ざっている |
| `Engine/CMakeLists.txt` | `FBZZCore` / `FBZZRHI` / バックエンドは OBJECT だが、共通関数が Physics・Fluid・ImGui 等を一律に渡すため、独立性を保証していない |

既存の [pipeline-boundary.md](pipeline-boundary.md) は材質の振り分けを、[render-graph.md](render-graph.md) は依存解決と実行の契約を定める。本書はその上にライブラリ境界・構成の境界を置く。両方の仕組みを置き換えない。

## 3. 依存方向と配置

`Projects/Graphics` は **Features → Frame → RHI** の 3 つの層に分ける (3.1)。`include/Graphics/` と `src/` の最上位は同じ 3 つのディレクトリで、公開宣言は `include/Graphics/` から、実装と非公開ヘッダーは `src/` から提供する。`Graphics/` 直下には、層に属さない共通ヘッダー (`Api.hpp`) だけを置く。

- `Features/Geometry/` と `Features/PostProcess/` に、照明、スキニング、インスタンシング、地形と水面、VFX、ポストプロセスの各パスと、機能ごとの資源の持ち主を置く。`Features/Pipeline/` がビューと描画グラフを組み立てる。
- `Frame/` に、RenderGraph、パスの文脈、シーン入力、可視性、定数バッファなど、1 フレームを描く土台を置く。
- `RHI/` に、バックエンド非依存の資源管理 (`RHI/Resources/`)、コマンド (`RHI/Commands/`)、DX12 固有の実装 (`RHI/Platform/DX12/` の `Resources/`、`Commands/`、`Pipeline/`、`Baking/`) を置く。

矢印は利用側から依存先へ向く。Core の独立化も本分離の前提作業に含める。

```mermaid
flowchart TD
    Host[Editor / GameHub / Sandbox / GreenWare] --> Engine[FBZZEngine]
    Engine --> Graphics[FBZZGraphics]
    Engine --> Physics[FBZZPhysics]
    Engine --> Fluid[FBZZFluid]
    Engine --> Core[FBZZCore]
    Engine --> Math[FBZZMath]
    Graphics --> Core
    Graphics --> Math
    Physics --> Math
    Fluid --> Math
```

| モジュール | 所有する責務 | 所有しない責務 |
|---|---|---|
| Engine | Scene 更新、アニメーション評価、Physics / Fluid との結合、アセット形式・GUID 解決、描画データ抽出、Script と UI の実行 | GPU の具体型、方式ごとのライティング実装 |
| Graphics | カリング、描画キュー、シェーディング、GPU スキニング、描画用 GPU シミュレーション、グラフ・資源・履歴、バックエンド | Scene / Component の走査、ゲーム状態更新、プロジェクトのアセット探索 |
| Core | Logger、メモリ計測、Profiler、必要な汎用文字列・ファイル処理 | Application、Input、Scene、Renderer、プロジェクト設定 |
| Math / Physics / Fluid | 既存の数式・物理責務 | Graphics への依存 |

`Projects/Core` は現行 `FBZZCore` を丸ごと移す場所ではない。現行の `src/Input`、`Application`、Scene を使う `SaveStore`、`EngineAssetPath`、ゲーム時刻 `Time` は Engine に残す。Profiler / Memory / Util も依存閉包を調べ、上位機能を使う部分は Engine アダプターへ分ける。

Core を選ぶ理由は、Graphics が既に利用する Logger・メモリ台帳・Profiler の実体を共有するため。Engine と Graphics に同じ OBJECT を二重に取り込まない。Graphics 専用のログ・メモリ計測系をもう一組作る案は採らない。

```text
Projects/
  Core/                         FBZZCore.dll：必要な共通基盤
  Graphics/                     FBZZGraphics.dll：描画ライブラリ
    include/Graphics/
      Api.hpp                   エクスポート指定 (層の外に置く唯一の共通ヘッダー)
      Features/                 描画機能 (パス・組み立て・RayTracing)
      Frame/                    1 フレームの土台 (RenderGraph・シーン入力・可視性)
      RHI/                      GPU 資源・コマンド・IRenderer
    src/
      Features/ Frame/ RHI/     上と同じ 3 層。RHI/Platform/DX12/ は非公開の具体実装
  Engine/
    src/Scene/Rendering/          抽出、Script・UI・デバッグ描画の変換
    src/Asset/                   インポート、解決、ストリーミング
```

Graphics の namespace は既存の `fbzz::renderer` を維持する。移す `fbzz::scene` のパス型は `fbzz::renderer` へ寄せ、Engine 側の互換ヘッダーだけが旧名を提供できる。Graphics から旧名を include しない。

### 3.1 Graphics 内の 3 つの層と依存の向き (決定 2026-12-08、D13)

Graphics の内部は次の 3 つの層に分け、依存は **Features → Frame → RHI** の上から下への一方向だけを許す。診断は独立した層にせず、各層の `Diagnostics/` に置く。

| 層 | 置くもの | 主なディレクトリ |
|---|---|---|
| `Features` (描画機能) | パス、機能ごとの資源の持ち主、どのパスをどの順で並べるかの組み立て、拡張点 (`IRenderExtension`) と拡張 (RayTracing)、ビューごとの描画状態 (`RenderResources`) | `Geometry/` (`Animation`・`Effects`・`Instancing`・`Lighting`・`Surfaces`)、`PostProcess/`、`RayTracing/` (`Passes`・`Scene`・`PathTracing`・`Reflection`)、`Pipeline/` (`View` (`IRenderExtension.hpp` を含む)・`Geometry`・`Resources`・`Capture`、`RenderPipeline.hpp`) |
| `Frame` (1 フレームの土台) | RenderGraph、`IRenderPass` と `RenderViewInputs`・ブラックボードのキー、シーン入力 (`RenderData`)、カメラ・描画設定・ライト入力 (`View`)、可視性と空間索引、カリング、撮影、定数バッファの構造体、共通資源 (`CommonRenderResources`)、空の照明の状態 (`EnvironmentResources`) | `RenderGraph/`、`Passes/` (`Context`・`Blackboard`)、`RenderData/` (`Effects/` に設定・入力の値型)、`View/` (`Lighting/`)、`Visibility/`、`Culling/`、`Capture/`、`Constants/`、`Resources/` (`PassHandles/`)、`Diagnostics/` |
| `RHI` (GPU とコマンド) | `IRenderer` 系のインターフェース、GPU 資源 (`ResourceManager` と各 Store)、コマンドと描画スレッド、DX12、シェーダー、状態、メッシュ、材質、文字、UI | `Resources/`、`Commands/`、`Platform/` (`DX12/`)、`Shaders/`、`State/`、`Geometry/`、`Materials/`、`Text/`、`UI/`、`Diagnostics/`、`RHI/` 直下の `IRenderer.hpp` など |

- **向き**: `RHI` は `Frame` と `Features` を include しない。`Frame` は `Features` を include しない。`Features` は両方を読んでよい。
- **共有の値型は、それを使う層のうち最も下へ置く**。`Frame` の `RenderData` が読む設定・入力の値型 (`RenderWaterInput`・`RenderParticleInput` など) は `Frame/RenderData/Effects/` に、`RHI` が読む型 (`RenderInstanceInput`・`RenderLayer`・`WaterVertex` など) は `RHI` に置く。実行するコードは `Features` に残す。値型とロジックが 1 つのファイルに混ざっていたものは分けた (水面クラスターは `RHI/Geometry/WaterSurfaceCluster.hpp`、空の畳み込みの結果 (`SkyLightingBakeResult`) は `Frame/Resources/EnvironmentResources.hpp`、デバッグ表示の公開は `Features/Pipeline/View/RenderDebugPublish.hpp`)。
- **強制**: AgentLint の規則 `graphics-layer` (ERROR) が、編集したファイルの include の向きを検査する。全ファイルを走査する CTest `GraphicsLayerDependencies` (`node Projects/DevTools/AgentLint/graphicsLayers.mjs`) が違反を 1 件でも見つけたら失敗する。規則の単体テストは `AgentLintGraphicsLayerRule`。
- **前方宣言の例外: なし**。下の層が上の層の型を名前だけで参照する前方宣言も置かない。ビューごとの描画状態 (`RenderResources`) は Features の持ち主として `Lifetime().AcquireOwnedSystem<RenderResources>()` で引き、RHI へは `IGpuResourceOwner` の契約 (`ReleaseResources`・`OnRenderTargetReleased`) だけが届く。拡張点 `IRenderExtension` は引数がすべて Features の型なので Features (`Features/Pipeline/View/`) に置き、Frame は拡張の状態の箱 (`RenderExtensionState`) と入力の箱 (`RenderExtensionPayloads`) だけを知る。空の畳み込みの結果 (`SkyLightingBakeResult`) は `EnvironmentResources` と同じ `Frame` に定義する。

## 4. Engine → Graphics の入力契約

### 4.1 RenderInputs

Engine の `PrepareViewRenderInputs` が、フレーム更新後の Scene とアセットからビューの入力を作り、`RenderViewInputs::renderInputs` に公開する。各パスは `const RenderInputs` を読み、GPU の資源管理、カリング、パス構成、コマンド記録は Graphics が行う。メッシュ候補は、影・プローブ・別ビューに必要な物体も保持する。

| 入力 | 値と所有期間 |
| --- | --- |
| `MeshRenderInputs` | オブジェクトの姿勢、空間差分、マテリアルスロットごとの描画項目。姿勢と空間差分は条件が一致するビュー間で共有する。 |
| `MeshViewInputs` | インスタンス、選択、マスク、影ベイクと遠景のメッシュ索引、レイ描画用の診断。 |
| `LightingRenderInputs` | ライト、影、環境と直接光ライトマップ。ライトマップはメッシュの添字で対応し、記録の終了まで資源の所有者を保持する。 |
| `EffectRenderInputs` | 地形、水面、デカール、粒子、残像などの入力。各機能の抽出関数はこの型を受け取る。 |

抽出中は `EditView()` でビュー入力を組み立て、パスは `View()` で読み取る。公開後に材質やスキニングを補完するときは、新しい公開番号のメッシュ項目を作り、姿勢とビュー入力は元の版と共有する。風の変位が増えて境界を無効化する場合は、補完側の姿勢だけを複製して空間差分を失効させる。

同一フレームの形状キャッシュとメッシュ描画項目は、共通の `RenderMeshGeometry` を使う。材質スロットの解決結果は描画項目に一つ保持し、Forward、Deferred、補助ビューが同じ値を参照する。空、雲、水中とレイ環境は公開済みの `RenderInputs` に保持し、実行中は `RenderViewInputs::Environment()` で読む。

旧インクルードパス `Graphics/Scene/RenderScene.hpp` と型名 `RenderScene` の互換口は撤去した (§8.4)。コンテキストへ直接入力を設定するネイティブコードでは `renderInputs` を使う。入力とコンテキストをネイティブ DLL 境界で使う場合は、同じ版のヘッダーとライブラリで再ビルドする。

| データ | 入れるもの |
|---|---|
| RenderItem | 世代付きの不透明な RenderObjectID、メッシュハンドル、submesh 範囲、解決済みマテリアルハンドル・版、現在 / 前回の行列、変形後の境界、表示・影・レイヤー情報 |
| SkinningInput | GPU スキニング対象、現在 / 前回の骨パレット、変形出力の識別子。AnimatorComponent / asset::Model のポインターは渡さない |
| Light / Environment | ワールド空間の値、影設定、解決済み Cookie / IBL / Probe ハンドル |
| 描画機能別の入力 | Terrain のパッチ、Water の描画設定、Particle / Trail / Fiber の描画用データ・GPU 更新要求 |
| Mask / Debug / UI | 階層展開済みの対象 ID、線・三角形などの描画コマンド、レイアウト済み UI の描画データ |

Engine が Transform、MaterialSlot、非アクティブ階層、骨の参照姿勢、GUID、子を含む選択を解決する。Graphics がビュー別カリング・LOD・並べ替え・インスタンシング・シャドウ用カリングを行う。物理クエリーが要る表現は Engine で解決した結果を渡す。

RenderItem は submesh / material slot 単位とする。ひとつのスキンドモデルに不透明・透明・独自材質が混在しても、モデル全体をひとつの経路へ押し込まない。最終 DrawCall を全件複製せず、軽い入力とインデックスを並べ替えて提出時に組む。

### 4.2 RenderView：カメラと出力

`RenderView` はカメラ行列、カリング設定、内部 / 出力解像度、描画設定、外部出力ターゲットを持つ。`RenderViewState` は Graphics がビューごとに所有し、TAA・露出・前回カメラ行列・一時 RT・Plan キャッシュを保持する。

描画計画は `RenderViewResources::renderPlan` に保存する。`PrepareViewRenderPlan` がこの計画を更新し、`BuildViewPipeline` が同じ計画を参照する。レイ描画資源の準備後も同じ保存先を更新する。

Engine の EntityID と Graphics の RenderObjectID の対応は Engine が管理する。選択・ピッキング結果は ID を返し、Graphics が Scene を引き直さない。ID はオブジェクト世代とシーン世代を区別し、Play の往復で前回行列や選択結果を別のオブジェクトへ流用しない。

### 4.3 時間・所有権・スレッド

Engine は Graphics/include の公開契約だけを読み、Graphics/src の実装を直接・推移的に include しない。材質転送の寿命スコープは MaterialTransferScope.hpp、資源読込み区間は BufferReadScope.hpp、スキニング計測は SkinningTrace.hpp へ最小の宣言を公開する。転送ペイロードの構築・検査と状態境界の判断は Graphics の実装に閉じる。スキニング結果を読む前の先行提出は SkinningReadAhead.hpp を使う。既存の固定長スコープを維持し、境界のためのフレームごとの動的確保を増やさない。

OwnedResource は ResourceManager の実体への単独所有権を持つ move 専用ラッパーとする。破棄と Reset でハンドルの作成元を解決し、既に終了した Manager と世代の違う資源には触れない。生の ResourceHandle は引き続き非所有参照であり、共有キャッシュから Load したシェーダー・テクスチャと借用プールはラップしない。

- 初期実装は既存の描画呼び出しスレッドで同期的に構築・記録する。GPU の終了を同期的に待つ契約ではない。
- Engine が入力配列を所有し、`RenderFrame` の全ビューの記録終了まで不変で保持する。Graphics は入力の参照をフレーム越しに保持しない。
- ハンドルは非所有参照。GPU 実体は Graphics の ResourceManager が単独所有する。入力に掲載した資源の解放・差し替えは記録中に行わない。
- 非同期アップロード完了・アセット公開・シェーダー差し替えはフレーム境界で処理する。GPU が読む旧実体の退役はフェンスで遅延させる ([asset-streaming.md](asset-streaming.md)、[shader-reload-lifetime.md](shader-reload-lifetime.md))。
- 描画フレーム番号・ゲーム時刻・deltaTime を明示的に渡す。Graphics は `Time::` を読まない。描画フレーム番号は Play リセットで巻き戻さない。
- GPU スキニングと Particle のシミュレーション更新は対象ごとにフレーム 1 回。Scene View / Game View / プローブの数だけ進めない。各ビューは同じ更新済み結果を読む。
- 共有 LUT 等は GraphicsContext、ビュー依存の影・クラスタ・画面履歴は RenderViewState が管理する。関数 static へ GPU ハンドルを隠さない。
- ビュー破棄・リサイズ・カメラカット・描画方式変更・デバイス再生成を履歴無効化の境界にする。別ビューの履歴をコピーしない。

CPU 記録終了と GPU 資源の寿命を別に扱う。入力をフレーム末尾で捨てられても、その入力から作った GPU 転送領域や CB を GPU 完了前に再利用してはならない。

## 5. Forward / Deferred の構成境界

### 5.1 方式とライト供給は別の軸

内部では `OpaqueTechnique = FORWARD / DEFERRED` と `LightListMode = LINEAR / CLUSTERED` を別々に解決する。既存のシリアライズ値は当面維持し、入口で変換する。

| 既存設定 | 不透明ライティング | ライト供給 |
|---|---|---|
| Forward | FORWARD | LINEAR |
| Deferred | DEFERRED | LINEAR |
| ForwardPlus | FORWARD | CLUSTERED |
| DeferredPlus | DEFERRED | CLUSTERED |

`clustered.enabled`、`forceAllLights`、実行能力を含めた実効値を `ResolvedRenderPlan` にまとめる。描画パスが設定を読み直して各々に方式を決めることを禁止する。Unlit 等の診断表示はこの 2 軸と別の表示設定として維持する。

### 5.2 方式ごとの登録関数

内部に `BuildForwardOpaque` と `BuildDeferredOpaque` を置く。両者は同じ RenderPipeline へパスを登録する関数であり、別のグラフを実行しない。方式を選ぶ分岐は構成側の 1 か所に置き、パス側には必要資源・能力だけを渡す。

| 構成 | 入力 | 出力 / 責務 |
|---|---|---|
| 共通準備 | RenderScene、View、ライト | スキニング結果、影、Cookie、ライトリスト |
| ForwardOpaque | 不透明候補、共通照明、必要なら画面空間入力 | 材質のシェーダーで直接 HDR を生成。必要なときだけ DepthNormalPrepass と AO / 接触影を先に登録 |
| DeferredOpaque | GBuffer 対応の不透明候補、共通照明 | GBuffer → Forward 専用の不透明材質 → AO / 接触影 → DeferredLighting。反射の解決より先に SSR を走らせる構成だけ、Forward 専用の不透明材質を照明の後に描く |
| 共通後段 | 不透明の HDR・深度・画面空間入力 | 空、反射・雲・水・半透明・VFX、ポスト処理、UI・デバッグ表示を明示した段へ登録 |

構成関数の返り値 `OpaqueOutputs` は、HDR、シーン深度、画面空間入力の利用可否・被覆情報を持つ。Deferred 専用の GBuffer は内部に閉じる。後段は「Deferred か」ではなく「必要な入力があるか」で動く。

`RenderPipeline` は登録・グラフ実行、構成関数はどのパスを組むか、個々のパスは Setup / Execute を担当する。この 3 つを別の責務として保つ。現段階で仮想 `IRenderingPipeline` やプラグイン探索機構は増やさない。

Forward の通常 Mesh 描画では、影・Cookie・IBL・画面空間入力の共通バインドを実行中の描画グループ内だけで再利用する。最初の有効な描画で解決し、不透明グループと、Instance / Fiber 実行後の半透明グループでそれぞれ作り直す。別パス・別ビュー・別フレームへ保持しない。材質・物体・スキニングのバインドと ResourceManager による状態遷移は各描画で維持する。長い名前の Registry 検索が一時 `std::string` を毎回構築する費用を、この境界で削減する。検証と計測は [2026-10-23 のトレース分析](../benchmarks/2026-10-23-visible-mesh-trace/Report.md) を参照。

### 5.3 材質ごとの経路

既存 `ResolveGeometryRoute` を唯一の色描画先の決定規則として維持する。

1. 半透明 → ForwardTransparent。
2. 実効方式が Forward → ForwardOpaque。
3. GBuffer へ同等に符号化できない材質 → ForwardOpaque。
4. それ以外 → GBuffer。

この排他性は主カラー描画に対するもの。影・深度プリパス・速度・マスクへの同じ物体の描画は禁止しない。スキンドかどうかは振り分け条件に含めない。

シェーダーの `.meta` に表面・頂点・被覆と GBuffer の標準変種セットを明示する。ファイル名で認定せず、成功した shader load / reload の版へ能力を固定する。標準 PBR の定数レイアウトも実体から検査する。独自の頂点変形や BSDF は標準セットに含めない。深度・法線・速度の独自変種の追加は個別に検証する。宣言形式は [shader-capabilities.md](shader-capabilities.md) を参照。

GBuffer の表現能力を超えるローブは Forward へ送る。未知シェーダーも Forward とし、勝手に標準 PBR へ置き換えない。ただし、これだけで影・AO・SSR 等の完全な対応を保証したことにはならない。

### 5.4 深度・法線の契約

Forward の DepthNormalPrepass は画面空間効果の入力を作る。DeferredLighting を実行するかどうかとは独立している。同じ内部 RT 形式やシェーダー部品を再利用してよいが、API 上で GBuffer の存在を Forward の条件にしない。

画面空間入力は深度・法線・必要なら roughness、被覆の有効性を表す。カメラ深度は現行の Reversed-Z 契約を維持する。プリパスと本描画では同一の変形・ジッター・alpha clip を使い、別の形の深度を残さない。

Deferred 内の ForwardOpaque も最終シーン深度へ反映する。GBuffer 内の深度だけを最終深度とみなすと、独自材質の手前に奥の SSR / AO が出る。深度・法線に対応する variant が無い画素は有効な入力として扱わない。

2026-12-16 から、`DeferredForwardOpaque` を照明より先に描き、`DeferredOpaqueDepth` が GBuffer と合わせた深度を `resname::OPAQUE_DEPTH` へ写す (`RenderScreenSpaceState::forwardOpaqueFirst`)。

- 接触影はこの深度をたどる。独自材質の物も、GBuffer の面へ接触影を落とす。
- `DeferredLighting` と `DirectLightmap` は、この深度が GBuffer より手前の画素を飛ばす。描画命令は増えない (深度の複写が 1 回増える)。
- 屈折 (`surfaceRefractionPixels`) の材質には、GBuffer の代わりにこの深度を渡す。
- 独自材質そのものは画面空間の AO と接触影を受けない。入力の深度に自分が無く、掛けると奥の物の形が写るため、遮蔽なし (白) を束縛する。
- SSAO / GTAO は法線も使うので、従来どおり GBuffer だけを読む。

Forward の不透明物は、1 つのメッシュの中でも面が何枚も重なる (車体の外板、骨組み、内装)。`DeferredForwardOpaque` は、次の条件をすべて満たす描画物の深度を、どの物の色よりも先に描く。色を描くときは、隠れて見えない面が、照明を計算する前に深度テストで落ちる。

- シェーダーが、画素を捨てないと宣言している (`opaque_v1`)。切り抜きのある材質の深度を先に書くと、穴の奥にある物まで消える。
- LOD を網目で混ぜている途中ではない。ワイヤーフレーム表示でもない。
- 画面での直径が 160 px 以上で、三角形 1 枚が受け持つ画素 (直径の 2 乗で数える) が 2.5 以上ある。小さい物と、形の細かすぎる物は、頂点を 2 回処理する費用のほうが大きい。

深度だけの描画 (`DepthMode::DEPTH_PREPASS`) は、色の描画と同じ頂点シェーダーと定数を使い、ピクセルシェーダーを付けない。深度は D32_FLOAT の 16 刻みぶん奥へずらして書く。色の描画は「手前なら描いて深度を書く」のままなので、できあがる色と深度は、先に描かない場合と同じになる。PSO が違うと、頂点の計算の最後の桁が変わることがある。対象にするシェーダーは、頂点の位置に `precise` を付ける。

被覆マスク等が未実装の移行段階では、未対応材質が見えるビューについて影響する画面空間効果を無効化し、理由を診断へ返す。標準材質で代用して誤った遮蔽を作らない。これは配置変更と分けて検証する機能変更である。

### 5.5 共有 Forward パスと合成の段

共有の ForwardOpaque / ForwardTransparent が、それぞれ渡されたキューを描く構成を目指す。現行の `DeferredForwardOpaque` は Deferred ビューの不透明 Forward キューを描く。Terrain の描画方式も同じ構成側が決める。Fiber、Water、Particle は固有の必要資源を持つ描画機能として共有する。

目標の段境界は次のとおり。個々のパスの実行順は資源依存と同一資源への世代順で表す。

| 段 | 境界で保証する内容 |
|---|---|
| Opaque 完了 | GBuffer 経路と ForwardOpaque の両方が終わり、不透明色と最終不透明深度が揃う |
| AfterOpaque | 空・雲・不透明向け反射などの背景合成後。水・透明メッシュ・Particle / Trail の前。背景を読む拡張用 |
| Transparent 完了 | Water・Fiber の透過部分・透明メッシュ・VFX を定義済みの合成順で処理済み |
| AfterTransparent | シーンの色合成が揃い、HDR 拡張を実行できる |
| BeforePostProcess | 必要な HDR デバッグ描画も揃う。露出はギズモの影響を避けてその前に測定し、後続の Bloom・Composite 等の依存を個別に保つ |
| Output | トーンマップ・AA・アップスケール後に UI / 深度なしデバッグを合成 |

画面全体を計算するパスと CPU 粒子は、同じ色になる軽い版を持つ (決定 2026-12-24)。資源を結び付けない機能や旗の立っていない機能も、計算がシェーダーに残っているだけでレジスターを占める。Formula の Schneeburg (1584×891) では、水域とライトプローブを省くだけで照明が 1.10 ms から 0.40 ms になった。

| 描くもの | 軽い版 | 省く計算 | 元の版で描く条件 |
|---|---|---|---|
| Deferred の照明 | `DeferredLightingPlain.hlsl` | 水域、ライトプローブ、光源の標本化 | どれかの資源を結び付けた。`clusterLightMode` が SAMPLED |
| SSR | `SSRPlain.cs.hlsl` | 水域、ライトプローブ | どれかの資源を結び付けた |
| 最終合成 | `CompositePlain.hlsl` | 水域 | 水面の光学計算を使う |
| CPU 粒子（光源なし） | `ParticleCpuInstancesPlain.hlsl` | 重い機能（`FBZZ_PFX_HEAVY_FEATURES`）と点光源 | 重い機能の旗が 1 つでも立っている |
| CPU 粒子（点光源あり） | `ParticleCpuInstancesLit.hlsl` | 重い機能、光源の標本化 | 同上。`clusterLightMode` が SAMPLED |

- 計算は、include の前で定義するマクロで省く。`FBZZ_NO_WATER_MEDIUM`、`FBZZ_NO_LIGHT_PROBES`、`FBZZ_NO_MANY_LIGHTS` (光源の標本化) の 3 つと、粒子の旗を消す `FBZZ_PARTICLE_EXCLUDED_FEATURES`。これらの機能を使わないプロジェクトの材質シェーダーも、同じマクロを定義すれば軽くなる。
- 版はパスが記録のたびに選ぶ (`SelectLightingShader` / `SelectSsrShader` / `SelectCompositeShader` / `SelectParticleInstanceShader`)。要る計算を省くと色が変わるので、判断できないときは元の版へ倒す。
- プロジェクトが元のシェーダーだけを置き換えているときは、`ShaderLibrary::LoadReduced` が置き換えの方を返す。
- 粒子の反応マスク (`ParticleReactive`) は 1 成分 (R16F) で深度を持たない。TAA が読むのは赤だけで、煙が画面を覆うと 4 成分の加算と深度の消去が目立つため。

透明メッシュは static / skinned 共通のキューへ集め、renderQueue、奥行き、安定 ID の順で並べる。水・屈折・加算粒子まで一律に同じ距離ソートへ押し込まない。背景コピーの位置と資源世代を各機能が宣言する。異種透明物の交差を完全に解くことは本分離の範囲外とする。

2026-10-30 の段境界修正で、`BuildGeometryPipeline` は不透明部分だけを登録し、`AfterOpaque` と同段のカスタム HDR 処理の後に `BuildGeometryTransparency`、Water、Decal、Trail、Particle を登録する。static / skinned の透明メッシュは共通キューを使う。Fiber の現行 PSO は alpha clip を使う不透明描画なので不透明段に残す。保存済み pass override の識別子を保つため、Deferred の共通透明パス名は `DeferredForwardTransparent` を維持する。

SSR の現行の方式別位置、Water / VFX の背景コピー、露出とギズモの順序も同様に扱う。目標では不透明向け SSR は透明合成前に解決する。透明表面への反射は各専用パスの責務とし、旧画像との無差分を主張しない。

### 5.6 失敗と縮退

`ResolvedRenderPlan` に要求方式・実効方式・有効な効果・縮退理由を記録し、Render Pass Viewer とログが同じ結果を表示する。

- Deferred 必須資源の生成失敗は、グラフ登録前にビュー全体を Forward へ切り替える。部分的に GBuffer へ描いてから別経路へ落とさない。
- Clustered の失敗は LINEAR へ落とす。不透明方式を変える理由にはしない。
- AO / SSR 等の任意資源が不足した場合は、その効果を無効化し中立値を束縛する。前フレームの結果を読む状態を残さない。
- Forward を含む必須出力資源も作れない場合は `false` と診断を返し、出力を当該フレームの有効な画像として公開しない。

同一原因を毎フレーム大量にログへ出さず、状態の変化時に報告する。パス側の IsEnabled は機能単位の条件に使い、必須生産者の失敗を隠す用途に使わない。

## 6. GPU 資源・アセット・拡張の境界

### 6.1 ResourceManager と読み込み

Graphics の ResourceManager は GPU 作成・ハンドル解決・アップロード・退役を所有する。Engine の `RenderAssetResolver` が GUID / `.meta` / Model / `.mat` / ストリーミング・パスキャッシュを所有する。

外部アセットは Engine がデコード済みデータまたは解決済みソースを渡す。組み込みシェーダーと include は、Graphics の `ShaderSourceProvider` 契約でバイト列・論理名・依存情報を受ける。Engine 実装は現在のプロジェクト / SDK 探索順を維持し、単独利用側は通常のディレクトリ実装を使える。DXC・GPU テクスチャ形式の処理は Graphics の非公開実装に置く。

既存の `Shaders().Load` / `Textures().Load` 等は移行中 Engine 側の互換窓口として残せるが、Graphics 内部から Engine のロード関数や `ResourceManager::Active()` を呼ばない。GraphicsContext と ResourceManager の参照を明示的に渡す。既存 `AssetPathService` の登録式の入口もこの境界へ統合する。

シェーダーの正本・複製・`.meta` の GUID はこの分離で移動しない。SDK へのシェーダー同梱は維持する。HLSL を変更する段ではエンジン・GreenWare・GameHub テンプレートの全コピーを検索して更新する。

`ResourceManager` は登録簿と 5 つの種類別の窓口、寿命、診断でできている。`ResourceRegistry`（`ResourceRegistry.hpp` / `.cpp`）は 9 つの型別プールと、ハンドルから実体の解決・内容の更新・個別の返却・生死の照合・付随表（シェーダーのキャッシュと能力、バッファのメタデータ、メッシュレットのキャッシュ、描画先の色・深度の SRV 表、空の照明）を持つ。型ごとの違いは `ResourceTraits<Tag>` の特殊化 1 組に集め、`Get` / `Release` / `Update` / `IsLive` はタグで引くテンプレートである。`ResourceManager` はこのクラスを public 継承するので、呼び出し側は `resources.Get(handle)` のまま使える。登録簿は ResourceManager への参照を持たない。描画スレッドでの返却に要る判断（描画先の切り離しとスレッドの確認）は登録簿の `ReleaseOnRenderThread` が持つ。実体を作る窓口は種類ごとに別のクラスで、いずれも登録簿へ書ける唯一の friend である。`TextureStore`（`resources.Textures()`）はファイル読み込みのキャッシュ・公開・退避・ストリーミング・生成・アップロード・白テクスチャを、`ShaderLibrary`（`resources.Shaders()`）はシェーダーの読み込み・再読み込み・能力・エラー材質を、`BufferStore`（`resources.Buffers()`）は頂点・添字・定数・構造化・加速構造のバッファの生成と状態・メタデータ・メッシュレット・定数バッファの一括更新を、`RenderTargetStore`（`resources.RenderTargets()`）は描画先と計算・動的テクスチャの生成と SRV の問い合わせを、`PipelineStateStore`（`resources.Pipelines()`）はパイプライン状態の生成を持つ。加速構造は専用の窓口を作らず BufferStore に置く。プールは登録簿の `m_accelerationStructures`、構築は IRayTracingDevice の非公開の入口で、バッファの状態・メタデータ・同期の契約（`BufferStateReadScope`）と同じ CPU 記録キューを共有し、種類ごとのまとまりとして独立した状態を持たないためである。`ResourceLifetime`（`resources.Lifetime()`）は寿命で、持ち主の登録・`AcquireOwnedSystem<T>`・`Reset`・`CurrentEpoch`・`AdvanceFrame`・描画先の切り離し・終了時の解放・生存 Manager の台帳を持つ。`ResourceDiagnostics`（`resources.Diagnostics()`）は生存資源の集計とリーク見張りを持つ。`ResourceManager` 自身に残るのは構築と破棄の順序、7 つの窓口、`Active()` だけで、種類別の関数は持たない。ビューごとの描画状態は ResourceManager の持ち物ではなく、Features の持ち主 `RenderResources` (`resources.Lifetime().AcquireOwnedSystem<RenderResources>()`) が持つ。以前の friend（InstanceBatcher・Material・TicketFactory・BufferStateReadScope・TextureCache・CpuShadowTransferScope・RendererFactory）は公開の窓口へ置き換えた。BufferStateReadScope だけは読みの証明を発行する権限のため `BufferStore` の friend として残している。実体の型ごとの関数は DLL をまたぐため、非テンプレートの静的関数を export し、ヘッダーのテンプレートはそれへ転送するだけにしている。

### 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）

GPU 資源の持ち主は `IGpuResourceOwner`（`Graphics/RHI/Resources/GpuResourceOwner.hpp`）の `CreateResources(ResourceManager&)` / `ReleaseResources(ResourceManager&)` で寿命を持つ。`IRenderPass` はこれを継承し、既定は何もしない。使う側が世代の値を前回値と比べて作り直したり、関数内 static にキャッシュを置いたり、`Execute` の中で初めて資源を作ったりしない。

ResourceManager は持ち主の登録簿を持ち、次の順で通知する。どれも資源管理スレッド（描画フレームの外）で呼び、`Execute` 中には呼ばない。実体の確保・解放は ResourceManager の API が描画スレッドへ同期するので、フック内で `Buffers().CreateConstant` / `Release` を直接呼んでよい。

| 時点 | 呼ばれるフック |
|---|---|
| `RegisterResourceOwner` | `CreateResources`（すぐ） |
| `Reset`（デバイス再生成・解像度変更など） | `ReleaseResources`（登録の逆順、ハンドルが有効なうち）→ 全資源の破棄と世代の更新 → `CreateResources`（登録順） |
| `UnregisterResourceOwner` / `PrepareRendererShutdown` / Manager の破棄 | `ReleaseResources` だけ |

`ReleaseResources` は何度呼んでも安全にする。パスは毎フレーム `AddPass` で作り直されるため、フレームをまたぐ資源はパスのメンバーではなく `ResourceManager::Lifetime().AcquireOwnedSystem<T>()` で得る持ち主 `T` に置き、パスは `T` を使うだけにする。`T` は Manager ごとに 1 つで、初回の取得時に作られて登録され、Reset をまたいで同じ実体を返す。複数 Manager があっても持ち主は別々になる。

PSO のキャッシュはこの仕組みの対象外で、6.1.2 の先回りの仕組みに従う。

**使い分け: 作り直しは持ち主、照合は `ResourceEpoch`。**

| 目的 | 使うもの |
|---|---|
| Reset で GPU 資源を作り直す（返す・作る） | 持ち主の `CreateResources` / `ReleaseResources`。世代の値を比べて作り直さない |
| 「この結果（チケット・publication・読み戻し・レシート・履歴キーなど）は今の Manager の今の世代で作られたか」の確認 | `ResourceEpoch`（`Graphics/RHI/Resources/ResourceEpoch.hpp`） |

`ResourceEpoch` は ResourceManager のインスタンス ID と世代の組の値型で、結果を作った時点で `resources.Lifetime().CurrentEpoch()` を取って結果に添え、使う時点で `epoch.IsCurrent(resources)` で確かめる。等価比較もできる（同じ Manager の同じ世代でだけ等しい。Reset を挟むか別の Manager なら等しくない）。既定値は無印で、どの Manager にも一致しない。`ResourceManager::GetResetVersion()` は廃止した。診断の表示用に世代の数値が要るときだけ `GetGeneration()` を使い、照合には使わない。

共通部品の `DynamicBufferPool` と `SizedRenderTarget` は世代を見ない。使い手は持ち主（`IGpuResourceOwner`・`AcquireOwnedSystem<T>()`・`ResourceOwnerBinding`）になり、`ReleaseResources` から `ReleaseAll(resources)` / `Release(resources)` を呼ぶ。`RenderResources`（ビューの描画ターゲット）、機能ごとの持ち主（後述）、DebugDraw、軌跡・粒子・スキニング・骨姿勢の再生・Editor のアニメーションプレビューの線分描画はこの形で、関数内・ファイルの `static` のプールは無い。`SizedRenderTarget` は `Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp` にある。

#### 共通資源の持ち主（決定 2026-12-07、D15-B）

旧 `RenderSharedResources`（約 170 個のメンバーを 1 つの構造体へ集めたもの）は廃止した。資源は機能ごとの `IGpuResourceOwner` が持ち、パスは `resources.Lifetime().AcquireOwnedSystem<T>()` で引く。`RenderResources` はビュー単位の描画ターゲットと、その準備 (`PrepareViewResources`) だけを持つ。

| 持ち主 | 持つもの | 置き場所 |
|---|---|---|
| `CommonRenderResources` | フレーム・オブジェクト・ライトの定数バッファ、既定・ワイヤー・後処理・集光模様の PSO、色・深度コピーのシェーダー、拡張の共有状態 (`extensionState`) | `Graphics/Frame/Resources/` |
| `ShadowResources` | 影マップ・局所光の影・ライト Cookie の描画ターゲットと焼き直しの記録、影のシェーダー・定数バッファ、ステンシルボリューム | `Graphics/Features/Geometry/Lighting/` |
| `ProbeCaptureResources` / `SkyResources` / `ClusterLightResources` | 反射・ライトプローブの捕捉、空・IBL・大気、クラスターライト | 同上 |
| `DeferredResources` / `VelocityResources` / `OutlineMaskResources` / `MeshOcclusionResources` | G-buffer と直接ライトマップ、速度、選択・オブジェクトマスク、遮蔽判定 | `Graphics/Features/Geometry/` |
| `SkinningComputeResources` / `DecalResources` / `ParticleResources` / `TrailResources` / `TerrainRasterResources` | スキニング、デカール、粒子 (プール含む)、軌跡、地形の描画 | `Graphics/Features/Geometry/` の下位ディレクトリ |
| `PostProcessResources` / `VolumetricCloudResources` / `FroxelFogResources` | ポストプロセス、体積雲 (ノイズ焼き込みは `CloudNoiseBake.hpp`)、フロクセル霧 | `Graphics/Features/PostProcess/` |
| `MeshletDrawResources` | メッシュレット描画の PSO・圧縮用バッファ・ストリーム | `Graphics/Features/Pipeline/Geometry/` |

- 寿命: 持ち主は Manager が所有し、Reset をまたいで同じ実体を返す。Reset は登録の逆順で `ReleaseResources`、Manager の全資源破棄と世代の更新、登録順の `CreateResources` の順に進む。レンダーターゲットの返却は、登録簿が実体を消す直前に全持ち主へ `OnRenderTargetReleased` で知らされる (既定は何もしない。ビューの出力先を持つ `RenderResources` だけが使う)。旧 `RenderSharedResources` は `RenderResources` ごと作り直されていたが、持ち主は実体が残り、Reset 直後に作り直された資源を持つ。`CommonRenderResources::PrepareFrame` が作成・Reset 直後のフレームでだけ true を返し、Engine は他のキャッシュ (スキニング・インスタンス・デカール・カスタムパスの材質) を捨てる契機にする。
- 遅延作成: 地形・遮蔽判定・速度の切り抜きなど、使われたときにだけ作る資源は従来どおりパス側が不足分を作る。持ち主は ReleaseResources でそれらも返す。
- パスへの渡し方: 毎フレームの束 (旧 `RenderPassHandles`) は無くした。パスは持ち主を `ReadPart` / `RenderPassWith` の Inputs で直接読む。持ち主が無いとき (まだ Acquire していない) は、ビュー準備側は `TryGetOwnedSystem` で空として扱う。
- 互換用の窓口 (旧 `Shared()` など) は置かない。テストは `renderer_test::AcquireEmptyOwner<T>` (`Tests/Graphics/Fixtures/EmptyOwnerFixture.hpp`) で空の持ち主を取り、偽のハンドルを差し込む。

### 6.1.2 PSO の流れ（描画を積んだ時点で先回りして並列に作り、記録では引くだけ）

PSO (`ID3D12PipelineState`) のコンパイルは数十 ms かかり得る。決定 (2026-12-10): パスは PSO を意識しない。描画器が実際に積まれた描画から鍵を作り、ワーカーで先回りして並列に作る。

2026-12-07 の «準備段階でパスが要求を書き、切れ目でまとめて作る» 方式は廃止した。理由は 3 つある。

- 要求 (`RequestPipelines`) と描画 (`Execute`) の二重管理になり、37 のパスで描画の条件を書き写す必要があった。食い違うと描画中の作成に落ちる。
- まとめて作る `Flush` は描画スレッドで直列に実行していた。描画中に作る場合と同じフレーム・同じスレッドなので、カクつきはほとんど減っていなかった。
- 描画中の作成の経路で、`ComPtr` の単項 `&` によって PSO が null になる不具合 (2026-12-10) が出た。選択輪郭を有効にするとタイヤ・UI・SceneView・Render Pass Viewer が消えた。

流れ:

1. **先回り** — パスが `IRenderContext::Submit` (または `CullDraw`) で描画を積むと、`ThreadedRenderer` が生産側スレッドでハンドルの組 (シェーダー, PSO 記述, トポロジー, メッシュシェーダー経路, 束縛中の描画先 `DrawTargetBinding`) を見る。初めて見る組なら `IPipelinePrecompiler::PrecompileDraw` を実デバイスへ直接渡す (表の分類は LOCAL)。`IPipelinePrecompiler` は描画パスの窓口 (`IRenderContext`) とは別のインターフェースで、パスからは見えない (6.2.8)。束縛中の描画先は `SetRenderTarget` / `SetRenderTargetFace` / `SetRenderTargetColors` / `BeginFrame` で生産側でも追う。
2. **鍵と作成** — `DX12Renderer::PrecompileDraw` は資源を引き、描画時と同じ `DX12PipelineResolver::MakeDrawInputs` で鍵を作って `DX12PsoCache::Precompile` へ渡す。キャッシュは鍵を表 (`PipelineTable`) に «作成中» として予約し、シェーダーのバイトコードと入力レイアウトの複製 (`DX12ShaderSnapshot`) を持たせたジョブを `PipelineCompileWorkers` (既定 1〜4 本) で実行する。`ID3D12Device` の作成関数は複数スレッドから同時に呼べる。
3. **引く** — 描画スレッドが記録するとき、`DX12PipelineResolver::ResolveDraw` → `DX12PsoCache::GetOrCreate` が表を引く。完成していれば返し、作成中なら終わるまで待ち、誰も作っていなければその場で作る。PSO は値 (`ComPtr` のコピー) で受け取り、表の要素のアドレスは外へ出さない。
4. **検出** — その場で作った件数を `GetLateBuildCount` で数え、パスと鍵の組ごとに 1 回だけ警告 `pass X compiled a PSO on the render thread in N ms (shader=... 鍵の中身)` を出す。先回りの経路を通らない描画 (描画スレッド上で同期実行される `RenderDebugPreview` など) が対象になる。`IPipelinePrecompiler::GetLatePipelineBuildCount` は診断・テスト専用。
5. **失敗** — 作成に失敗した鍵は 1 回だけログへ出し、再試行しない (`GetOrCreate` は nullptr を返し、描画は `DX12Renderer::RejectDraw` が段とシェーダーを 1 回だけ警告して捨てる)。シェーダー再読み込み (`ClearPipelines`) は作成中が無くなるまで待ってから記録を捨てる。`ThreadedRenderer` のふるいはシェーダーの版 (`ShaderLibrary::Version`) が変わると空にする。

- 表 `src/RHI/State/PipelineTable.hpp` とワーカー `src/RHI/State/PipelineCompileWorkers.hpp` は GPU 無しで単体テストする (`PipelineTableTests`)。先回りの振り分けは `ThreadedRendererCallKindTests`、鍵の規則は `DX12PipelineResolverTests`。
- スレッド: `Precompile` と `PrecompileDraw` は任意のスレッドから呼べる。表は錠で守る。その場での作成の計数と警告は描画スレッドだけが触る。
- 停止: `DX12PsoCache::Shutdown` は積まれたジョブを最後まで実行してからワーカーを止める。予約した鍵を作らずに捨てると、待っている描画が進まなくなるため。
- 先回りは «ふるい» なので、外れても描画は正しい (描画スレッドがその場で作る)。パスや撮影の入口に PSO の要求を書く必要は無い。
- 鍵のシェーダーは中身のハッシュ (`DX12Shader::GetContentHash`: 各段のバイトコードと入力レイアウトの FNV-1a 64) で指す。起動をまたいでも同じ値になり、次の «記録» の鍵と描画の鍵が一致する。

#### PSO の記録 (決定 2026-12-10: 前回作った PSO を次の起動で先に作る)

先回りは描画を積んだ時点からなので、起動直後・シーンを開いた直後の最初の 1 フレームは作成が間に合わない。そこで、作った PSO の作り方を次の起動へ持ち越す。

- 何を残すか: PSO の作り方 (シェーダーのバイトコード・入力レイアウトと、鍵の描画状態) だけを残す。ドライバーがコンパイルした PSO そのもの (`GetCachedBlob` / `ID3D12PipelineLibrary`) は残さない。ドライバーや GPU が変わると使えず、ドライバー自身も PSO をディスクへキャッシュするため、作り方さえ早く流せば 2 回目以降の作成は速い。
- 置き場所: `<ProjectRoot>/Library/PipelineCache/<バックエンド名>.psocache` (DX12 なら `DirectX12.psocache`)。`Library/` はプロジェクトの生成物なので、消しても次の起動で作り直される。形式は `src/RHI/Platform/DX12/Pipeline/DX12PipelineCacheFile.hpp` (先頭の印 `FBZZPSO`・版・bindless の有無・シェーダーの表・PSO の鍵)。版・bindless が今と違うか、途中で切れた・余りがあるファイルは読まずに捨てる。
- 流れ:
  1. `core::Application::SyncPipelineCacheFile` が毎フレームの開始 (と Editor の起動時の先行描画の前) にプロジェクトのルートを見て、変わったときだけ `IRenderFrameControl::SetPipelineCacheFile` を呼ぶ (表の分類は LOCAL。`ThreadedRenderer` は実デバイスへそのまま渡す)。
  2. `DX12PsoCache::SetPersistentFile` は今のファイルへ記録を書いてから、新しいファイルを錠の外で読み、記録へ足す。まだ表に無い PSO は急がない列 (`PipelineCompileWorkers::EnqueueBackground`) へ積む。
  3. 急がない列のジョブは、実行が始まってから鍵を予約する。描画の先回り (`Enqueue`) は常に急がない列より先に取られるので、描画スレッドが待つのは実際に作成中の 1 件だけで、記録の数百件の後ろに並ぶことはない。先に描画が予約した鍵はそちらに任せる。
  4. 作れた PSO (先回り・描画スレッドでのその場の作成) は記録へ足し、この起動で使った印を付ける。記録から先に作った PSO は、描画の先回りで同じ鍵が来たとき (`Precompile` の予約が外れたとき) と、描画スレッドが作成中を待ったときに印が付く。
  5. `DX12PsoCache::Shutdown` は、記録から読んでまだ始まっていない作成を飛ばし、ワーカーを止めてから記録を書く。
- 掃除: 書くとき、使った PSO は «使われなかった起動の回数» を 0 に戻し、使わなかった PSO は 1 進める。`MAX_UNUSED_SESSIONS` (8) を超えたもの (消えた・書き換えたシェーダーの PSO など) は残さない。プロジェクトを切り替えても記録は捨てない (エンジンのシェーダーはプロジェクトをまたいで同じなので、次のファイルにも役立つ)。
- 制約: 先回りの経路の外の描画が、記録から作った PSO を作成完了後に引いた場合は印が付かない (毎描画で記録の錠を取らないため)。その PSO は 8 回の起動の後に記録から落ち、次にその場で作ったとき再び記録される。記録は起動中、残すシェーダーの中身の複製をメモリに持つ (シェーダー数百本で数 MB〜十数 MB)。
- テスト: 形式の往復と壊れたファイルの拒否は `DX12PipelineCacheFileTests` (GPU 無し)。急がない列の順序は `PipelineTableTests`。

### 6.1.3 DX12 バックエンドの部品構成 (DX12Context / DX12Renderer の分割)

`DX12Context` と `DX12Renderer` は、1 クラスに状態が集まりすぎて責務ごとの検証ができなかったため、次の部品に分けた。`DX12Context` はデバイスを持ち、部品を所有して初期化順と解放順を決める。部品への転送関数は置かず、呼び出し側は `GetFrameSync()` / `GetSwapChain()` / `GetDescriptors()` / `GetUploads()` で部品を直接引く。`IRenderer` 系のインターフェースは変えていない。

| 部品 | 責務 | 置き場所 (`Projects/Graphics/src/RHI/Platform/DX12/`) |
|---|---|---|
| `DX12FrameSync` | コマンドキュー (DIRECT / COMPUTE)、フェンス、フレームスロット、記録フェーズ、遅延解放 (`DeferRelease`)、PIX の論理スコープ、外部記録の世代 | `DX12FrameSync.hpp/.cpp` |
| `DX12SwapChain` | スワップチェーン、バックバッファ、RTV / DSV ヒープ、リサイズ、Present | `DX12SwapChain.hpp/.cpp` |
| `DX12DescriptorHeaps` | ImGui 用 SRV、永続 bindless ヒープ、CPU 記述子の確保と返却 | `DX12DescriptorHeaps.hpp/.cpp` |
| `DX12BindlessSlotAllocator` | bindless 枠の台帳 (GPU を使わない純粋なクラス。フェンス通過後にだけ再利用) | `DX12BindlessSlotAllocator.hpp/.cpp` |
| `DX12UploadQueue` | 転送キュー、バッファ・テクスチャの転送、アップロード状態の回収 | `DX12UploadQueue.hpp/.cpp` |
| `DX12GpuProfiler` | GPU タイムスタンプ、読み戻し、PIX のフレーム・ビュー・パスの枠 | `DX12GpuProfiler.hpp/.cpp` |
| `DX12PipelineResolver` | PSO の要求・作成・検索。要求と描画が同じ鍵を作る静的関数を持つ | `DX12PipelineResolver.hpp/.cpp` |
| `DX12RenderTargetState` | 束縛中の描画先 (RT・色面・キューブ面)、ビューポート、シザー | `DX12RenderTargetState.hpp/.cpp` |
| `DX12RootBindingCache` | ルート CBV / ルートシグネチャ / PSO / ヒープの冗長設定の記憶、フレーム共通の既定の束縛アドレス | `DX12RootBindingCache.hpp` |
| `DX12DeviceHost` / `DX12DeviceFeatures` | DXGI ファクトリー・デバイスの作成と GPU 検証の設定 / デバイスの機能判定 (SM・DXR・Mesh Shader・bindless・Resource Heap Tier・Enhanced Barriers) | `DX12DeviceHost.hpp/.cpp`、`DX12DeviceFeatures.hpp/.cpp` |
| `DX12StateTracker` | 資源の状態の追跡とバリアの記録。描画グラフが計画したバリア (Enhanced Barriers か従来のバリア) と、グラフの外の束縛のたびの遷移を同じ列から出し、種類ごとに数える | `Commands/DX12StateTracker.hpp/.cpp`、変換は `Commands/DX12BarrierTranslation.hpp/.cpp` |

`DX12Renderer` に残るのは Draw / Compute の記録と、資源・描画先の遷移の調整である (`DX12Renderer*.cpp`)。

- **初期化順**: デバイス → `DX12FrameSync` → `DX12SwapChain` → `DX12DescriptorHeaps` → `DX12UploadQueue` → コマンドシグネチャ。`DX12Renderer::Init` は `DX12Context` の後に `DX12PipelineResolver` と `DX12GpuProfiler` を初期化する。
- **解放順**: `DX12Renderer::Shutdown` は `DX12GpuProfiler` → `DX12PipelineResolver` → 状態追跡 → アップロードアリーナ → `DX12Context` の順で、`DX12Context::Shutdown` は GPU を待ち切って (フェンスをフラッシュして) から、遅延解放の列 → アップロード → 記述子 → スワップチェーン → フレーム同期の順に解放する。GPU が参照し得る資源を、フェンス完了前に捨てない規則は分割前と同じ。
- **フェンス値の規則**: 資源・bindless 枠の解放は `DX12FrameSync::GetRetirementFenceValue` (フレームが開いていれば次のフェンス値、閉じていれば 1 つ前) を共有する。`DX12Context::RetireCompletedWork` が完了値を各部品へ配る。
- **GPU なしで検証できる部分**: `DX12BindlessSlotAllocator` (`DX12BindlessSlotAllocatorTests`)、`DX12RenderTargetState` / `DX12RootBindingCache` の値の規則 (`DX12RenderTargetStateTests`、`DX12RootBindingCacheTests`)、`DX12PipelineResolver` の鍵の決定 (`DX12PipelineResolverTests`)。キュー・フェンス・スワップチェーン・転送はデバイスが要るため `GraphicsStandalone` の範囲である。

### 6.2 RenderViewInputs の解体

GPU 定数レイアウト、機能別資源、View 状態、入力データを別の型へ分ける。Graphics のパス文脈は GraphicsContext、RenderView、RenderScene の読み取り専用入力と、申告済み PassResources だけを提供する。Scene / physics::World / Component / Asset Model は含めない。

巨大だった旧 RenderPassHandles を単に別ディレクトリへ移さず、影・画面空間・水・VFX 等の機能別資源に分ける。パスの Setup と Execute は同じファイルで維持し、未申告の資源アクセスを許さない。グラフの資源のバリアは計画が申告から決め (8.14)、キュー・フェンスとグラフの外の資源の遷移はバックエンドが担当する。

実装は 8.6 に記す。旧 `RenderPassHandles` は機能別の基底型 (分割時は 10 個。スキニング・選択・VFX の 3 型は、資源を持ち主 (`SkinningComputeResources`・`OutlineMaskResources`・`DecalResources`・`ParticleResources`・`TrailResources`) と `RenderViewResources` へ戻して削除した)、`RenderViewInputs` は入力・バインド・ビュー配置・カリング・遮蔽・画面空間・レイトレ・水・影・環境・スキニング・粒子・統計の基底型 14 個を束ねる。`ctx.xxx` の名前と型は変えていない。`RenderPassHandles` と `CommonPassHandles` は段 4 で削除し、フレーム・オブジェクト・ライトの定数と既定 PSO は `CommonRenderResources`、ビューごとの値 (`advancedGraphicsCB` など) は `RenderViewResources` が持つ。パスや補助関数の引数を必要な基底型だけへ絞る作業は終わった。パスは読む部品を `RenderPassWith` の Plan / Inputs に型で並べて受け取る (6.2.5)。

### 6.2.1 パス間の値の渡し方 (型付きブラックボード)

あるパスが Execute で書き、別のパスが読む値は `RenderViewInputs` のフィールドに置かず、`RenderPipeline` が持つ型付きブラックボードで渡す。

- キーは `BlackboardKey<T>` の `inline constexpr` 定数で、機能ごとのヘッダー (`Graphics/Frame/Passes/Blackboard/*BlackboardKeys.hpp`、名前空間 `bbkey`) に置く。型と名前を持つので、型違いの読み書きはコンパイルで落ちる。
- 書き手は Setup で `WriteBlackboard(key)`、読み手は `ReadBlackboard(key)` (書き手が居なければ Plan が失敗する) か `ReadBlackboardIfWritten(key)` (書き手が居れば後ろに並べるだけで、居なくても Plan は通る) を申告する。内部では `bb:<キー名>` という名前の資源として既存の依存解析に載るため、順序の入れ替えと検査は資源と同じ仕組みで働く。ブラックボード名は寿命解析と MinimizeLifetimes の対象外。
- Execute では `resources.Blackboard(key)` (または `ctx.Res().Blackboard(key)`) で読み書きする。申告していないキーは `WarnIfUndeclared` と同じ扱いで警告する。
- ブラックボードは `RenderPipeline::BeginBuild()` でフレームごとに空になり、実行後も `RenderPipeline::Blackboard()` で読める。グラフの外 (プローブ捕捉・単体テストの直接呼び出し) では `RenderViewInputs::outsideGraphBlackboard` が使われる。
- 計画時に決まる値 (`ssrPassPlanned`・`specularProvider`・`waterMediumPlanned` など) はこれまでどおり ctx に置き、ビュー構築の段でだけ書く。Execute の結果は別名のキーに分ける (例: 計画 `specularProvider` (RAY_TRACED) と結果 `EXTERNAL_REFLECTION_OUTCOME`)。水の媒質・界面は、計画値と失敗キー (`WATER_MEDIUM_INVALIDATED` など) を `IsWaterMediumActive(ctx)` / `IsWaterInterfaceActive(ctx)` で合成して読む。
- 遮蔽の作業領域 (`OCCLUSION_MESH_ARGUMENTS`・`OCCLUDER_ITEMS`・`OCCLUSION_COUNTED`) は、ビュー × フレーム単位の寿命なので `ResourceManager` 単位の持ち主ではなくブラックボードに置く。使うパスは `DeclareOcclusionWorkspaceUse(builder)` で申告する。

### 6.2.2 拡張点 (IRenderExtension)

`IRenderExtension` は `Features/Pipeline/View/IRenderExtension.hpp` にある (フックの引数がすべて Features の型のため。Frame と RHI は知らない)。通常経路 (`BuildViewPipeline`) は、機能ごとの処理を `IRenderExtension` の一覧として呼ぶだけで、どの機能が登録されているかを知らない。開発保留中の RayTracing / PathTracing はこの拡張の 1 つとして登録する (`RayTracingRenderExtension`)。拡張を登録しなければ、拡張が足すパス・計画値・準備は一切走らない。

- 一覧は `ViewPipelineExtensions::renderExtensions` (借用の span) で `BuildViewPipeline` へ渡す。保持するのは Engine の `RenderExtensionRegistry` (`Engine/Rendering/Extension/`) で、ホスト (EditorLauncher の main、Standalone の `StandaloneProjectModule::OnInit`) が起動時に 1 回登録する。テストは `ScopedRenderExtensions` で一覧を入れ替える。
- フックと呼び出し順: `BeginViewBuild` (前回の計画値を戻す) → `PrepareView` (通常経路が描画計画を解決する前の準備) → 通常経路の計画の解決 → `PlanView` (拡張が持つ計画値を決める) → `BuildWholeView` (true を返すと、その拡張がビュー全体を組み、通常経路は何も足さない。PathTracing 用) → `AddAfterGBufferPasses` (表面入力が揃った後、照明合成より前) → `AddPresentationDiagnostics` (提示直前の診断パス)。
- 拡張が構築の途中経過を持つ場合は、次の `BeginViewBuild` で捨てる。呼び出しは描画スレッドだけで、1 つのビューの構築は入れ子にならない。
- 通常パスが拡張の結果を読むときは、結果をブラックボードのキーで受け取る。計画時に通常経路が読む値は、拡張の名前を持たない汎用の計画値にする (反射の解決を画面空間以外の経路が担う `externalReflectionResolvePlanned`)。
- 拡張が Engine の資産データから作る入力は、Engine 側の `IRenderExtractionExtension` が抽出し、描画入力 (`RenderMaterial`・`RenderLightingInput`・`RenderEnvironmentInput`・`EffectRenderInputs`) の `RenderExtensionPayloads` (拡張 ID をキーにした型消去の箱) に載せる。Engine の抽出は `RenderExtensionRegistry` の `ExtractMaterial`・`ExtractLights`・`ExtractEnvironment`・`ExtractEffects` を呼ぶだけで、拡張固有の型を持たない。
- 拡張がビュー単位・共有で持つ状態 (GPU ハンドル・履歴・準備結果) は、`RenderViewResources::extensionState` / `CommonRenderResources::extensionState` (`RenderExtensionState`、拡張 ID をキーにした型消去の箱) に預ける。状態を作るのは組み立ての 1 か所 (`IRenderExtension::RegisterStates`、`PrepareView` の直前に呼ばれる。`RenderExtensionState::Register`) だけで、取り出す関数 (RT なら `RayTracingView`・`RayTracingShared`) は作らずに読むだけ (2026-12-12、RT-1)。通常経路は `BeginFrame` (ビューの準備の開始)・`ReleaseAll` (リサイズ・解放・実験機能の許可を外したとき) の通知だけを送り、中身を読まない。
- RASTER 以外の描画方式の解決は `IRenderExtension::ResolveRenderMode` が引き受ける (`IRenderModeResolver` 越し)。拡張が無ければ `ResolveRenderPlan` は RASTER へ戻し、理由 `RENDER_MODE_EXTENSION_UNAVAILABLE` を返す。
- 拡張が通常経路へ求める値 (スキニング出力の保持・プローブ捕捉の予算) は `ContributeDemands` が `RenderExtensionDemands` へ書き、通常パスは `RenderViewInputs::extensionDemands` だけを読む。
- パス文脈 (`RenderViewInputs`) は `IRenderer` 全体ではなく、`IRenderContext`・`IRenderGraphCommands`・`IRendererInfo`・`IRenderResourceOperations`・`IRayTracingDevice` への参照を `commands`・`graphCommands`・`info`・`resourceOps`・`rayTracing` として持つ。パスが読む窓口 (`ViewCore::Commands`) は `commands` だけを見せ、`graphCommands` (計画したバリアと撮影のプレビュー) は描画グラフの仕組みだけが使う (6.2.8)。フレーム制御と GPU 計測のビュー設定は組み立て側が `IRenderer` / `IGpuProfiler` として明示的に受け取る。Engine の `scene::RenderViewInputs` も `IRenderer&` のメンバーを持たない (`EngineRenderViewInputsNarrowingTests` で固定)。スキニング準備と `RenderSystem` は `IRenderer&` を引数で受け取る。
- 加速構造の生成・構築は `IRayTracingDevice` に切り出した。`IRenderer` の束ねには含めるので、呼び出し側は変わらない。

### 6.2.3 RenderGraph の構成 (宣言・計画・実行・ブラックボード)

`RenderGraph` は 4 つの役割を別のクラス・ヘッダーに分け、自身は 4 つを持って計画と実行の手順をつなぐだけの型にした。呼び出し側は必要な相手を直接使う。

| 役割 | クラス | 持つもの |
|---|---|---|
| 宣言 | [RenderGraphDeclaration](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp) | 登録したパス・論理出力・資源の形。パス側の申告は [PassBuilder](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/PassBuilder.hpp) |
| 計画 | [RenderGraphPlanner](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp) | 依存解析・不要パスの除外・実行順・キューの割り当て・資源寿命とエイリアス・バリアの並び・検査・計画の文字列化・Plan 失敗の報告 (デバッグフック) |
| 実行 | [RenderGraphExecutor](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraphExecutor.hpp) | 計画した順でのパス呼び出しと CPU/GPU 計測フック。資源の束縛は [RenderResourceRegistry](../../Projects/Graphics/include/Graphics/Frame/Resources/RenderResourceRegistry.hpp) と `PassResources` |
| ブラックボード | [RenderBlackboard](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderBlackboard.hpp) | パス間の値 (6.2.1) |

- 共有の値型 (`RenderGraphResourceDesc`・`RenderGraphPass`・`RenderGraphExecutionReport` など) は [RenderGraphTypes.hpp](../../Projects/Graphics/include/Graphics/Frame/RenderGraph/RenderGraphTypes.hpp) にある。
- 実装は `Projects/Graphics/src/RenderGraph/` の .cpp にあり、ブラックボードのキーなどテンプレートだけがヘッダーに残る。
- `RenderPipeline` は `m_graph.Declaration()` へ登録し、`m_graph.Planner()` で方針を決め、`m_graph.Executor()` へ計測フックを渡し、`m_graph.Blackboard()` をパスへ渡す。
- 検証は `RenderGraphDeclarationTest` / `RenderGraphPlannerTest` / `RenderGraphExecutorTest` が各クラスを単独で、`RenderGraphBundleTest` が束ねる境界を、既存の `RenderGraphTest` / `RenderBlackboardTest` が全体の契約を固定する。

### 6.2.4 描画スレッドへの受け渡し (RenderCommandTransport と ThreadedRenderer)

描画スレッドを使う構成の `IRenderer` は、受け渡しと代行の 2 つの型に分かれる。`RenderCommandTransport` (`src/RHI/Commands/`) は実デバイスを知らず、コマンドの記録・パケット化と公開、描画スレッドの起動・停止、同期 (`Sync`)・待ち・終了の順序を持つ。生産側スレッドが主な呼び出し元で、ロックは `m_executionMutex` → `m_commandsMutex` の順に取る。`ThreadedRenderer` は `ThreadedRendererCalls.hpp` の表 (呼び出し名・分類・所属の 3 列) に従って `IRenderer` の各呼び出しを transport へ積む代行で、資源生成・読み戻しは基底の `ThreadedRendererResources` が同期に変える。

ImGui の描画データの複製は `ThreadedImGuiRenderer`、`IRenderer&` から窓口を引く登録簿は `RenderFacadeRegistry`、窓口が無い構成への直接実行は `NativeCommandExecution` が持つ。他モジュールのフック (`gpu_cull_detail`、`buffer_state_detail` など) は `ThreadedRendererHooks.cpp` に集め、早期送信や読み取り境界の観測は `ThreadedRenderer::Transport()` から transport を直接呼ぶ。詳細は [描画スレッド](render-thread.md) を参照する。

### 6.2.5 パスの書き方 (RenderPassWith、Plan と Inputs)

新しいパスは `RenderPassWith<Self>` を継承して書く。パスが読む部品 (入力の一部) を、パスの中の 2 つの構造体に型で並べるだけで、`IRenderPass` の 3 つの契約 (有効かの判定・申告・記録) を満たす。`RenderViewInputs` 全体 (旧 `ctx`) は部品にできない。

- 部品の種類 (取り出しの経路は `Frame/Passes/PassPartSource.hpp` の `ResolvePart` 1 つだけ):
  - 共通部分 `ViewCore`: 描画の記録 (`Commands()`)・資源の管理器 (`Resources()`)・カメラ・描画を許すレイヤー・ビューの配置 (`Layout()`)・シーン入力・申告済みの資源 (`Res()`)・資源の持ち主 (`Owner<T>()`) を読む窓口。設定の全体 (`RenderSettings`) は見えない。
  - 入力の基底型: `RenderViewLayout` (解像度・ジッター・錐台)、`RenderCullingState`、`RenderOcclusionState`、`RenderScreenSpaceState` (SSR・SSAO・GTAO・TAA の計画値、GBuffer の深度が書き終わったか、前方描画へ渡す AO・接触影)、`RenderSelectionState` (選択の輪郭・オブジェクトマスクを描くか)、`RenderWaterState`、`RenderEnvironmentState` など。ビューを組む側 (`BuildViewPipeline`・`PrepareScreenSpaceViewEffects`) だけが書き、パスは読むだけ。
  - 設定の節: `ShadowSettings`・`SSRSettings`・`TAASettings`・`PostProcessSettings` など、`RenderSettings` の直下のメンバーの型 (一覧は `RENDER_SETTINGS_SECTIONS`)。パスに設定の全体は渡さず、読む節だけを型で書く。複数の節をまたぐ判定 (例: 体積ライトが有効か) は、節を引数にした 1 つの関数 (`IsVolumetricLightActive(volumetricLight, graph)`) に置き、`RenderSettings` のメンバー関数はそこへ転送する。判定式を 2 か所に書かない。
  - 資源の持ち主 (`IGpuResourceOwner` の派生) と、ビューごとの資源 `RenderViewResources` (Inputs だけは非 const の参照で書ける。ビュー専用の描画先の確保・水中媒質の失敗の記録など)。
  - 補助関数の束: `ViewVisibility` (可視性の判定が読む部品の束。`core.Visibility()` で作る)、`GeometryDrawParts` (描画コールを組み立てる関数が読む束。`GeometryPassInputs` を Inputs に使うと `in.Parts()` で作れる)。値は持たず、入力が持つ部品への参照だけを持つ。
  - 入力の外から読む: 古い形の関数やテストは `ReadPart<T>(ctx)` で同じ部品を取り出す。書き込める部品は `WritePart<RenderViewResources>(ctx)` だけ。
- Plan: `IsEnabled` と `Setup` が読む部品。trivially copyable な部品だけを置ける。毎フレーム Plan の中身 (部品のバイト列) を前回と比べ、同じなら `IsEnabled` と `Setup` を呼ばずに前回の結果を使う (計画の省略)。省略の判断は `RenderPipeline` が行い、パスは意識しない。
- Inputs: `Run` (描画の記録) が読む部品。計画の省略には関係しないので、毎フレーム変わる値・ポインターを含む部品も置ける。
- Plan を持たないパス: 申告が Plan に置けないもの (登録簿の有無・シーンの中身・パスのコンストラクター引数) を読むときの形。`IsEnabled(const Inputs&)` と `Setup(PassBuilder&, const Inputs&)` を書ける。計画は省けず毎フレーム呼ばれる。例: `VolumetricLightPass`、`CompositePass`、`TaaPass`。
- キュー: 描画キューと並べて走らせてよい計算だけのパスは、Setup で `builder.UseQueue(GraphQueue::ASYNC_COMPUTE)` と望む。使えるか (能力と設定) はパスが調べず、計画が決める。パスの中で `BeginAsyncCompute` などを呼ばない ([render-graph.md「キューの割り当て」](render-graph.md))。
- 判定を状態の値へ落とす: Plan に置けない判定 (複数の節をまたぐ・環境変数・デバイスの能力に依存する) は、ビューを組む側で 1 回だけ決めて `Render*State` の bool に書き、Plan がそれを読む。例: `ssrPassPlanned` と `ssrQueueComposite` (`ResolveSsrQueueComposite`、`BuildViewPipeline` が書く)、`aoProvider`・`taaActive`。パスの中で同じ判定を計算し直さない。

書き方の例 (`ContactShadowsPass` の宣言と定義の骨格):

```cpp
// ヘッダー (ContactShadowsPass.hpp)
class ContactShadowsPass final : public RenderPassWith<ContactShadowsPass> {
public:
    struct Plan {                                              // IsEnabled・Setup が読むもの (値だけ)
        const ContactShadowSettings& contactShadow;            // 接触影が有効か
    };
    struct Inputs {                                            // Run が読むもの
        const ViewCore& core;                                  // 記録・資源・申告済みの資源
        const RenderViewLayout& layout;                        // 解像度
        const RenderScreenSpaceState& screenSpace;             // gbufferDepthReady
        const ContactShadowSettings& contactShadow;
        const CommonRenderResources& common;                   // 資源の持ち主
        const PostProcessResources& postProcessResources;
        const RenderViewResources& view;
    };
    std::string_view Name() const override { return "ContactShadows"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ContactShadowsPass, FBZZ_GRAPHICS_TEMPLATE_API);

// .cpp
bool ContactShadowsPass::IsEnabled(const Plan& plan) const { return plan.contactShadow.enabled; }
// Setup と Run は plan / in の部品だけを読んで書く
FBZZ_DEFINE_PASS_WITH(ContactShadowsPass, FBZZ_GRAPHICS_API);
```

Plan に置いてよいもの・いけないもの:
- 置いてよい: 値だけの部品 (設定の節、`Render*State` の bool、`RenderViewLayout` の解像度)。部品の中身が変わらない限り、計画の結果も変わらないものだけ。
- 置かない: `ViewCore` (中身が毎フレーム変わるように見え、省略が効かなくなる)、`std::vector`・`std::string`・`shared_ptr`・仮想関数を持つ型 (バイト列の比較が意味を持たない。コンパイル時に止まる)、登録簿 (`resourceRegistry`) の有無やシーンの中身を読む判定 (Plan を持たない形で `Setup(builder, Inputs)` を書く)、時刻・フレーム番号 (毎フレーム変わり、計画が省けない)。
- 入力の全体 (`RenderViewInputs`) の include・`static_cast`・Features での参照 (`RenderViewInputs&`)、新しい `*PassHandles` 型、`IRenderPass` の直接継承は AgentLint が止める (規則 `pass-view-inputs-include`・`pass-view-inputs-cast`・`features-view-inputs-param`・`pass-handles-type`・`pass-direct-irenderpass`・`raw-pass-registration`、全ファイルの検査は CTest の `GraphicsPassInputs`)。例外は `Projects/DevTools/AgentLint/graphicsPassInputs.mjs` の許可表に理由つきで書く。現在の許可は、`LambdaPass`・`HostPass` (Engine のパス列を 1 つのパスとして載せる橋)・`RenderPassWith` 自身だけで、描画パスはすべて `RenderPassWith` で書く。そのため `pass-direct-irenderpass` も ERROR にした (2026-12-12)。
- 入れ子の描画 (撮影の中で別のカメラから描く): `ViewCore::Capture(camera, options)` が主ビューの入力から撮影の入力を作り、`CaptureView` (`Frame/Passes/CaptureView.hpp`) に閉じ込める。撮影側の関数は `GeometryDrawParts{capture}` か `capture.Part<T>()` で部品だけを読み、入力全体は受け取らない。例: `ExecuteInstanceCapture(core, camera, ...)` (反射プローブ・補助ビューの撮影で配置物を描く)。
- Features の関数も入力全体を受け取らない: パスの外から呼ばれる関数 (Engine から呼ばれる空の撮影・プローブの撮影とベイク・水の媒質の準備・スキニングの実行・骨の再生) も、読む部品 (`ViewCore`・入力の基底型・設定の節・持ち主) か束 (`ViewVisibility`・`GeometryDrawParts`・`ShadowViewParts`) だけを引数に取る。入力を書く関数は、書く先の基底型を非 const の参照で受ける (例: `PrepareWaterMediumResources(core, culling, RenderWaterState& water, view)`、`PrepareSurfaceCaptureShading(core, RenderEnvironmentState& environment, viewShading)`)。入力全体を持つ側 (Engine の入口・テスト) は、`Frame/Passes` の窓口で部品を取り出して渡す: 1 つなら `ViewCore{ctx}`・`ReadPart<T>(ctx)`、束なら `GeometryDrawParts{PartReader{ctx}}` (`PartReader` は `Frame/Passes/PartReader.hpp`。`CaptureView` と同じ `Core()`・`Part<T>()` を持ち、束はどちらの窓口からも作れる)。`Features` の中で `RenderViewInputs&` を書いてよいのは、組み立て側 (`Pipeline/View/**`・`RenderPipeline`・`IRenderExtension` のフック。RayTracing ではフックを実装する `RayTracingRenderExtension.cpp` だけ) で、AgentLint の規則 `features-view-inputs-param` が止める (2026-12-12。RayTracing の部品化は 8.11)。

テストでパスを 1 つだけ動かすときは、`IRenderPass&` から `Setup` と `Execute` を呼ぶ (具体型の `Setup` は基底の `Setup(builder, ctx)` を隠す)。グラフを通さず `Run` だけを呼ぶなら `renderer_test::ExecutePassOutsideGraph` を使う。手で組んだ入力は、計画値 (`ssrQueueComposite`・`taaActive`・`gbufferDepthReady` など) を自分で書く。

### 6.2.6 判定ビュー (RenderCullingView、決定 2026-12-11)

規則は「**見えるか (視錐台・CPU/GPU の遮蔽) は判定ビュー、見え方 (LOD・距離・極小物・描画の行列) は描くカメラ**」。判定ビュー `RenderCullingView` (`Graphics/Frame/Culling/RenderCullingView.hpp`) は、判定のカメラ・判定のジッター・`viewProjection` (遮蔽深度・Hi-Z・GPU の判定で共通、ジッター込み)・`frustum` (ジッターなし)・判定のカメラの位置と向き・近クリップ・射影の Y 係数・平行投影か・`terrainOccluders` を持ち、`RenderCullingState::cullingView` に置く (毎フレーム変わるので Plan の部品にはしない)。組み立ては `MakeRenderCullingView` だけが行い、ビューごとに 1 回 (RenderSystem の `SubmitViewLighting`、撮影の入力は `MakeCaptureInputs`) 呼ぶ。Scene View の Game Camera Culling の別カメラ (`RenderSystemOptions::cullingCamera`) を読むのはこの関数だけで、パス・Features・Engine の抽出は判定ビューの値を読むだけで「別カメラなら」と分岐しない (AgentLint `occlusion-camera-outside-assembly`、`Projects/DevTools/AgentLint/cullingViewAssembly.mjs`)。距離・極小物の判定 (`RenderVisibilityQuery`、旧名 `RenderCullingView`) は描くカメラの位置と `cullCameraForward` に、判定ビューの錐台を組み合わせる。メッシュレットとクラスターの定数は、見えるかの行列 `MeshletDrawRequest::cullViewProjection` (定数の 256 バイト目、計 320 バイト) を、細かさの選択に使う `clusterView` と分けて受け取る。手でビューの入力を作るテストは、遮蔽を使う前に `MakeRenderCullingView` を呼ぶ (組み立てていないビューは遮蔽を準備しない)。詳細は [view-culling.md §9](view-culling.md)。

### 6.2.7 描画グラフの資源の ID (GraphResourceId、決定 2026-12-12)

描画グラフの資源は文字列ではなく、種別を型に持つ ID で指す。テクスチャを読む口にバッファの ID を渡す、加速構造を描画先にする、といった取り違えはコンパイルで止まる。作り方・使い方の詳細は [render-graph.md「申告と実体を同じ ID で結ぶ」](render-graph.md) にある。

- 型: `GraphResourceId<Tag>` (`Frame/RenderGraph/GraphResourceId.hpp`)。Tag は実体のハンドルと同じ (`RenderTargetTag`・`TextureTag`・`BufferTag`・`StructuredBufferTag`・`AccelerationStructureTag`) で、別名 `GraphTargetId`・`GraphTextureId`・`GraphBufferId`・`GraphStructuredBufferId`・`GraphAccelId` を使う。名前は借りるだけ (`std::string_view` と同じ) で、取り出す口は `Name()` だけ。
- 口: `PassBuilder` (`Read`・`Write`・`ReadWrite`・`SetAutoTarget`)、`PassResources` と `RenderResourceRegistry` (`Target`・`Texture`・`Buffer`・`StructuredBuffer`・`AccelerationStructure`・`Bind*`)、`RenderPipeline` (`Declare*`・`SetOutputs`・`AddRawPass` の申告関数)、`TransientResources::Find*`。目的 (`PassBuilder::Purpose::SHADER_READ` など) も目的ごとに型が違い、種別と向きに合わない組み合わせは `IsGraphAccessAllowed` が止める。
- 定数: ビュー共通は `resname::` (`Frame/Resources/ResourceNames.hpp`)、レイ追跡は `RayTracing/RayResourceNames.hpp`、GPU 遮蔽は `Frame/Culling/GpuHiZ.hpp`。番号付きの資源は `GraphResourceSeries<Tag>` (`At(i)`)、前フレームと組になる資源は `GraphHistoryId<Tag>` (`Current()`・`Previous()`)。
- グラフの内部 (宣言 `RenderGraphDeclaration`・計画・寿命・構成テキスト・指紋) は名前で照合するまま。型付きは口の層だけなので、計画の結果は変わらない。
- 名前で扱う外部 (Render Pass Viewer の撮影・構成テキスト・保存されたパスの上書きの `extraReads`) は `Name()` で名前を取り出す。Render Pass Viewer が選んだ名前から登録簿を引くときだけ、その場で ID を作って使い切る (`RenderPassCapture::CollectImages`)。
- AgentLint の `graph-resource-literal`: 呼び出しの場で文字列リテラルから ID を作る書き方を ERROR にする。定数は `constexpr` の宣言にだけ書く (テストは対象外)。

### 6.2.8 組み立て側の部品 (RenderPipeline・ViewPipeline の分割と IRenderContext の窓口、決定 2026-12-14)

`RenderPipeline` は «パスの並び» を持ち、部品を順に呼んで計画と実行をつなぐだけの型にした。部品は描画グラフの仕組みなので Frame 層 (`Frame/RenderGraph/`) に置く。

| 部品 | 持つもの | 置き場所 |
|---|---|---|
| `GraphResourceTable` | このフレームに申告した資源 (申告と実体の組) と最終出力。同じ表から、登録簿 (`BindTo`)・計画の鍵 (`MixInto`)・グラフの宣言 (`DeclareInto`) を導く | `Frame/RenderGraph/GraphResourceTable.hpp` |
| `PassSetupCollector` | 有効判定と申告 (Setup) の収集、計画の省略の記録 (位置ごとの Plan のバイト列)、パス単位の上書き (`SetOverrides`・`FindOverride`・`ApplyOverride`) | `Frame/RenderGraph/PassSetupCollector.hpp` |
| `GraphFingerprint` | 構成の鍵の FNV-1a 累積器 (旧 `RenderPipeline::GraphFingerprint`) | `Frame/RenderGraph/GraphFingerprint.hpp` |
| `GraphBarrierSubmitter` | 計画のバリアを今フレームの実体へ引き、`IRenderGraphCommands::SubmitGraphBarriers` へ渡す | `Frame/RenderGraph/GraphBarrierSubmitter.hpp` |
| `LambdaPass` | ラムダのパスを IRenderPass の契約へ載せるアダプター (テストの観測用だけ) | `Frame/Passes/LambdaPass.hpp` |

- `RenderPipeline` に残るのは、パスの並び・グラフと一時資源・計画のキャッシュ (有効パスの添字と鍵)・GPU 計測の世代と、遮蔽の準備 (`RenderPipelineOcclusion.cpp`: GPU 遮蔽の可否 `ResolveGpuOcclusion` と、実行順からの深度の出どころ `PrepareOcclusionForPlan`)。`Declare*`・`SetOutputs`・`SetPassOverrides` はビューを組む側の入口として残し、中身は部品へ渡す。
- `BuildViewPipeline` (`ViewPipeline.cpp`) は段取りだけを持つ。各段の中身は `ViewPipelineInternal.hpp` が並べるファイルにある: 組み立てのたびに戻す値と計画値 (水・SSR) は `ViewBuildPlanning.cpp`、グラフの外が実体を持つ資源の申告は `ViewResourceDeclarations.cpp`、中間資源の申告は `ViewTransients.cpp`、不透明・半透明・シーン HDR・提示の段は `ViewPassStages.cpp`、ポストプロセスの段は `ViewPostProcessPasses.cpp`。
- 組み立ての前に呼ぶ準備は別のヘッダーにした: カスタム効果の読み込みと段への振り分け (`PrepareCustomPostProcessing`、`ViewPipelineOptions`) は `CustomPostProcessPreparation.hpp`、ビューの GPU 計測 (`PrepareViewGpuProfiling`・`FinishViewPassCapture`) は `ViewGpuProfiling.hpp`。
- 「設定でこのパスが無効にされているか」は `RenderSettings::IsPassEnabled` (`RenderPassOverride::MatchesPass` で照合) の 1 つだけにした。ビューの組み立てにあった別の判定 (`HasDisabledPassOverride`) は消した。
- `IRenderContext` は描画パスが使う記録と束縛だけにした。パスが呼ばない入口は 2 つのインターフェースへ分け、`IRenderer` が束ねる (`ThreadedRendererCalls.hpp` の所属の列も同じ分け方):

| インターフェース | 入口 | 呼ぶ側 |
|---|---|---|
| `IRenderContext` | `Clear`・`Submit`・`Dispatch`・`TryDispatch`・`Begin/EndComputeBatch`・`SetRenderTarget`・`SetRenderTargetColors`・`CanSetRenderTargetColors`・`SetRenderTargetFace`・`SetViewport`・`ClearDepth`・`ClearDepthRegion` | 描画パス (`ViewCore::Commands`) |
| `IRenderGraphCommands` | `SubmitGraphBarriers`・`RenderDebugPreview` | `RenderPipeline` (バリア)・`RenderPassCapture` (撮影のプレビュー)。文脈の `graphCommands` |
| `IPipelinePrecompiler` | `PrecompileDraw`・`GetLatePipelineBuildCount` (と `DrawTargetBinding`) | `ThreadedRenderer` (先回り)・診断とテスト |

- 固定: `RendererInterfaceSplitTests` が表の所属と宣言の一致、`IRenderContext` が 2 つのインターフェースを継承しないことをコンパイル時に確かめる。部品の契約は `RenderGraphPartsTests` (資源の表・バリアの記録)、`RenderPipelineTests` (鍵・上書き)、`RenderPipelinePlanSkipTests` (計画の省略)。

### 6.3 Script・UI・Editor

Script の呼び出し、UI のレイアウト / ヒットテスト、Physics / NavMesh のデバッグ形状収集は Engine / Editor で済ませる。Graphics は値へ変換済みの入力を描く。

型付き IRenderPass とラムダによるパス登録は両方残す。拡張パスは資源アクセスと挿入点を宣言する。Engine アダプターが Scene を捕捉することは移行中に許すが、Graphics の公開型へ Scene を持ち込まない。コールバックは記録スレッドでフレーム内だけ実行し、Scene の構造を変更しない。

選択マスクへの UI 矩形の追記は Engine のホスト手順であり、Graphics の文脈 (`RenderViewInputs`) のフィールドにしない。Engine の SelectionMask パスが `render_view_detail::AppendUISelectionMaskIfEnabled` を直接呼ぶ。

managed Script 世代の退役前に Engine 所有の callback / subscription を解放する。C# の lifecycle は固定 managed bridge の契約を使い、Engine の共通 Script substrate は互換性を確認して変更する。

Render Pass Viewer は Graphics のレポート・資源一覧・Capture を読む。Graphics から Editor を呼ばない。ImGui の Win32 初期化はホスト側、同一 GPU デバイスとの橋渡しは任意の非公開バックエンドモジュールに残す。ImGui の型を Graphics の基本入力 API に露出しない。

## 7. ビルド・配布・終了順

- 最終ターゲットは `FBZZCore` / `FBZZGraphics` を SHARED とし、SDK の `FBZZ::Core` / `FBZZ::Graphics` として公開する。Engine がそれらへ依存する。
- Graphics 内部の RHI / パス / DX12 の翻訳単位は SHARED ターゲットへ直接登録し、自己登録 TU を捨てる STATIC アーカイブを挟まない。実体は Graphics DLL だけに取り込む。
- Graphics の include / link 許可先は自身、Math、Core、必要な PRIVATE の ThirdParty / Windows SDK のみ。Engine / Physics / Fluid の include パスを一律に渡さない。
- 既存 `fbzz_engine_module` をそのまま Graphics に使わず、依存を明示できるターゲット定義へ分ける。未所属ソースの検査・標準 PCH・Unity 除外も移行する。
- Core の Logger / Memory / Profiler は一度だけ実体化する。Engine の OBJECT 取り込みから外す段と DLL のリンクを同時に行い、台帳・singleton の二重化を防ぐ。
- DLL export / import 定義、SDK export set、ランタイム DLL コピー、GameHub テンプレート、テストのリンク先を同じ分離段で更新する。C++ ABI は同一 SDK・コンパイラー・CRT を前提とし、異なる版の DLL 混在をサポートしない。
- GraphicsContext、ビュー状態等の所有オブジェクトは生成元 DLL 内で破棄する API / deleter を用意する。GPU 実体の所有は unique_ptr を基本とする。
- 終了は Script / UI 等の利用停止 → ビューと拡張の破棄 → GPU 完了・退役 → ResourceManager → Renderer → Core の順。ImGui の GPU 資源も Renderer より先に破棄する。

Graphics の単独検証アプリは Engine をリンクせず、Math / Core / Graphics と DX12 の必要な配布物だけで作る。DLL が別でも Engine が推移依存に紛れ込んでいれば分離未完了とする。

## 8. 移行順と各段の完了条件

各段でビルド可能にする。配置だけの変更と描画結果が変わる変更は同じ段に入れない。作業開始時に既存変更を確認し、本設計と無関係な差分を巻き戻さない。

| 段 | 変更 | 完了条件 |
|---|---|---|
| A：基準の保存 | Forward / Deferred / Plus、代表ビューの Plan・画像・経路数を保存。材質振り分けの現状を確認 | 方式別に再実行でき、既存不具合と移行の退行を区別できる |
| B：構成の抽出 | RenderSystem から BuildForwardOpaque / BuildDeferredOpaque と共通段の登録を抽出 | 旧パス名・登録順・依存・画像を維持。Scene 依存はこの段では残ってよい |
| C：入力の抽出 | RenderScene / RenderView 導入。メッシュ・ライトから始め、影・地形・水・VFX・キャプチャまで移す | Graphics へ移す全パスが Scene / Component / Physics / Asset Model を参照しない。複数ビューで更新を重複しない |
| D：基盤と資源の切り離し | Core 独立化、Time 明示化、アセット解決・ShaderSourceProvider、拡張アダプター、寿命の整理 | Engine への逆依存なし。再ロード・Play 往復・ビュー破棄で寿命が破綻しない |
| E：Graphics の物理分離 | Projects/Graphics、SHARED / OBJECT 構成、include 移行、SDK・テンプレート・診断の配線 | Engine 非リンクの描画が成功。既存 Engine / Editor / ゲームの画像を維持 |
| F：段境界の是正 | 新 AfterOpaque / AfterTransparent 契約、透明経路の共有、画面空間の被覆・能力情報を導入 | 変わる画像を仕様と照合。互換挿入点の利用元を移行してから旧口を撤去 |

B で不要にパス名を変えない。C で描画条件やソート規則を変えない。最終の共有 Forward パス化・段の移動は F で行い、同等性を確認できる整理だけを先行させる。

Engine の新しい `src/Scene/Rendering` を作る段で CMake のモジュール登録へ追加する。単独検証用プログラムを恒久ツールにする場合は、既存のツール配置・索引承認規約に従って別途追加する。本書では新ツールを追加しない。

### 8.1 最初の実装範囲

`feature/graphics-library` で、ライブラリの物理移動に先立ち以下を実装した。

- `Frame/View/OpaqueRenderPlan`：設定と資源の可用性から、Forward / Forward + DepthNormalPrepass / Deferred の実効経路を一度だけ解決する。ライト供給方式は既存のまま独立して扱う。
- `RenderPasses/GeometryPipeline`：共通準備、Forward / Deferred の構成、空と遮蔽の共有登録、水面合成を担当する。実行は同じ RenderPipeline に委ねる。
- `RenderSystem`：資源を確保し、解決済み計画をパス文脈と登録側へ渡す。Scene からの入力抽出やポスト処理・拡張点はまだここに残る。
- `GeometryPipelineTests`：資源欠落時の縮退、画面空間効果の要求、Unlit、ライト供給との独立性、3 経路 × クラスタ有無の登録列、方式切り替え時の旧パス残存を検証する。

この段ではパスの Name / Setup / Execute と透明描画・SSR の位置を変えない。登録列は GPU を使わずに比較できるが、画像・実行 Plan・複数ビューの基準確認を代替しない。段 A の描画基準と B の実機比較が揃うまで、画像の同等性や Graphics 分離の完了とは扱わない。

2026-09-20 の検証記録:

- Development の変更 C++ コンパイル、`FBZZTestsEngineAuto` と `FBZZEditorLauncher` のビルドを実施。Editor ビルドには未変更の AssetBrowserPanel_Import / InspectorPanel_Asset の C4834 警告が 7 件ある。
- `GeometryPipelineTest` / `GeometryRouteTest` / `RenderPipeline` / `RenderGraph` / `RenderSettings` の関連テスト 72 件が合格。
- `FiberLifecycle` の最初の比較画像 (1548 × 871、frame 36) は、変更前後の PNG の SHA-256 がともに `51B0D08AC5865D568A5715CF2E96C4580D33CA55FE16FB5796D6A20CFBEC4050` で一致。
- 既存 Golden に対するシナリオは変更前後とも step 6 で失敗 (`meanDiff=0.030930296351484532`、`badPixelRatio=0.11692877295098746`)。基準画像は更新しておらず、シナリオ全体の合格とは扱わない。
- 全方式の実行 Plan、複数ビュー、シナリオ後続の画像は未確認。記録用の画像・レポートは Git 対象外の `Scratch/GraphicsLibrary/` に置く。

### 段 C の着手: 可視性判定の入力境界

`Frame/Visibility/RenderVisibility` は `RenderVisibilityQuery` と `RenderCullingItem` のみを読み、Scene / GameObject / Component を参照しない。入力はビュー姿勢・射影情報・非所有の視錐台参照と、ワールド境界球・解決済みの描画距離。距離 → 極小 → 視錐台の順に最初の除外理由を返す。

Engine 側の `GeometryPassHelpers` は従来どおり Transform・Animator から境界球を作り、レイヤー別の描画距離を解決する。各判定時点の RenderViewInputs からビューを抽出するため、派生ビューでメインカメラの情報を保持し続けない。返された理由から従来の統計を加算し、Forward / Deferred / 共有ヘルパーの呼び出し元へ結果を返す。

半径未確定なら描画する通常判定と、半径未確定でも距離制限だけを評価する補助パスの契約を分けて維持する。境界距離、投影方式、カメラ前方、視錐台との交差、除外理由の優先順を GPU 非依存で検証する。

この時点の変更は可視性判定の分離まで。メッシュ・材質・スキニング資源を持つ RenderScene 抽出は後述の継続工程で実装する。ライト入力の分離、Graphics ライブラリの生成も含めた段 C 完了とは扱わない。

検証: 変更 C++ 3 単位のコンパイルと `FBZZTestsEngineAuto` のビルドは警告なし。`RenderVisibilityTest` 8 件と段 B の関連テスト 72 件、計 80 件が合格。変更 C++ / ヘッダー 4 ファイルの AgentLint はエラー・警告なし。この段の GPU 画像比較は未実施。

### 段 C の継続: 材質能力の抽出

`RHI/Geometry/GeometryRoute.hpp` が `GeometryMaterialInput` と純粋な経路判定を持つ。入力はブレンド方式・GBuffer 相当シェーダー・拡張ローブの値だけで、描画方式も Scene / Asset 参照も保持しない。Engine 側の `ExtractGeometryMaterial` が共有材質とインスタンスの上書きを解決し、GUID・シェーダー名・材質パラメーターの解釈を Engine に閉じる。

既存の Forward / Deferred パスは Scene の互換 overload 経由でこの境界を使用する。材質のロードや GPU 同期を抽出処理へ移しておらず、スキニング結果を読む時点や描画順も変えない。未解決の材質は Forward、透明は最優先、空のシェーダーパスは既定 PBR という規則を維持する。

抽出結果は材質の編集・破棄から独立した値として保持でき、同一モデル内の各スロットを異なるビュー方式へ個別に振り分けられる。既存の互換 overload も残すが、下記のメッシュパスは RenderScene に保持した値を使用する。

### 段 C の継続: RenderScene のメッシュ・スキニング入力

`Renderer/RenderScene.hpp` に、オブジェクト配列・submesh 単位のメッシュ配列・解決済み材質・マスク要求を定義した。Scene / GameObject / Component / Model / Mesh / Material のポインターを保持しない。

- `RenderObject`: Entity の index / generation、レイヤー・LOD・影・選択フラグ、現在／前回の world、逆転置、境界球、現在／前回のスキニングパレット。
- `RenderMeshItem`: ローカル材質スロットと元 submesh 添字、VB / IB と要素数、モーフ適用後の VS 入力、当該フレームのコンピュート出力、材質能力・シェーダー・テクスチャ・定数バッファ。
- `RenderMaterial`: GBuffer の 96 バイトへ正規化した定数と描画状態。Surface 材質誤指定時の Forward 用フォールバックも抽出中に解決する。
- `RenderMaskGroup`: 有効な要求を階層展開したオブジェクト添字と payload。描画中に GameObject を解決し直さない。

Engine の `RenderSceneExtractor` は二段階で動く。`BuildSceneMeshInputs` が GPU 操作なしに候補・姿勢・資源ハンドルを収集し、`PrepareViewRenderInputs` が材質・テクスチャ・選択／マスク要求を解決して `shared_ptr<const RenderInputs>` として公開する。候補はカメラ・レイヤー・LOD で絞らず、非アクティブ階層と無効 Renderer を除く。公開した配列は、その RenderSystem 呼び出しのプローブとグラフ記録が終わるまで不変とする。

Forward、GBuffer、Deferred 内 Forward、Shadow、Velocity、Reflection Probe / Light Probe のメッシュ捕捉、選択輪郭・オブジェクトマスク・Decal 受信レイヤーのメッシュ描画を接続した。スキニング Dispatch と履歴更新は frameStamp により同一フレームで再実行しない。Editor が同じフレームで Scene と Game を描くときは、呼び出し元が所有する `RenderFrameGeometryCache` を渡し、同じ Scene・ResourceManager・資源世代・フレーム・スキニングパレットのメッシュ候補と姿勢を共有する。キャッシュはフレーム末尾で破棄し、描画コールバックで Scene を変更できる ScriptComponent がある場合は使わない。各ビューは候補を複製してから材質・テクスチャ品質・選択／マスク要求・環境・ライトを個別に解決し、カリング・影アトラス・描画パスもそれぞれ実行する。

プローブがグラフより前に動く既存構成に合わせ、スキニングと抽出をプローブより前へ移した。登録済み SkinningCompute パスは入力が既にあれば再実行しない。モーフ・旧モデル・古いフレームの変形済み出力は採用せず、VS スキニング入力へ戻す。前回行列の確定は Velocity から抽出へ移し、カメラ外でも有効な候補の履歴を進める。

GPU ハンドルは非所有のまま。記録中は元資源を差し替えず、GPU 完了前の退役は既存の ResourceManager の契約に従う。snapshotSerial は入力世代の識別子で、Entity の整数 ID だけを別入力へ持ち越さない。永続的な Graphics オブジェクト登録簿を導入したものではない。

このメッシュ抽出段ではライト・環境・機能固有入力を既存文脈に残した。続く §8.2 でそれらを抽出し、Graphics を物理分割した。

2026-09-21 の検証記録:

- 変更した C++ のコンパイルと Development の `FBZZTestsEngineAuto` / `FBZZEditorLauncher` ビルドを実施。Editor の全体再ビルドでは未変更ファイルの C4834 警告 7 件を確認した。
- 抽出テストは submesh の並び替え、モーフ入力、当該フレームの変形済み VB、親 Animator / 参照姿勢 / 単位パレット、複数ビューの前回行列、初回フレーム、材質スロットを検証する。
- 最終ビルドはエラー・警告なし。抽出テスト 9 件を含む関連テスト 111 件が合格 (`build/agent/test-20260921-003034-34932.log`)。変更 37 ファイルの AgentLint もエラー・警告なし。
- `FiberSkinning` は 24 ステップ、`FiberSkinningBindPose` は 18 ステップが合格。アニメーション・参照姿勢・選択輪郭の取得画像も確認した。これらは Golden 比較を含まない。
- `LightProbeGI` は 14 ステップが合格。メッシュ捕捉を含む GI 有効時の取得画像を確認した。このシナリオも Golden 比較を含まない。
- `FiberLifecycle` の frame 36 の PNG は移行前と SHA-256 が一致 (`51B0D08AC5865D568A5715CF2E96C4580D33CA55FE16FB5796D6A20CFBEC4050`)。既存 Golden に対する step 6 の失敗は以前と同じ値で残り、基準画像は更新していない。後続ステップは未検証。
- GPU シナリオは通常のデスクトップ実行で評価した。サンドボックス内では全黒のキャプチャになったため、その画像を合格根拠には使わない。画像とレポートは Git 対象外の `Scratch/RenderScene/` に保存する。

### 8.2 ライト・環境・エフェクト入力と物理分離

`Projects/Core` と `Projects/Graphics` を SHARED ライブラリとして追加した。Graphics の公開依存は Core / Math、DX12・ImGui・画像処理の依存は PRIVATE。Engine / Physics / Fluid の include と link を持たない。Engine の旧ヘッダーは互換 include / alias とし、実装を二重にリンクしない。SDK の export・ヘッダー・DLL 配布と Editor / Sandbox / ゲームビルドの DLL コピーも更新した。

| 入力 | Engine に残した処理 | Graphics へ移した処理 |
|---|---|---|
| Light / Environment | ライト走査、色温度、旧ライトとの対応、Cookie / 空 / 雲 / 水中環境の解決 | ライト定数・影・Cookie アトラス、空・雲・ライティングの描画 |
| Terrain / Water | CPU 地形パッチ、レイヤー・水面材質、波紋と飛沫、アセット解決 | 地形 LOD / カリング・影・選択、水面合成とノイズベイク |
| Particle / Trail / MeshTrail | コンポーネント更新、CPU 粒子・物理結合、生成要求、軌跡サンプルと材質解決 | GPU 粒子 Dispatch、描画ソート、リボン・歪み・自己影・Overdraw |
| Fiber | メッシュ / 地形由来の表面、接触と流れ、材質・マスクの解決 | shell / fin / blade の描画、影・選択・速度履歴 |
| Decal / Custom Post | 寿命・flipbook・パラメーターとテクスチャの解決 | 投影・受信レイヤー・HDR / LDR 合成 |
| Skinning / Probe | Model と骨パレットの準備、Probe の更新要求・保存先管理 | コンピュートスキニング、反射キューブ捕捉・畳み込み、Light Probe ベイク・膨張 |

`RenderScene` はライト・環境と各エフェクトの値配列・非所有 GPU ハンドルを保持する。Graphics の `RenderViewInputs` から Scene / Physics を除き、Engine の派生文脈とホストパスアダプターに UI / Script / Debug の接続を閉じた。各ビューの RT 確保と呼び出し順の組み立ては引き続き Engine の RenderSystem が行い、Graphics のパス・資源 API に渡す。

メッシュ候補は従来どおりビュー非依存で抽出する。一方、Particle の予算・距離 LOD・シミュレーションの可視性条件は描画互換性のため今回変更せず、Engine のビュー別抽出に残す。全ビューで同一 RenderScene を再利用する契約にはしていない。Trail / Decal の更新と GPU スキニングは同一フレームで重複させず、GPU 資源用の frameStamp は ResourceManager が持つ単調なカウンターとする。ゲーム時刻は文脈へ明示的に渡す。

シェーダー探索は `ShaderPathResolver` の注入で分離した。Engine は GUID / プロジェクト側の探索を提供し、単独利用時は渡されたファイルパスを使う。バイト列を供給する新しい ShaderSourceProvider API への全面改変は行っていない。DLL は同一ビルド設定・共有 CRT を前提とし、GPU オブジェクトは既存の仮想デストラクターを持つ unique_ptr で所有する。

Engine をリンクしない `FBZZTestsGraphicsStandalone` を追加した。Engine / Physics / Fluid DLL の未ロード、Forward / Deferred パス構成、入力値の独立性、DX12 で赤い三角形を描いて CPU へ読み戻す処理を検証する。この検証で発見した、Shaders 祖先を持たない絶対パスの探索停止不良も修正した。テスト用シェーダーのコンパイル出力は build 配下に置く。

2026-09-21 の検証記録:

- Graphics 単独テスト 3 件が合格 (`build/agent/test-20260921-020253-23724.log`)。
- Core / Graphics のソースと公開ヘッダーに Engine / Physics / Fluid の include・link がないことを確認した。
- Core / Graphics / Engine / Editor と SDK をビルド済み。関連する 369 テストが合格した (`build/agent/test-20260921-021631-49356.log`)。
- GPU シナリオは FiberSkinning (24 step)、FiberSkinningBindPose (18)、LightProbeGI (14)、WaterWireframe (10)、FiberStage4 (29) が合格。粒子は検証中のみ背景球を無効化し、GPU / CPU の実画像と shader diagnostics のエラー 0 を確認した。資産は変更していない。
- FiberLifecycle は初回検証で既存 Golden との差により step 6 が不合格だった。actual 画像 SHA256 は分割前と一致した (`51B0D08AC5865D568A5715CF2E96C4580D33CA55FE16FB5796D6A20CFBEC4050`)。後続の修正で材質・シェーダー更新前の Golden を見直し、同じ解像度・許容値で 93 手順と全 10 枚の完全一致を確認した。詳細は `fiber-rendering.md` の「Lifecycle 基準画像の更新」。
- AgentLint は移動前からの MakeUnique 内 nothrow new 2 件と定数バッファ転送の cast 1 件を検出する。移動に伴う検出であり、アロケーターの失敗時契約は変更していない。

### 8.3 描画構成と資源寿命の移管

`RenderSystem` の関数内 static とビュー登録簿を `Graphics/Features/Pipeline/Resources/RenderResources` へ移した。`RenderResources` は Manager が所有する持ち主 (`IGpuResourceOwner`) で、`resources.Lifetime().AcquireOwnedSystem<RenderResources>()` で引く。Reset と終了では `ReleaseResources` が GPU プールの破棄より先に全ビューの資源を返す。共有シェーダー・PSO・定数・LUT は Manager ごとに初回だけ確保し、初回初期化とリセット用再生成の重複をなくした。空の球メッシュもこの所有域で生成し、別 Manager の PrimitiveMesh キャッシュを参照しない。

ビューの中間 RT・TAA・露出・霧・Plan キャッシュは個別に保持する。リサイズでは解像度依存資源を返して TAA の有効性を落とし、露出と解像度非依存の状態は維持する。`RenderResources::ReleaseView(key)` はビュー全体を解放し、外部出力 RT の Release もその出力を使用するビューの解放へ接続する (登録簿がレンダーターゲットを返す直前に、全持ち主へ `IGpuResourceOwner::OnRenderTargetReleased` を通知する)。バックバッファを使うホストはビュー終了時に明示解放でき、Manager 終了時は残りも破棄される。

`ViewPipeline` が資源宣言・Geometry 構成・HDR/ポスト処理・アップスケールの登録順を所有する。`ViewPreparation` がカスケードのフィッティングと AdvancedGraphics 定数を生成する。Engine は Scene 走査、アセット解決、Probe の更新要求、Script・UI・選択・デバッグのホスト拡張を担当する。拡張の登録コールバックは同期実行し保持しない。実行パスに渡したホスト参照は同フレーム末尾で破棄してから、Plan/RT キャッシュだけをビューへ戻す。

方向光のカスケードはビューごとに従来の解像度とテクセルスナップを維持する。受光点の担当カスケードはカメラ前方距離と各分割の遠端で決め、分割境界では隣のタイルをクロスフェードする。担当タイルの投影範囲外だけ遠方タイルを順に試す。Scene と Game の視点で影アトラスを共有しない。

本段は従来のパス名・順序・挿入点を維持する。段 F の AfterOpaque 等の意味変更は含めない。

2026-09-21 の検証記録:

- `RenderSystem.cpp` は 2,823 行から 1,147 行へ縮小。Graphics には Engine / Physics / Fluid の include を追加していない。
- 変更 C++ 6 単位のコンパイルはエラー・警告なし。Graphics 単独テスト、Engine 自動テスト、Editor の最終ビルドは成功した。未変更の RagdollRigTests / ImNodes / Editor に既存警告 9 件がある (`build/agent/build-20260921-134203-26552.log`)。
- 関連テスト 88 件が合格 (`build/agent/test-20260921-135238-18680.log`)。Graphics 単独テストで複数ビューの独立性、リサイズ時の履歴保持、明示解放、出力 RT 解放、Manager の分離と Reset、ホスト拡張の登録順を検証した。
- `FiberLifecycle` は変更前後とも全 93 手順に合格し、10 枚すべて既存 Golden と完全一致した。変更前後の PNG の SHA-256 も全 10 枚一致し、Golden は更新していない。
- `WaterWireframe` 全 10 手順、`LightProbeGI` 全 14 手順に合格し、水面・GI の取得画像も確認した。これら 2 シナリオは Golden 比較を含まない。
- GPU シナリオは通常のデスクトップ環境で実行した。サンドボックス内の全黒キャプチャは評価に使わず、画像とレポートは Git 対象外の `Scratch/RenderOwnership/` に保存した。

### 8.4 互換口の撤去と置き場所の修正 (境界リファクタ フェーズ 1)

配置と名前だけの変更で、描画結果・パス名・登録順・保存形式は変えない。

- 撤去: `Graphics/Scene/RenderScene.hpp`、`RenderInputsFwd.hpp` の `RenderScene` 別名、`Engine/Rendering/Extraction/RenderSceneExtractor.hpp` の inline 別名を削除した。呼び出し元はテストとベンチだけで、`ExtractRenderScene` は `PrepareViewRenderInputs`、`ExtractRenderSceneGeometry` は `BuildSceneMeshInputs`、`NotifyMeshRendererChanged` は `InvalidateCachedMeshInputs`、型名は `RenderInputs` へ置き換えた。プロファイラーのマーカー名 (`RenderSystem::ExtractRenderScene`、`RenderSceneExtractor::*`) は過去の計測記録との対応を保つため変えていない。
- 移動 (Graphics): `Scene/RenderInstanceInput.hpp` と `Scene/RenderProbeInput.hpp` は `RenderData/` (現在の `Frame/RenderData/`、`RenderInstanceInput.hpp` は `RHI/Geometry/`) へ、`Scene/ReflectionProbeResources.hpp` は GPU 資源の保持なので `Pipeline/Resources/` (現在の `Features/Pipeline/Resources/`) へ移した。空になった `Graphics/Scene/` は削除した。`RenderProbeInput.hpp` は値入力に加えて `RenderViewInputs&` を受ける捕捉・ベイク関数も宣言している。値と関数の分離は `RenderViewInputs` を分ける段で行う。この分離はフェーズ 3 で行った (8.6)。
- 移動 (Engine/src/Rendering): `Passes/Geometry/` にあった `FiberContacts` / `FiberSurfaceSources` / `FiberAppearanceResources` / `FiberPlacementResources` / `FlowFieldGpu` を `Extraction/Effects/` へ、`TerrainPatchIndices` / `TerrainSurfacePatch` を `Extraction/Terrain/` へ移した。中身は変えていない。ヘッダー内のロジックを .cpp へ分ける作業は、コンパイルで確かめられる段へ回した。
- SDK: 旧ヘッダー互換から `Graphics/Renderer/RenderScene.hpp` の転送を外し、`Graphics/Effects/` の `RenderInstanceInput.hpp` と `RenderProbeInput.hpp` の転送先を `Graphics/RenderData/` へ変えた。SDK 検証 (`ValidateFBZZSDK.cmake`、`TestSharedSDKTemplates.cmake`) と GameHub の SDK 照合 (`SdkFreshness.mjs`、`configStore.ts`) の必須ヘッダーも同じ組へ更新した。ネイティブ利用側の include パスが変わるため、同じ SDK の全利用側を再ビルドする。公開 C# SDK と managed POD ABI は変えていない。
- 許可表: `EngineModuleBoundaries.cmake` の RenderingContracts から `RenderSceneExtractor.hpp` を外した。依存先の分類は変わらない。
- 検証: 変更・移動した C++ 69 ファイルの AgentLint はエラー 0・警告 0。ビルド、clang-tidy、関連テスト、Playtest、CPU 時間は未実施。この記録を合格の根拠にしない。

### 8.5 診断表示の置き場所 (境界リファクタ フェーズ 2)

描画結果・パス名・登録順・保存形式は変えない。置き場所は «Graphics のコードがその値を読むか» だけで決めた。

- 移動: Engine の Debug パスと UIPass だけが読む 28 項目 (`showColliders` から `showUIRects` まで、`navMeshDrawMode`、`navMeshDrawDistance`、`skeletonSelectedOnly`) と `NavMeshDrawMode` を、`RenderSettings` から `Engine/Rendering/DebugViewSettings.hpp` の `scene::DebugViewSettings` へ移した。値だけの型で (`static_assert` でコピー可能を固定)、既定値は従来と同じ (`showNavMesh` と `skeletonSelectedOnly` が true、`navMeshDrawDistance` が 120 m)。
- 残した: Graphics が読む `viewMode`、`showSelectionOutline`、`outlineWidth` / `outlineColor`、`particleOverdraw*`、`shadow.debugVisualizeCascades`、`clustered.debugHeatmap` / `forceAllLights`、`selectedObjects` は `RenderSettings` に置く。`StripDebugVisualization` と `CopyDebugVisualizationFrom` はこれらだけを扱う。
- 受け渡し: `RenderSystem` の任意入力 (UI・物理・カリング・取得・共有ジオメトリ・水面 LOD・診断表示) を `RenderSystemOptions` にまとめた。位置引数が 14 個に増え、使わない入力に `nullptr` を並べる呼び出しになっていたため。呼び出し側は `{ .ui = &ui, .debugView = &view }` のように必要な物だけを宣言順で渡す。`debugView` は `scene::RenderViewInputs::debugView` へ値で複製する。null は既定値で、従来の既定 `RenderSettings` と同じ絵になる。Debug パスは `ctx.debugView` を読む。Graphics の `RenderViewInputs` は変えていない。この構造体は Engine 側の入口で、Graphics のビュー単位の入口の形はフェーズ 6 で決める。
- 切る側: `DebugViewSettings::StripForGameView()` は従来の Strip と同じで、`showUIRects` と描き方のモードを残す。切った複製は `ForGameView()` で作る。Game View、ウォームアップ、Sequence Movie、描画性能テストは切った値を明示して渡す。
- 保存: `ProjectSettings::debugView` を新設した。TOML は `[render]` の `showColliders` / `showUIRects` / `showDecalBounds` を同じ鍵のまま読み書きする。パイプラインアセットの解決は従来どおり診断表示に触れない。Editor は Play 開始時に診断表示を `m_playDebugView` へ控え、Game View はそこから作る (従来の `m_playRenderSettings` と同じ寿命)。
- 許可表: `DebugViewSettings.hpp` は ProjectSettings から読まれるため、`EngineModuleBoundaries.cmake` で RenderingContracts に分類した。
- 線の描画: Debug パスは線と三角形を Graphics の `DebugDraw` (インスタンス) へ渡す。実体はビュー 1 つにつき 1 つで、フレームをまたいで残る `RenderViewResources::debugDraw` が持ち (バッチの容量を保つ)、`RenderViewInputs::debugDraw` (`RenderDebugDrawState`、借用のポインター) は RenderSystem がビューごとにそれを指す。パスは自分の Execute の中で `ctx.debugDraw->BeginFrame` から `Flush` までを完結させ、Capture (スクリプトのギズモ) も同じ実体の `BeginCapture` / `EndCapture` を使う。バッチ・記録先・深度テストの状態はこの実体のメンバーで、static は無い。シェーダー・パイプライン・頂点バッファのプールは従来どおり ResourceManager ごとの持ち主 (`DebugDrawGpu`) が持ち、`DebugDraw` は借りるだけ。スクリプトの `GizmoProxy` は `DebugDraw*` を借りて描画パスの区間でだけ使う。
- 検証: 変更した C++ の AgentLint のみ実施。ビルド、clang-tidy、関連テスト、Playtest、CPU 時間は未実施。この記録を合格の根拠にしない。

### 8.6 パス文脈とパス資源の分割 (境界リファクタ フェーズ 3)

描画結果・パス名・登録順・保存形式は変えない。メンバーの名前と型は変えず、型を機能別に分けて置き場所を整理した。

- 分け方: `RenderViewInputs` を名指すコード約 1,070 箇所と、`handles` を使う 142 ファイルの `ctx.xxx` / `handles.xxx` を書き換えずに済むよう、機能別の型を基底型として束ねる形にした。ネストしたメンバーへ変えると全パスとテストの書き換えになり、コンパイルで確かめられない状態では差分が大きすぎるため。パスが自分の機能の型だけを受け取る絞り込みは、この分割で可能になり、`RenderPassWith` の Plan / Inputs (6.2.5) で行った。
- 旧 `RenderPassHandles` (`Frame/Resources/RenderPassHandles.hpp`、段 4 で削除済み): `RenderConstants.hpp` から出し、`Frame/Resources/PassHandles/` の 9 型へ分けた。`CommonPassHandles` (フレーム・オブジェクト・ライトの定数と既定 PSO。段 4 で `CommonRenderResources` の持ち主へ移して削除)。`ScreenSpacePassHandles` (SSAO・GTAO・接触影・SSR・レイ反射)、`PostProcessPassHandles` (Bloom・合成・FXAA・拡縮・露出・TAA・モーションブラー・レンズフレア)、`AtmospherePassHandles` (空・体積雲・霧) の 3 型 (計 75 本) は削除した。シェーダー・PSO・定数バッファは `PostProcessResources`・`SkyResources`・`VolumetricCloudResources`・`FroxelFogResources`・`VelocityResources` が持ち、ビューごとの結果テクスチャ・履歴・露出バッファは `RenderViewResources` (TAA の履歴は `taa`) が持つ。パスはこれらを `ReadPart` または `RenderPassWith` の Inputs で読む。分割時にあった `ShadowPassHandles` (影と光源 Cookie の 9 本) と `LightingPassHandles` (GBuffer・クラスタ・IBL・ライトプローブ・反射プローブ捕捉の 27 本) は、持ち主 (`ShadowResources`・`DeferredResources`・`ClusterLightResources`・`SkyResources`・`ProbeCaptureResources`) へ戻した。ビューごとの IBL・ライトプローブは `RenderEnvironmentState`、点光源バッファと GBuffer 材質定数は `RenderViewResources` が持つ。同じく分割時にあった `SkinningPassHandles`・`SelectionPassHandles`・`VfxPassHandles` は、粒子・トレイル・デカール・スキニング・選択輪郭の資源を各持ち主から `ReadPart` で読む形へ移したため削除した。粒子の屈折元・重なり計数・反応マスクの描画先は `RenderViewResources` が持つ。水のビューごとの値 (媒質の表・物体の一覧・無効にした持ち主の鍵) は `RenderViewResources::waterMedium` (`Frame/Resources/WaterMediumViewData.hpp`) が持つ。パスは `ReadPart<RenderViewResources>(ctx)` / `WritePart<RenderViewResources>(ctx)` で取り出し、`RenderPassWith` のパスは `const RenderViewResources&` を Inputs に書く。昔 `WaterPassHandles` が持っていた描画先のポインター 5 本は、`RenderViewResources` が持つ `SizedRenderTarget` を直接読むので無くした。宣言とコメントの 316 行は分割前後で過不足なく一致する (空行の整理と、機能をまたいで対応が崩れる doxygen のグループ記号 22 行の削除を除く。`@name` の見出しは `@note` に読み替えた)。定数バッファの構造体は `Pipeline/Resources/Constants/` の機能別ヘッダー (カメラ・ライト・影・後処理・粒子・地形・水など 15 本) へ分け、集約ヘッダーだった `RenderConstants.hpp` は削除した。参照側は必要な `Constants/*.hpp` を直接 include する。C++ の `sizeof` / `offsetof` と HLSL の cbuffer の配置は `Projects/Tests/Graphics/Auto/Pipeline/ConstantBufferLayoutTests.cpp` が照合する。
- `RenderViewInputs` (`Frame/Passes/RenderViewInputs.hpp`): `Frame/Passes/Context/` の基底型へ分けた。`RenderPassInputs` (照明・不変シーン入力・スキニング要求・フレーム時刻)、`RenderPassBinding` (GraphicsContext・RenderView・ビューの資源ハンドルへの参照)、`RenderPassResourceAccess` (登録簿と申告済みアクセス)、`RenderViewLayout` / `RenderCullingState` / `RenderOcclusionState` (`RenderViewState.hpp`)、`RenderScreenSpaceState` / `RenderWaterState` / `RenderSkinningState` / `RenderParticleState` (`RenderFeatureState.hpp`)、`RenderShadowState`、`RenderEnvironmentState`、`RenderFrameStats`。Scene・physics::World・Component・Asset Model は従来どおり Graphics 側に無く、Engine の `scene::RenderViewInputs` が派生型として持つ。
- 初期化の形: 集成体初期化は基底型の順に変わり、`RenderViewInputs{ {}, { renderer, resources, camera, settings, outputRT, cullingMask, handles } }` と書く (先頭の `{}` は `RenderPassInputs`)。照明を引き継ぐ 2 箇所 (反射プローブの捕捉とインスタンス描画の捕捉) は `{ {lighting}, { … } }`。テスト・ベンチの 134 箇所と、Engine の派生型のコンストラクターを同じ形へ直した。新しい設定は参照メンバーを持つ `RenderPassBinding` へ足さず、機能別の基底型へ足す。
- 消した記述: 分割時に、既に存在しないフィールド (カスケード影・Spot / Point 影・Cookie・レガシー b3 経路・UI 設定) の説明だけが残っていた注記と、空の `@{` `@}` を落とした。宣言は消していない。
- include (分割時の記録): `RenderPassHandles` を名前で使うが `RenderViewInputs.hpp` を読まない 27 ファイルへ `RenderPassHandles.hpp` の include を足した。新しいヘッダー同士に include の循環が無いことは、依存を辿る簡易検査で確かめた。
- プローブ入力: `RenderProbeInput.hpp` (`RenderData/`) は値入力と結果の型だけにした。`CaptureReflectionProbe`・`CaptureSurfaceView`・`BakeLightProbe`・`DilateLightProbeVolume` は `Features/Geometry/Lighting/RenderProbeCapture.hpp` へ移し、呼び出し元 5 ファイル (Engine 2、Graphics 2、テスト 1) の include を足した。旧 SDK パスの転送ヘッダー `Graphics/Effects/RenderProbeInput.hpp` は値入力だけを指す。C++ SDK でこれらの関数を呼んでいる場合は新しいヘッダーを読む必要がある。
- 許可表: `EngineModuleBoundaries.cmake` は変えていない。新しいヘッダーはすべて Graphics 配下で同じ分類であり、Engine から読むのは従来どおり Graphics のヘッダーだけ。SDK の旧パス転送表 (`LegacyNativeHeaders.cmake`) は旧名の転送だけなので、新しいヘッダーは足していない。
- Engine のパス (`Engine/Rendering/Passes/`): Engine の入力 `scene::RenderViewInputs` は、Graphics の `renderer::RenderViewInputs` と `SceneViewState` (`scene`・`physicsWorld`・`uiOptions`・`frameCount`・`debugView` の 5 つを 1 つにした部品型。保存先そのもので、参照の束は別に作らない) を継承する。メンバー名は変えていないので `ctx.scene` のように読める。Engine のパスは `scene::RenderPassWith<Self>` (`Engine/Rendering/Passes/RenderPassWith.hpp`) で Graphics と同じ Plan / Inputs の書き方になる。実装は Graphics の `renderer::pass_with_detail` (`SetupPass`・`IsPassEnabled`・`ExecutePass`・`WritePassPlanSnapshot`) を入力の型だけ替えて呼ぶ共有で、書き写していない。Graphics は Engine を知らない向きのまま: 入力の基底型は `static_cast` で取り出す (PassPartSource の (a)) ので、派生入力が足した基底 `SceneViewState` も同じ経路で部品になる。`scene::IRenderPass` は `renderer::IRenderPass` を継承し、描画グラフから呼ばれたときに、`scene::RenderPipeline::AddPass` が登録時に結び付けた `scene::RenderViewInputs` へ差し替える。Plan のバイト列 (`WritePlanSnapshot`) も結び付けた入力から作る。`frameCount` は毎フレーム変わるので `SceneViewState` を Plan に置くと計画は省けない。Plan を持たないパスは `IsEnabled(const Inputs&)` で有効判定を書ける (Graphics の `RenderPassWith` も同じ)。デバッグ線のパス 21 と `UIPass` が移行済み。線を描くパスの Inputs は `DebugLineInputs` (`ViewCore`・`SceneViewState`・`RenderDebugDrawState`・`SelectionSettings`) を共有する。選択の判定は `SelectionSettings::IsSelected` へ移し、`RenderSettings::IsSelected` は無くした。
- 検証: 変更・追加した C++ 71 ファイルの AgentLint はエラー 0・警告 0。ビルド、clang-tidy、関連テスト、Playtest、CPU 時間は未実施で、集成体初期化の入れ子とヘッダーの自己完結はコンパイラーで確かめていない。この記録を合格の根拠にしない。

### 8.7 旧 GameObject 単位のカリング入口の撤去 (境界リファクタ フェーズ 4)

描画結果・パス名・登録順・保存形式・C# SDK は変えない。Engine の `Rendering/Passes/Geometry/` から、呼び出し元の無い GameObject 単位の判定を削除した。

- 削除: `IsMeshVisible`・`IsSkinnedVisible`・`IsWithinCullDistance`、無名名前空間の `ResolveCullDistance`・`ExtractCullingView`・`TestBoundsVisible`、`EstimateScreenPixels`、`IsSurfaceMaterial`。いずれも `Projects`・`SDK`・`Tools`・`CMake`・`Docs` の全文検索で、定義・宣言・コメント以外の参照が 0 だった。この 8 つはテストからの参照も無い。ヘッダーは Engine 内部 (`src/`) で、公開ヘッダーと SDK のヘッダーには出ていない
- 判定の現在の持ち主: GameObject を走査して値入力を作るのは Engine の `Rendering/Extraction/`、距離・極小・錐台の判定は Graphics の `RenderVisibility` と各パス。`ctx.cull*` 系のメンバーと `stats.frustumCulled` / `stats.distanceCulled` / `stats.smallObjectCulled` は Extraction・Graphics のパス・診断表示が今も読み書きするため、型も名前も変えていない
- `screenPixels` の求め方: 材質同期へ渡す画面上の直径は `Extraction/RenderSceneMaterials.cpp` の `EstimateRenderTexturePixels` が求める。削除した `EstimateScreenPixels` は `GameObject` と `Mesh` から別に求める版で、呼び出し元が無かった。引数コメントの参照先は `SyncMaterialSlotPrepared` 側へ移した
- 抽出が使う関数の置き場 (`Engine/src/Rendering/Extraction/`):
  - 境界球 (`ComputeWorldBounds` 系・`ComputeSkinnedWorldBounds`・`ComputeLeafWindBoundsPadding`・`IsReliableOccluder`): `RenderObjectBounds`
  - GameObject への問い合わせ (`ShouldRenderGameObject`・`FindAnimator`・`FindAnimatorOwner`): `RenderObjectQueries`
  - 材質スロットの同期 (`SyncMaterialSlotPrepared`): `MaterialSlotSync`
  - 天候の選択 (`FindActiveWeather`): `Environment/ActiveWeather`
  - スキニングの入口 (`ExecuteSkinningComputePass` ほか): `Skinning/SceneSkinning`
  - テクスチャが sRGB かどうかは、`.meta` の共有キャッシュを持つ `asset::IsTextureSrgb` (`Engine/Asset/Texture/TextureAsset.hpp`) が答える
- `Rendering/Passes/Geometry/SceneGeometryPasses.hpp` は、反射プローブ・鏡面・ライトプローブの撮影の入口だけを宣言する
- テストだけが使っていたコードの削除: `SyncMaterial`・`SyncMaterialSlot`・`scene::GetOrCreateMaterialPSO` は本番コードの呼び出し元が無く、`ShaderReloadTests`・`AssetStreamingIntegrationTests`・`ReflectionProbeCaptureTests` だけが使っていたため削除した。2 つの材質同期は `SyncMaterialSlotImpl` を呼ぶだけの薄い入口で、テストは本番の経路と同じ `SyncMaterialSlotPrepared(component, slot, resources, preferSkinnedFallback, screenPixels, nullptr)` を直接呼ぶ (31 箇所はスロット 0、9 箇所はスロット指定)。PSO のテストは `renderer::GetOrCreateMaterialPSO` へスロットの値を渡す形にした。同期の中身は変えていない。`slotIndex` と `screenPixels` の説明は `SyncMaterialSlotPrepared` の宣言へ移し、使われなくなった `MaterialSlot` の前方宣言を外した。名前だけをコメントで挙げていた 8 箇所も `SyncMaterialSlotPrepared` に直した
- 文書: `Docs/design/view-culling.md` §1 に、旧経路の記述であることを示す注記を足した (§2 以降の計測結果と見送りの判断は記録として残す)
- 許可表・境界文書: Graphics と Engine の依存は変えていないため `EngineModuleBoundaries.cmake` と `engine-module-boundaries.md` は変更なし
- 検証: 変更した C++ 12 ファイル (テスト 3 を含む) の AgentLint はエラー 0・警告 0。ビルド、clang-tidy、関連テスト、Playtest、CPU 時間は未実施で、削除した関数への参照が残っていないことと、`MaterialSlot` を使う 17 ファイルが宣言に届くことは、全文検索と include の追跡でだけ確かめた

### 8.8 スキニング要求の準備の置き場所 (境界リファクタ フェーズ G5)

描画結果・実行順・キャッシュ・性能特性は変えない。GPU の実行は Graphics に残し、Engine 側の準備コードだけを置き換える。

- 移動: Engine の `Rendering/Passes/Geometry/` にあったスキニング準備 (`SceneSkinningComputePass.cpp`、`SkinningComputeCache`、`SkinningSignatureScratch`、`BoneBakeSkinning`) を `Rendering/Extraction/Skinning/` へ移した。Graphics へ入力を作る処理なので、置き場所は Extraction とする。`SceneSkinningComputePass.cpp` は入口の役割に合わせて `SkinningRequestPreparation.cpp` へ改名した。
- 分割: 約 1300 行の 1 ファイルを、候補の収集 (`SkinningRendererCollection.cpp`)、内容シグネチャの比較 (`SkinningSignature.cpp`)、バッチ結果の照合と公開 (`SkinningBatchPublication.cpp`)、要求と出力バッファの構築 (`SkinningRequestBuilding.cpp`)、入口 (`SkinningRequestPreparation.cpp`) に分けた。共有する型と宣言は `SkinningPreparationInternal.hpp` に置き、`skinning_preparation_detail` 名前空間でこの翻訳単位群の外へ公開しない。
- 入力: 準備は `SkinningPreparationInputs` (Scene・IRenderer・ResourceManager・パス資源・出力ベクター・計測先) を受け取る。公開入口 `ExecuteSkinningComputePass(RenderViewInputs&, RenderPassOutputs&, IRenderer&)` は、文脈から `SkinningPreparationInputs` を組んで呼ぶ (受領票などの結果は `RenderPassOutputs` へ書く)。Graphics の実行入口など、引数に `RenderViewInputs` を要求する既存 API の呼び出しだけは、`SkinningPreparationInputs::legacyContext` を通して文脈全体を渡す。
- 境界: スキニング要求の準備は Engine の Extraction が持ち、明示した入力だけを読む。要求の GPU 記録と実行は Graphics の `ExecuteSkinningRequests` と `SkinningComputePass` が担う。

### 8.9 入力の絞り込みの仕上げ (段 7)

描画結果・パス名・登録順・保存形式・C# の ABI は変えない。

- 残りのパスの移行: `SSRPass`・`SSRResolvePass` (Plan あり)、`VolumetricLightPass`・`CompositePass`・`TaaPass` (Plan なし。申告が登録簿・シーン・コンストラクター引数を読むため) を `RenderPassWith` へ移した。`ExecuteSSRPass`・`ExecuteVolumetricLightPass`・`ExecuteCompositePass`・`ExecuteTAAPass` は消した。SSR の「計算と合成を 1 つの記録にまとめるか」の判定は `ResolveSsrQueueComposite` (`BuildViewPipeline`) に 1 つだけ置き、`RenderScreenSpaceState::ssrQueueComposite` へ書く。`TaaPass` が借りていた `m_view` は、Inputs の `RenderViewResources&` に置き換えた。
- 二重の判定の一本化: 「パスが有効か」(`RenderGraphSettings::IsPassEnabled`)、「体積ライトが有効か」(`IsVolumetricLightActive`)、「GBuffer を使うか」(`RenderPlanSettings::UsesGBuffer`) は節の側に 1 つだけ置き、`RenderSettings` のメンバー関数は転送だけにした。
- 抜け道の閉鎖: `RenderPassBinding::settings` (設定の全体) は `ViewCore` が見せない。パスと補助関数は設定の節を型で受け取る (`ReadPart<T>(ctx)` か Plan / Inputs)。`ViewVisibility` の構築も同じ取り出し口を通る。設定の全体を読むのは、ビューを組む側 (`ViewPipeline`・`ViewPreparation`・`RenderSystem`・拡張のフック・RayTracing のパイプライン) だけ。
- `RenderViewLayout` の整理: 機能に属するメンバーを機能別の状態へ移した。`gbufferDepthReady`・`screenAoTexture`・`screenContactShadowTexture` は `RenderScreenSpaceState`、`selectionOutlineEnabled`・`objectMaskEnabled` は新しい `RenderSelectionState` (`RenderViewInputs` の基底型)。前方描画の束縛 (`BindForwardShadingResources`) が AO を読めるよう、`GeometryDrawParts` と `GeometryPassInputs` に `screenSpace` を足した。`RenderViewLayout` には、解像度・チェーンの出力先・ジッター・`isDeferred`・`dedicatedViewActive` が残る (複数の機能が読む、ビュー全体の配置)。視錐台 (旧 `cameraFrustum`) は判定ビュー `RenderCullingState::cullingView` へ移した (6.2.6)。
- 残した `IRenderPass` の直接継承: `LambdaPass`、Engine の `scene::IRenderPass`。補助ビューの `AuxiliaryViewPass` は 2026-12-12 に `RenderPassWith` へ移した (Plan なし。申告がコンストラクター引数の描画先の名前を読むため)。撮影の補助関数 (`RenderSceneFace`・`DrawCaptureSky`・`CollectCaptureCandidates`・`PrepareProbeCaptureShadowConstants`) は `GeometryDrawParts`・`ViewCore`・`ShadowSettings` を受け、配置物の撮影 (`ExecuteInstanceCapture`) は入れ子のビュー `ViewCore::Capture` を使う。
- AgentLint: `Projects/DevTools/AgentLint/graphicsPassInputs.mjs` に 4 つの規則を足した (6.2.5)。テストは `Projects/Tests/DevTools/AgentLintGraphicsPassInputsTests.mjs`。

### 8.10 Engine から呼ばれる入口とカスタム効果の部品化 (2026-12-12)

描画結果・パス名・登録順・申告の中身・C# の契約 (`Render.SetCustomPostProcessParameter`) は変えない。

- Engine から呼ばれる入口: 空の撮影 (`ExecuteSkyCapturePass`・`ExecuteSkyLightBakePass`) は `ViewCore` と `RenderEnvironmentState`、反射プローブ (`CaptureReflectionProbe`・`ReflectionProbeResources::Update`・`CaptureSurfaceView`) とライトプローブのベイク (`BakeLightProbe`) は `GeometryDrawParts` と `ShadowSettings`、膨張 (`DilateLightProbeVolume`)・スキニングの実行 (`ExecuteSkinningRequests`)・骨の再生 (`ReplayBakedBones`) は `ViewCore` だけを受ける。面撮影の b8 (`PrepareSurfaceCaptureShading`) は `RenderEnvironmentState&`、水の媒質 (`PrepareWaterMediumResources`) は `RenderWaterState&` を書く先として受ける。宣言は `Features/Geometry/Lighting/RenderProbeCapture.hpp` (旧 `Frame/Capture/`。Features の束を引数に取るため層を合わせた)。
- 束の作り方の一本化: `GeometryDrawParts` の「入力全体から作る」コンストラクターと「撮影の窓口から作る」コンストラクターを、部品を読む窓口 (`PartWindow`: `PartReader`・`CaptureView`) から作る 1 つにまとめた。`ShadowViewParts` の入力全体のコンストラクター (使われていなかった) は消した。
- カスタム効果: `ExecuteCustomHdrPass`・`ExecuteCustomPostProcessPass` を消し、`CustomHdrPass`・`CustomPostProcessPass` (`src/Features/PostProcess/PostProcessGraphPasses.hpp`) にした。Inputs は `ViewCore`・`RenderSelectionState`・`PostProcessSettings`・`CommonRenderResources`・`PostProcessResources`。Plan は持たない: 申告がパス自身の引数 (効果の添字・読む・書く論理名) と、vector を持つ `PostProcessSettings` (Plan に置けない) を読み、同じ名前のパスでも効果の有効・無効で書き先が変わりうるため。計画を省かないので、誤った省略は起きない。申告の中身 (読む・書く資源の並び) は `LambdaPass` のときと同じ。
- 選択の輪郭: ホストが渡していた関数 (`ViewPipelineExtensions::selectionOutline` と Engine の `ExecuteSelectionOutlinePass`。入力全体を取り込んでいた) を消し、Graphics の `SelectionOutlinePass` (`src/Features/PostProcess/PostProcessGraphPasses.hpp`) にした。Inputs は `ViewCore`・`RenderViewLayout`・`SelectionSettings`・`CommonRenderResources`・`PostProcessResources`・`OutlineMaskResources`。Plan は持たない: 読む先・書く先がパス自身の引数で、TAA・カスタム効果・FXAA の有無により同じ位置・同じ名前のまま変わり、計画の省略の鍵に引数が入らないため。輪郭はホストが描く選択マスクを読むので、`selectionMask` のフックを渡すホストのビューだけに載せる。申告の中身と並びはラムダのときと同じ。
- `LambdaPass` (ラムダ登録) の使い手: RayTracing の 4 か所 (パストレースの色と解決、BLAS・TLAS の構築) とテストだけ。パストレースの色と解決は 8.11 で `RenderPassWith` にした。描画パスをラムダで登録することは AgentLint の `raw-pass-registration` が止める (許可表は `graphicsPassInputs.mjs` の `RAW_PASS_ALLOWED`)。使い手のいなくなった Engine 側の `scene::RenderPipeline::AddRawPass` は消した。
### 8.11 RayTracing の入力の部品化 (RT-0、2026-12-12)

描画結果・パス名・登録順・申告の中身は変えない。新しい効果も、refit・コンパクションのような新しい挙動も足さない。RT の関数を、リアルタイム RT の設計の 3 層 (シーン単位・ビューの効果の計画・`RenderPassWith` のパス) に沿って、読む部品だけを受ける形にした。

- シーン単位 (ビューの寸法もカメラも受けない): `RayGeometryCache::Prepare(scene, const RaySceneDevice&, use)`・`PrepareProjectRayQueryScene(device, geometry, scene, layerMask, requested)`・`NeedsRaySceneInputs(experimental, modeRequest, plan, capabilities)` と、被覆の走査 (`ScanReflectionInstances`・`IsPathInstanceCoverable`)・光源表・共有シェーダーの準備。`RaySceneDevice` (`Scene/RayGeometryCache.hpp`) は資源の管理器・`IRayTracingDevice`・能力・フレーム番号・実験機能の許可と、構築のグラフを実行する窓口の束。構築はまだビューの準備の途中で `RenderPipeline::ExecuteNested` により入れ子に実行していた (RT-1 で構築を描画グラフのパスにし、窓口と `ExecuteNested` を消した。8.13)。
- ビューの効果の計画: `PrepareRayDebugView(ViewCore, RenderPlanSettings, device, view, shared)`・`PrepareRayReflectionView(RayViewParts, device, RenderScreenSpaceState&, view, shared, opaquePlan)`・`PrepareRayPathView(RayViewParts, device, view, shared)` と `Build*` / `Declare*`。`RayViewParts` (`RayTracing/RayViewParts.hpp`) は効果の計画が読む部品 (`ViewCore`・`RenderEnvironmentState`・設定の節 8 つ) の const 参照の束で、`RayViewParts{PartReader{ctx}}` で作る。書く部品 (計画値の `RenderScreenSpaceState`・`RenderViewLayout`・ビューの資源) は引数で受ける。拡張グラフィックスの定数バッファ (b8) は、その写しと同じ `RenderViewResources` から読む (以前は入力の `viewResources` と引数の `view` の 2 か所から読んでいた)。
- パストレースの専用ビュー: 中間資源の申告 (`DeclareViewTransients`) は入力全体が要る組み立ての関数なので、`BuildWholeView` のフックが `BeginRayPathView` (計画値と出力先) と `BuildRayPathViewPipeline` (資源の宣言とパスの登録) の間で呼ぶ。登録順・申告順は以前と同じ。
- パス: パストレースの色と解決のラムダ登録を `RayPathColorPass`・`RayPathResolvePass` (`src/Features/RayTracing/Passes/RayPathOutputPasses.hpp`、Plan なし) にした。ラムダ登録で残ったのは BLAS・TLAS の構築の 2 か所 (旧 `RayGeometryCache.cpp`) だけで、RT-1 で構築のパスに置き換えた (8.13)。
- ファイル: `RayTracingPipeline.hpp/.cpp` を中身に合わせて `RayDebugPipeline.*`・`Reflection/RayReflectionPipeline.*`・`RayProjectScene.hpp`・`PathTracing/PathTracingPipeline.hpp` に分けた。SDK の旧 include パス `Graphics/Pipeline/RayTracingPipeline.hpp` は無くした。
- AgentLint: `features-view-inputs-param` の許可表は RayTracing の 2 行を消し、`RayTracingRenderExtension.cpp` (フック) の 1 行だけにした。`raw-pass-registration` の許可表は `RayGeometryCache.cpp` だけにした (RT-1 でこの行も消した)。

### 8.12 描画グラフの資源の ID の型付け (T1、2026-12-12)

計画の結果 (宣言の数・申告の並び・構成テキスト・ヒープの配置) は変えない。文字列の資源名の定数と、実行時に組み立てる名前を、種別つきの ID (6.2.7) に置き換えた。

- 文字列の口は残していない: `PassBuilder::Read(std::string_view)`・`Declare(Access)`、`RenderPipeline::AddRawPass` の文字列の並びの形と `MakeAccesses`、`DeclareBuffer(StructuredBuffer)` の別名、`IndexedResourceName`・`TaaRawHistoryName`・`*_PREFIX` の定数を消した。`AddRawPass` は申告を `PassBuilder` へ書く関数で受ける。
- 番号付きの名前は `GraphResourceSeries` にした: ブルームの段 (`BLOOM_CHAIN`・`BLOOM_UP_CHAIN`)、TAA の位相の履歴 (`TAA_PHASE_HISTORIES`)、レイの bindless の読み取り元 (`RAY_READ_BUFFERS`・`RAY_READ_TEXTURES`・`PROJECT_BUFFERS`・`PROJECT_TEXTURES`)、反射のプローブ (`RAY_REFLECTION_LIGHT_PROBES`・`RAY_REFLECTION_PROBE_VISIBILITY`)、BLAS の構築 (`RAY_VERTEX_BUFFERS`・`RAY_INDEX_BUFFERS`・`RAY_BOTTOM_LEVELS`)、面撮影の描画先 (`SURFACE_CAPTURE_TARGETS`)。番号ごとに別の資源として宣言するのは今までと同じ。
- 前フレームと組になる資源は `GraphHistoryId` にした: `RAY_REFLECTION_SURFACE`・`RAY_REFLECTION_HISTORY`・`RAY_GAME_HISTORY`。名前は以前と同じ (`RayGameHistoryNext` / `RayGameHistoryPrevious` など)。TAA の位相の履歴は 8 枚の輪なので番号付きの並びにした。パストレースの履歴 (`RAY_PATH_HISTORY`) はその場で読み書きする 1 枚なので組にしていない。
- 資源集合 ID (bindless で読む集合を 1 つの ID と世代番号にする、リアルタイム RT の設計) は入れていない。集合を 1 つの宣言にすると宣言と計画の数が変わり、世代番号を進める持ち主 (`RayTracingScene`) は RT-1 で作るため。今は番号付きの並び (`RAY_READ_BUFFERS`・`RAY_READ_TEXTURES`) がその拡張点で、RT-1 で並びの使い手を集合 ID に置き換える。
- 名前の文字列を受けていた関数の引数・メンバーも ID にした: `CompositePass`・`PostProcessOutputPass`・`CustomPostProcessPass::Link`・`SelectionOutlinePass`・`RayDebugCopyPass`・`DebugOverlayPass` (Engine)・`AuxiliaryRenderView::targetId`・`IRenderExtension::AddPresentationDiagnostics`・`ViewPipelineExtensions::overlayDebug`・`RenderScreenSpaceState::screenAoResource`。
- 検証: `GraphResourceIdTests` が型の約束 (書けない呼び出し) を requires 式と static_assert で固定し、定数の名前が以前と同じことを確かめる。構成テキストと計測値は `TransientMemoryMeasureTests` の出力を変更の前後で比べて同じだった。

### 8.13 RayTracing のシーン単位の持ち主と構築のパス (RT-1、2026-12-12)

新しい効果 (RT の影・AO・GI) も、refit・コンパクション・非同期コンピュートも足していない。PathTracing は REFERENCE・GAME とも残した。将来の効果を差し込む口だけを用意した。

- 持ち主: `RayTracingScene` (`Features/RayTracing/Scene/RayTracingScene.hpp`、`IGpuResourceOwner`、ResourceManager ごとに 1 つ) が BLAS・TLAS・ヒット表・材質表を持つ (旧 `RayGeometryCache` と、共有状態の `geometry`)。BLAS は `RayGeometryKeyHash` のハッシュ表で引く。光源表はカメラと被覆を読むのでビューの状態に残した。
- 準備はフレーム × 要求 (`RaySceneRequest`: レイヤー集合・集める規則 `RaySceneRule`・使う側 `RaySceneUse`) ごとに 1 回: `FrameScene` (BuildRayScene) と `FrameGpu` (AS と表)。同じフレームの 2 つ目のビュー・2 つ目の効果は同じ結果を受け取る。規則は BuildRayScene の収集の選択肢と 1 対 1 で、同じレイヤー集合でも規則が違えば別の TLAS を持つ (以前は同じ枠を奪い合っていた)。フレームの区切り (`BeginFrame`) は RT のフック (`PrepareView`) が最初に呼び、古い AS を退役させる。
- 構築: 準備は構築を予約するだけ。最初に TLAS を取り込むビューのグラフへ `RayBlasBuildPass`・`RayTlasBuildPass` を足す (`ImportRayScene` → `AddPendingBuilds`。[render-graph.md](render-graph.md))。`RenderPipeline::ExecuteNested`・`RayBuildGraphRunner`・準備グラフ (`RayGeometryCache::m_preparation`)・`RAY_TLAS` を消した。入れ子の実行で余計に走っていた `PrepareOcclusionForPlan` → `PrepareViewOcclusion` も、入れ子の実行が無くなったので走らない。AgentLint `raw-pass-registration` の許可表は `RenderPipeline.hpp` (定義) だけ。
- 状態の登録: `RenderExtensionState::GetOrCreate` を `Register` (組み立てだけが呼ぶ) にし、`IRenderExtension::RegisterStates` を `PrepareView` の直前に呼ぶ。`RayTracingView`・`RayTracingShared` は読むだけ (登録していなければ assert)。描画より先に履歴を読む動画の書き出し (`SequenceMoviePanel`) とテストは `RegisterRayTracingView`・`RegisterRayTracingShared` で登録する。
- 反射の結果: ブラックボードの `RAY_REFLECTION_RESULT` (ハンドル) と `RAY_REFLECTION_DISPATCHED` (bool) を、結果の置き場所の列挙 `EXTERNAL_REFLECTION_OUTCOME` (`NOT_RECORDED`・`RESULT`・`RAW`) 1 つにした。結果の資源は型付き ID (`EXTERNAL_REFLECTION_RESULT`・`EXTERNAL_REFLECTION_RAW`) の宣言の 1 経路で渡し、読み手は `ExternalReflectionTexture(outcome)` で ID を選んで `Texture(id)` で読む。
- 供給者の列挙: `RenderScreenSpaceState::specularProvider` (`RASTER`・`RAY_TRACED`。旧 `externalReflectionPlanned`)、`aoProvider` (`NONE`・`SSAO`・`GTAO`。旧 `ssaoEnabled`・`gtaoActive`)、`RenderShadowState::directionalProvider` (`NONE`・`SHADOW_MAP`。RenderSystem の `SubmitViewLighting` が書き、影の強さの 0 落としが読む)。どれも組み立てで 1 回だけ書く。RT の新しい値 (RAY_TRACED の影・AO) は効果を実装する段で足す (書き手の無い値を置かない)。`RenderEnvironmentState::diffuseIndirectProvider` は置いていない (IBL とプローブの選択は画素ごとにシェーダーが決めており、ビュー単位の値が今の挙動に無い)。
- 見送り (理由は RayTracing.md「RT-1 の判断」): 設定の節 `RayTracingSettings` と `[render.rayTracing]` への移行、`MakeRayTracingSelection`、資源集合 ID。
- 検証: `RayTracingSceneTest` (GraphicsAuto、偽のデバイス) が、フレーム × レイヤー集合ごとに 1 回の準備・構築のパスの順と 2 つ目のビューに構築が入らないこと・AS がヒープへ置かれないこと・作る AS と表の中身・拒まれた構築の作り直しを固定する。

### 8.14 バリアの事前計算 (T4、2026-12-12)

バリアを計画の段階で決め、実行のときはその並びを出すだけにした。詳細は [render-graph.md「バリアの事前計算」](render-graph.md)。

- 計画: `RenderGraphPlanner::PlanBarriers` がパスごとの並び (`passBarriers`) と最後の受け渡し (`exitBarriers`) を作る。描画先とテクスチャの使い方の切り替え、一時資源の領域の引き継ぎ (`ALIASING` → `UNDEFINED` からの遷移 → `DISCARD`)、加速構造の同期 (`AS_SYNC`、読むパスごとに 1 本) を 1 つの並びに入れる。API に依らない形 (`GraphBarrier.hpp` の使い方・同期・アクセス・レイアウト) で持ち、DX12 の層 (`DX12BarrierTranslation`) が変換する。
- 実行: `RenderPipeline::SubmitPlannedBarriers` → `IRenderContext::SubmitGraphBarriers` (旧 `ActivatePlacedRenderTarget`・`ActivatePlacedTexture` を置き換え。8.16 で `GraphBarrierSubmitter::Submit` → `IRenderGraphCommands::SubmitGraphBarriers` へ移した) → `DX12Renderer` が `DX12StateTracker` へ面ごとに溜めて 1 回で出す。Enhanced Barriers が使える機械は `Barrier`、使えない機械 (と `FBZZ_DX12_LEGACY_BARRIERS=1`) は `ResourceBarrier`。
- 二重管理の解消: グラフが状態を決めた資源は `DX12StateTracker` が «保持中» として束縛のときの自動の遷移を出さない。計画と違う束縛は申告漏れとして数えて警告する (検証役)。`TransientResources` の活性化の一覧 (`ActivateBeforePass`・`OnFrameRecorded`)、`DX12RenderTarget::ActivatePlaced`、`DX12StateTracker::ActivateAliased`、加速構造の構築ごとの UAV バリアを消した。Dispatch 後の UAV バリアは `DX12StateTracker::RecordUavBarriers` に移し、数える。
- 計測: `GpuProfilerSnapshot::barriers` (`GpuBarrierStats`) を Profiler の Render Stats と `profiler.snapshot` に出す。前後の数は `Scratch/ReadabilityAudit/Measure-TransientBarriers.md`。
- 振る舞いの変化: 専用ヒープの一時資源も毎フレーム領域を引き継ぐ (以前は作った直後の 1 フレームだけ)。グラフのシェーダー読み取りは、ピクセルとそれ以外の両方の読み取り状態にする。
- 見送り: バッファの状態の計画 (申告から状態が決まらない)、split barrier (候補が少ない。実機で測ってから)。キューをまたぐ受け渡しは T5 (8.15) で入れた。

### 8.15 非同期コンピュートを描画グラフに組み込む (T5、2026-12-13)

利用者の決定は «今ある機能から増やさず、設計の拡張点を確保する»。非同期コンピュートへ載せるのは今と同じ AO (GTAO・SSAO) だけで、ほかのパスはパスの宣言 1 つで載せられる形にした。詳細は [render-graph.md「キューの割り当て」](render-graph.md)。

- 宣言: `PassBuilder::UseQueue(GraphQueue)` (望むだけ)。使えるかは組み立てで 1 回、設定 `geometry.asyncCompute` と `GraphicsCapabilities::asyncComputeQueue` から決める (`RenderPipeline::SetAsyncComputeQueue`)。使えなければ計画は望まないときと同じ。
- 計画: `RenderGraphPlanner::PlanQueues` が `passQueues` と区間 (`queueRuns`: 区間の最初・最後のパスと、描画キューが待つパス) を決め、`MarkQueueLeaders` が区間とその依存元を先に並べる。バリアの並びにキューの受け渡し (`QUEUE_BEGIN`・`QUEUE_END`・`QUEUE_WAIT`) を入れ、区間へ渡す面の切り替えは描画キューの側で済ませる。区間の資源の寿命は待つパスの手前まで延ばして詰める。
- 実行: `DX12Renderer::SubmitGraphBarriers` が受け渡しを `DX12ComputeRecorder` (`BeginAsyncCompute`・`EndAsyncCompute`・`WaitForAsyncCompute`) と `DX12FrameSync` (`EndComputeList` は待たない・`WaitForSubmittedCompute`・`SubmitFrame` の合流) へ渡す。
- 消したもの: «全部 COMMON» (`DX12StateTracker::QueueTransitionAllToCommon` とその計測 `dx12-common`)、パスの中の `BeginAsyncCompute`・`EndAsyncCompute` の呼び出しと `GeometrySettings` の部品、AO の資源を共有ヒープから外す特別扱い (`TransientTextureDesc` の `allowAliasing`)、`DX12RenderTargetBinder::RestoreGraphicsTargetState` (状態を変えずに張り直す `RebindAfterListSplit` にした)。
- 残したもの: `IRenderContext::BeginAsyncCompute`・`EndAsyncCompute` は描画スレッドの代行 (`ThreadedRenderer`) と `DX12Renderer.hpp` の更新と一緒に消す (利用者の作業中のファイルのため、変更は `Scratch/ReadabilityAudit/T5-stages/pending-user-files.patch` に用意した)。描画パスはもう呼ばない。
- 計測: `Scratch/ReadabilityAudit/Measure-TransientBarriers.md` §7。重なりの GPU 時間の効果は PIX でしか測れない。

**RT-1b への拡張点 (BLAS/TLAS の構築をコンピュートキューへ)**: `RayBlasBuildPass`・`RayTlasBuildPass` の Setup に `builder.UseQueue(GraphQueue::ASYNC_COMPUTE)` を足せば、計画は構築の組を 1 つの区間にし、TLAS を `TRACE_READ` で読む最初の描画キューのパスの直前で待ち、依存の無い影・GBuffer などを重ねて並べる (TLAS の書きと読みは同じ ID の申告で «取り合う» と判定される)。そのほかに要る変更は 3 つ。(1) `DX12ComputeRecorder::BuildAccelerationStructure` が非同期の区間の中の構築を拒んでいるのを外す (構築の命令はコンピュートのリストへ記録できる)。(2) 構築の入力の頂点・インデックスのバッファは計画が状態を持たない (束縛のたびに状態の追跡が決める) ので、コンピュートキューで `VERTEX_AND_CONSTANT_BUFFER`・`INDEX_BUFFER` から切り替えないよう、`BUILD_INPUT` の申告のバッファを計画が受け渡しの前に描画キューで読み取り (ピクセル以外のシェーダー読み取り) へ切り替える (バッファの状態の計画を `BUILD_INPUT` に限って入れる)。(3) 構築の作業用のバッファ (scratch) を区間ごとに分け、重なって走る描画キューの構築と共有しない。加速構造の同期 (`AS_SYNC`) はどちらのキューでも出せる (Enhanced の `SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE` はコンピュートキューで使える同期)。

### 8.16 組み立て側の分割と IRenderContext の窓口の縮小 (2026-12-14)

描画結果・パス名・登録順・申告の中身・計画の省略の条件・プロファイラーのマーカー名 (`RenderPipeline::CollectEnabledSetups` など、過去の計測と比べるため) は変えない。設計は 6.2.8。

- `RenderPipeline` (旧 788 行) を部品 (`GraphResourceTable`・`PassSetupCollector`・`GraphFingerprint`・`GraphBarrierSubmitter`、Frame 層) と段取りに分けた。`RenderPipeline::GraphFingerprint` は `GraphFingerprint`、`RenderPipeline::ApplyOverride` は `PassSetupCollector::ApplyOverride` へ移した (別名は置かない)。遮蔽の準備は `RenderPipelineOcclusion.cpp` へ、場所違いだった `RenderPassInputs::Environment()` の定義は `src/Frame/Passes/RenderPassInputs.cpp` へ移した。`LambdaPass` の注記から、もう居ない «移行待ちの RayTracing» を消した。
- `ViewPipeline.cpp` (旧 596 行) を段取りと 5 つのファイルに分け、公開ヘッダーから準備の関数を `CustomPostProcessPreparation.hpp`・`ViewGpuProfiling.hpp` へ出した。Engine の `RenderSystem.cpp` は `ViewGpuProfiling.hpp` を include する。
- 判定の一本化: `HasDisabledPassOverride` (同じ名前の上書きが 1 つでも無効なら無効) を `IsPassEnabled` (最初に一致した上書きで決める・別名も照合) に置き換えた。同じ名前の上書きを 2 行持つ設定でだけ結果が変わりうる。
- `IRenderContext` から `SubmitGraphBarriers`・`RenderDebugPreview` を `IRenderGraphCommands` へ、`PrecompileDraw`・`GetLatePipelineBuildCount`・`DrawTargetBinding` を `IPipelinePrecompiler` へ移した。`RenderPassBinding` に `graphCommands` を足した (構築の引数は変えていない)。`IRenderer` を継承する実装 (DX12・ThreadedRenderer・テストの偽物) は変更なし。
- AgentLint: `graphicsPassInputs.mjs` の `FEATURES_VIEW_INPUTS_ALLOWED` に `RenderPipelineOcclusion.cpp` を足し、`RenderPipeline.hpp` の理由を直した。
- 検証: 変更・追加したファイルの AgentLint はエラー 0 (警告 1 は `RenderPassBinding` の長い宣言コメントで、変更前より短い)。全ファイル検査 `graphicsLayers.mjs`・`graphicsPassInputs.mjs`・`cullingViewAssembly.mjs` と `AgentLintGraphicsPassInputsTests` (16 件) は合格。コンパイルは Linux の g++ (`-fsyntax-only`) で Graphics の全 .cpp (DX12 を除く)・Engine の `Rendering`・変更したテストを確かめた (Windows 専用ヘッダーで止まるファイルは未確認)。MSVC の Release で `FBZZTestsGraphicsAuto`・`FBZZTestsEngineAuto`・`FBZZEditorLauncher` をビルドし、変更したファイルの警告は 0。関連する CTest 195 件 (`build/agent/test-20261214-180528-27876.log`、新しい `RenderGraphPartsTests` 6 件・`RendererInterfaceSplitTests`・`RenderPipelinePlanSkipTests`・`GraphicsLayerDependencies`・`GraphicsPassInputs` を含む) が合格。Playtest・GPU の画像比較は未実施。

## 9. 検証と受け入れ基準

### 9.1 構造と単体テスト

- Graphics の翻訳単位・公開ヘッダーは Engine / Scene / Physics / Fluid を include・link せずにコンパイルできる。Core も上位へ依存しない。
- GeometryRoute を blend・材質能力・拡張ローブ・実効方式で組み合わせ、カラー経路がちょうど 1 本になることを検証する。static / skinned と submesh 混在も含める。
- 要求方式 → 実効計画の解決、必須資源不足、CLUSTERED → LINEAR、任意効果の中立値を GPU 非依存で検証する。
- GPU 未完了の資源退役、フレーム内のコールバック寿命、シーン世代変更、複数ビューでの 1 回更新を決定的なテストで検証する。

### 9.2 描画シナリオ

| ケース | 確認する境界 |
|---|---|
| 標準 PBR・Unlit・Toon・拡張ローブ・未知シェーダー | GBuffer への誤投入、消失・二重描画がない |
| static / skinned、参照姿勢、submesh ごとの透明混在 | 変形方法で材質経路が変わらない |
| alpha clip・頂点変形・両面材質 | 影・深度・法線・速度とカラーの形が一致する、未対応は診断される |
| 独自材質の前後にある SSR / AO 対象 | 最終深度と被覆の不一致がない |
| Water・透明メッシュ・Particle・Trail・Fiber・屈折 | 背景コピーと挿入点の内容、透明ソートが仕様どおり |
| Scene / Game の同時表示、異なる解像度・方式、Probe capture | 履歴や RT が混ざらず、シミュレーションを二度進めない |
| リサイズ・カメラカット・Play 往復・シェーダー再ロード・デバイス再生成 | 無効ハンドル、古い履歴、コールバックの残存がない |
| UI・選択・Script パス・ギズモ・Render Pass Viewer | 出力、拡張と診断の契約を維持する |

各方式は自身の移行前画像と比較する。Forward と Deferred の完全な画素一致は受け入れ条件にしない。配置変更では Plan の差分も確認するが、Plan 一致だけでは描画・寿命の正しさを証明できないため、画像と構造検証を併用する。

F の意図的な画像差分は、挿入点・SSR・被覆など原因ごとに記録してから基準画像を更新する。単に失敗を消すための一括更新はしない。

実装時のコンパイル・テストは `Tools/AgentBuild.ps1`、描画は既存 Playtest の入口を使う ([ai-verification-loop.md](ai-verification-loop.md))。ビルドは同時に 1 本とし、DLL の再リンクにエディター停止が必要なら既存の VS Code タスクによるビルドを依頼する。本設計文書だけの変更ではビルドを実行しない。

## 10. 資源の作成元と内部依存の強制

`ResourceHandle` は slot・generation に加え、作成元 ResourceManager の寿命 ID を保持する。同じ slot・generation を別 Manager が発行しても異なるハンドルとし、Pool の取得・差し替え・取り出し・削除と Manager の Release・メタデータ参照で他の作成元を拒否する。Manager を再生成しても寿命 ID を再利用しない。

Scene と Component の所有 GPU 資源はハンドルの作成元へ返却する。作成元が終了済みならハンドルだけを手放し、現在の `Active()` へ返さない。複製先の所有権を切る処理は返却せずハンドルだけを消す。水面のキャッシュも記録済みの作成元を使い、ImGui のディスクリプタキーには作成元を含める。生存 Manager の照会は既存の資源管理スレッド上で行う。

`Scene.hpp` は実行文脈と GPU 定数を include しない。パスを実行する側が `RenderViewInputs.hpp` を明示的に読む。フレーム内の callback と資源アクセス申告の契約は §6.3 を維持する。

Engine の OBJECT モジュールは依存先と追加 include を個別に宣言する。Platform へ Graphics・Physics・Fluid・ImGui の依存を一括配布しない。Application を使う Cursor の実装は合成側の Engine に置く。configure 時に Core・Math・Graphics・Physics・Fluid と EnginePlatform の直接 include を検査し、§3 と逆向きの依存を拒否する。

GPU ハンドルのレイアウト変更を含むため、同じ SDK の全 native 利用側を再ビルドする。旧 DLL と新しいヘッダーの混在はサポートしない。回帰は `WaterRenderResourceTest` の別 Manager 同居・先行終了・Component 削除と既存の Scene 世代／水面解放テストで確認する。

## 11. 採らない分け方

| 案 | 採らない理由 |
|---|---|
| Renderer ディレクトリだけを別 DLL にする | Scene 側の描画実装と巨大な文脈が残り、描画方式を独立して変更できない |
| Forward.dll / Deferred.dll を分ける | Deferred も Forward の材質・透明描画を使う。資源・影・VFX・履歴の共有境界を増やすだけになる |
| Graphics が Scene を interface 越しに逐次問い合わせる | 型名を隠しても Scene の寿命・走査・更新順へ依存したままになる |
| `IRenderer` を全面的に作り直してから分離する | 既存のバックエンド境界は使える。ライブラリ分離とコマンドモデルの変更を結び付けない |
| 移設と同時に GBuffer / シェーディングを拡張する | 絵の変化と構造変更の退行を切り分けられなくなる |
