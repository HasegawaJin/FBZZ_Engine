<!-- @file    README.md -->
<!-- @brief   FBZZ Engine の機能、構成、導入と検証の入口。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-05-15 -->

# FBZZ Engine

**C++20 の Engine と C# ゲームスクリプトを備える自作 3D ゲームエンジン (Windows)。**
数学と物理をゼロから実装し、描画を独立した **Graphics ライブラリ**へ分離している。DirectX 12 の実装は `IRenderer` の背後に閉じ、Engine が抽出した `RenderScene` を使って Forward / Deferred を構成する。RenderGraph、クラスタードライティング、C# スクリプトのホットリロード、アニメーショングラフ、NavMesh、地形・水面・天候、毛・草、VFX / 流体オーサリング、ImGui エディター、MCP 経由の AI 連携を備える。

作業ツリーの CMake プロジェクト版は **0.10.0**。SDK 0.9.1 で制作した旧作 [GreenWare](https://github.com/HasegawaJin/GreenWare) は別リポジトリで管理する。

## フォルダ構成

すぐにコードを開くなら [機能別ソース索引](Docs/source-reading-guide.md#機能からコードを探す)。調べたい挙動ごとに、入口の関数、次に呼ばれる実装、対応するテストを引ける。

| やりたいこと | 開く場所 |
|---|---|
| Scene、GameObject、Component、保存処理を追う | [Engine の Scene 実装](Projects/Engine/src/Scene/) · [保存と読み込み](Projects/Engine/src/Scene/Serialization/) · [Prefab](Projects/Engine/src/Scene/Prefab/) · [Component 宣言](Projects/Engine/include/Engine/Scene/Components/) |
| 衝突、剛体、布、拘束、Raycast を追う | [物理エンジンの実装とテスト](#物理エンジン) · [Scene と Physics の接続](Projects/Engine/src/Scene/Systems/Physics/) |
| アニメーション、NavMesh、VFX の更新を追う | [Scene の機能別システム](Projects/Engine/src/Scene/Systems/) · [Fluid の数式](Projects/Fluid/) |
| Scene から描画入力を作る処理を追う | [Engine の Rendering](Projects/Engine/src/Rendering/) · [地形・水面・ライトなどの抽出](Projects/Engine/src/Rendering/Extraction/) |
| GUID、モデルの取り込み、非同期ロードを追う | [アセットの登録・解決](Projects/Engine/src/Asset/) · [モデル変換](Projects/Engine/src/Asset/Model/) · [ストリーミング](Projects/Engine/src/Asset/Streaming/) |
| 描画パス、GPU 資源、DX12、HLSL を直す | [Graphics の実装配置](#レンダラー) · [Graphics の公開 API](Projects/Graphics/include/Graphics/) · [シェーダー](Assets/Shaders/) |
| 数式、流体ソルバー、ログ・計測を追う | [Math の実装](#数学ライブラリ) · [Fluid の実装](#vfx-と流体) · [Core の実装](Projects/Core/src/) |
| Editor の更新、画面、Play、配布を追う | [EditorApp](Projects/Editor/src/App/) · [Panels](Projects/Editor/src/Panels/) · [操作の登録](Projects/Editor/src/Op/) · [Play](Projects/Editor/src/Play/) · [ビルドと配布](Projects/Editor/src/BuildPipeline/) |
| C# の公開 API と C++ の接続先を追う | [ScriptApi](Projects/Managed/Fbzz.ScriptApi/) · [ManagedHost](Projects/Managed/Fbzz.ManagedHost/) · [ネイティブの実行管理](Projects/Engine/src/Scene/Managed/Runtime/) · [機能別サービス](Projects/Engine/src/Scene/Managed/Services/) |
| 起動や外部連携を追う | [GameHub](Projects/GameHub/) · [EditorLauncher](Projects/EditorLauncher/) · [EditorMcp](Projects/EditorMcp/) · [Sandbox](Projects/Sandbox/) |
| 基盤、ビルド、テストを調べる | [Core](Projects/Core/) · [Math](Projects/Math/) · [CMake](CMake/) · [実行手順とスクリプト](Tools/README.md) · [開発用プログラム](Projects/DevTools/README.md) · [テスト](Projects/Tests/) · [外部依存](ThirdParty/) |

`Assets/` はエンジン共通アセットと作例のソース。`SDK/<version>/` は公開処理の出力先で、通常起動する Editor は `SDK/<version>/tools/<Config>/Editor/` にある。`build/VisualStudio/` は通常ビルドの中間出力とテスト、`Scratch/` は一時作業に使う。 [SDK の公開と起動](#sdk-publish-とスタンドアロン)

実行順を追うときは [ソースコードの読み順](Docs/source-reading-guide.md)、機能の契約を調べるときは [Docs の索引](Docs/README.md) を参照。

| | |
|---|---|
| 言語 / 規格 | Engine は C++20、ゲーム Script は C#（`net10.0`）、描画は HLSL、周辺ツールは TypeScript / PowerShell |
| プラットフォーム | Windows 10 / 11・DirectX 12 (SM 6.x) |
| 名前空間 | `fbzz::` (`math` / `physics` / `fluid` / `renderer` / `scene` / `editor`) |
| 依存方向 | アプリ → Engine → Graphics / Physics / Fluid。Graphics → Core / Math、Physics / Fluid → Math |
| 外部数学・物理ライブラリ | **不使用** (GLM / GLFW / Bullet / PhysX / Box2D いずれも不採用) |

---

## 目次

- [フォルダ構成](#フォルダ構成)
- [規模](#規模)
- [設計の芯](#設計の芯)
- [アーキテクチャ](#アーキテクチャ)
- [レンダラー](#レンダラー)
- [数学ライブラリ](#数学ライブラリ)
- [物理エンジン](#物理エンジン)
- [シーンとコンポーネント](#シーンとコンポーネント)
- [スクリプティング](#スクリプティング)
- [アセットパイプライン](#アセットパイプライン)
- [アニメーション](#アニメーション)
- [ナビゲーションと AI](#ナビゲーションと-ai)
- [地形・水面・天候](#地形水面天候)
- [VFX と流体](#vfx-と流体)
- [オーディオ](#オーディオ)
- [UI](#ui)
- [エディター](#エディター)
- [AI 連携 (MCP)](#ai-連携-mcp)
- [GameHub と配布](#gamehub-と配布)
- [サンプルゲーム](#サンプルゲーム)
- [ビルド方法](#ビルド方法)
- [テスト](#テスト)
- [ドキュメント](#ドキュメント)
- [使用ライブラリ](#使用ライブラリ)
- [ライセンス](#ライセンス)

---

## 規模

2026-11-04 の作業ツリーで、各ディレクトリの Git 無視対象を除く `.cpp` / `.hpp` / `.inl` を集計。空行・コメント・テスト用の fixture を含む。

| 領域 | ファイル数 | 行数 |
|---|---:|---:|
| `Projects/Core` | 41 | 4,643 |
| `Projects/Graphics` | 320 | 56,177 |
| `Projects/Engine` | 928 | 168,993 |
| `Projects/Editor` | 534 | 162,537 |
| `Projects/Physics` | 90 | 14,242 |
| `Projects/Fluid` | 19 | 4,342 |
| `Projects/Math` | 26 | 1,776 |
| `Projects/Tests` | 471 | 162,827 |

EditorMcp のツール登録は [`src/tools.ts`](Projects/EditorMcp/src/tools.ts) を参照。

---

## 設計の芯

ここだけ読めば、他のエンジンと何が違うかが分かるように書く。

### 1. 数学と物理は自作

Vector2/3/4・Matrix3/4・Quaternion・Ray・Segment・Frustum・Plane を GLM に頼らず実装している。物理も GJK + EPA の衝突検出、BVH ブロードフェーズ、インパルスソルバー、XPBD ソルバー、CCD、7 種のコンストレイントまでゼロから書いた。

**目視では壊れたことに気づけない領域**なので、ここだけはテストを厚くしている ([テスト](#テスト))。左手座標系・行優先・`M * v` の合成順といった規約は、テストが仕様書を兼ねる。

### 2. バックエンドは上位から見えない

`IRenderer` / `IBuffer` / `ITexture` / `IShader` / `IPipelineState` を `Projects/Graphics/include/Graphics/RHI/` に公開し、DX12 の実装は Graphics 内部に閉じる。Graphics は Engine / Scene / Physics / Fluid を include・link せず、単独で DX12 の描画と読み戻しまで実行できる。

現行バックエンドは DX12。DX11 の撤去経緯と旧設定の扱いは [設計文書](Docs/design/dx11-removal.md) に残している。同文書の v1.0 表記は導入時の記録で、現在の CMake プロジェクト版とは区別する。

### 3. リフレクションはヘッダーに閉じる

Engine の C++ Component は `Reflect(IReflector&)` で reflection schema を宣言する。ゲーム作成者向け API は C# SDK にあり、native gameplay Script 用マクロは現行 SDK の登録口ではない。

`SceneSerializer` は各コンポーネントの `Reflect()` を唯一の真実として往復する。手書きの分岐は畳み終えている。

### 4. エディターの「操作」は登録簿の投影

メニュー項目・ホットキー・コマンドパレット・検索・AI バス・スクリプトからの呼び出し——**6 つの面に同じ操作が出る**。これを面ごとに書くと、片方だけ条件が古くなる。

`Editor/Op/` の `EditorOperator` に 1 件登録すると、6 面すべてに同じ実行条件で現れる。各面はその**投影**であり、実体も `CanExecute` も持たない。

### 5. ゲームスクリプトは C#、Engine は C++

ゲームスクリプトは `Assets/Scripts/XxxComponent.cs` に `Script` 派生型を書き、公開 SDK の `Fbzz` API を使う。Scene・物理・描画などの Engine 機能とアルゴリズムは C++ に置き、C ABI と不透明 ID の managed bridge から呼び出す。旧 GreenWare の C++ Script は SDK 0.9.1 の履歴資料として扱う。

Play 中は managed assembly を検証して世代単位で差し替える。Engine と C# Host の固定 ABI を変えた場合は Editor / 製品を再ビルドする。

---

## アーキテクチャ

```mermaid
graph LR
    subgraph サードパーティ
        TP["Assimp / ImGui / ImPlot / ImGuizmo\nImNodes / DirectXTex / toml++\nstb / TinyEXR / XAudio2\nDirectX 12 / DXC"]
    end

    subgraph コアライブラリ
        Math
        Core
        Graphics
        Physics
        Fluid
        Engine
    end

    subgraph アプリケーション
        Editor
        EditorLauncher
        GameHub
        Sandbox
        Tests
    end

    Math --> Physics
    Math --> Fluid
    Math --> Graphics
    Core --> Graphics
    Core --> Engine
    Graphics --> Engine
    Fluid --> Engine
    Math --> Engine
    Physics --> Engine
    TP --> Engine
    TP --> Graphics
    TP --> Editor
    Engine --> Editor
    Engine --> Sandbox
    Engine --> Tests
    Editor --> EditorLauncher
    GameHub -. プロセス起動 .-> EditorLauncher
```

### Core / Graphics / Engine の分割

`FBZZCore.dll`・`FBZZGraphics.dll`・`FBZZEngine.dll` を別々に生成する。上図の矢印は提供側から利用側へ向く。

```
Engine: Scene / Component / Asset → RenderScene の抽出
Graphics: RenderScene → Forward / Deferred / Effects → IRenderer → DX12
Core: Logger / Memory / Profiler の共通基盤
```

- Graphics の公開依存は Core / Math。DX12・ImGui・画像処理ライブラリは PRIVATE 依存に閉じる。
- Engine 内部のモジュールは OBJECT のまま維持し、自己登録を持つ翻訳単位の脱落を防ぐ。未分類のソースは configure 時に検出する。
- `FBZZ_ENABLE_DX12` (既定 ON) を OFF にすると描画バックエンドを持たない構成になる (カバレッジ計測専用)

抽出対象はメッシュ・スキニング・ライト・環境・地形・水面・粒子・Trail / MeshTrail・Fiber・Decal・Custom Post・Probe。Scene や Component のポインターを Graphics へ渡さず、値配列と非所有 GPU ハンドルを使う。ビュー別の描画呼び出し、CPU シミュレーション、アセット解決は Engine が担当する。詳細は [Graphics ライブラリの設計](Docs/design/graphics-library.md)。

### コアエンジン

| システム | 概要 |
|---|---|
| `Application` | メインループ。固定 Update (物理) + 可変 Update (ゲーム) + Render |
| `Window` / `Cursor` | Win32 API によるウィンドウ・入力・カーソル管理 (GLFW 不使用) |
| `Time` | `deltaTime` / `fixedDeltaTime` / `timeScale` |
| `Logger` / `ILogSink` | ログレベル付きログ。`ILogSink` で Console パネルへ転送 |
| `Input` | キーボード・マウス・ゲームパッドと `.inputactions` によるアクションマップ |
| `ScriptEvent` | 型安全なイベント通知 |
| `TaskSystem` | スレッドプールによる非同期タスク |
| `SystemScheduler` | Phase と ComponentAccess に基づく実行順序・並列実行の安全性管理 |
| `ProjectSettings` / `ProjectResolver` | プロジェクト設定の読み書きとパス解決 |
| `IModule` | エンジンサブシステムの登録と初期化順序 |

**メモリ**: `FrameAllocator` / `LinearAllocator` / `PoolAllocator` / `StackAllocator` の 4 種と、`MemoryTracker` / `MemoryDebug` によるリーク検出。`new` / `delete` の直接使用は規約で禁止している。

**プロファイラー**: `Profiler` + `ProfileScope` / `ProfilerMarker` で計測し、`ProfilerViewer` が ImGui に描く。**スパイク捕捉モード**で「前フレームしか残らない」問題を回避する。GPU 側は `PipelineDiagnostics` / `RenderDebugOverlay` がパス単位の統計とオーバードローを出す。

---

## レンダラー

| 追いたい処理 | 実装の場所 |
|---|---|
| ビューの組み立て、描画順、RenderGraph の実行 | [Features/Pipeline](Projects/Graphics/src/Features/Pipeline/) · [Frame](Projects/Graphics/src/Frame/) |
| Forward・Deferred、照明と影、スキニング、地形と水面、VFX | [ジオメトリパスと機能別の実装](Projects/Graphics/src/Features/Geometry/) · [ポストプロセス](Projects/Graphics/src/Features/PostProcess/) |
| GPU 資源とその寿命、描画コマンドとスレッド、可視性 | [Resources](Projects/Graphics/src/RHI/Resources/) · [Commands](Projects/Graphics/src/RHI/Commands/) · [Visibility](Projects/Graphics/src/Frame/Visibility/) |
| DirectX 12 の GPU 資源、コマンド、PSO・シェーダー、環境マップベイク | [DX12 実装](Projects/Graphics/src/RHI/Platform/DX12/) |
| 描画の検証 | [機能別の Graphics テスト](Projects/Tests/Graphics/Auto/) · [テスト用シェーダーとフィクスチャ](Projects/Tests/Graphics/Fixtures/) |

### RenderGraph

描画パスの読み書き宣言から DAG と実行順を導き、**外部出力・副作用に寄与しないパスをカリング**する。構成が同じフレームは実行計画を再利用し、一時リソースの寿命とエイリアス候補は診断に使う。GPU 資源の所有と状態遷移はパイプライン／DX12 が担当する。 [RenderGraph の設計](Docs/design/render-graph.md)

### ジオメトリパス

| パス | 概要 |
|---|---|
| `ShadowPass` | Directional の CSM (カスケード) + Spot / Point シャドウ。光源を手前順に詰めるアトラス。PCSS ソフトシャドウ |
| `LightCookiePass` | ライトクッキー (投影テクスチャ) をアトラスへ |
| `ClusterLightPass` | Froxel クラスタへライトを分配 (クラスタードライティング) |
| `SkinningComputePass` | Compute シェーダーによる GPU スキニング |
| `DeferredPasses` | GBuffer 生成 → 遅延ライティング。Forward プリパスと透過も含む |
| `ForwardPasses` | Forward マテリアル・透過・スキンド Forward |
| `DecalPass` | スクリーンスペースデカール投影 |
| `SkyPass` / `SkyCapturePass` / `SkyLightBakePass` | 空の描画と、実行時キャプチャからの環境光ベイク |
| `TerrainRenderPass` / `WaterRenderPass` / `CausticsPass` | 地形 (GBuffer / Forward)・水面・コースティクス |
| `ParticlePass` | 抽出済み粒子の描画と GPU Dispatch。CPU シミュレーション・力場の解決は Engine |
| `FiberRenderPass` | 毛・草の Shell / Fin / Hybrid / Blade、影・選択・速度履歴 |
| `TrailRenderPass` / `MeshTrailRenderPass` | トレイル・メッシュ残像 |
| `VelocityPass` | モーションベクター生成 (TAA / Motion Blur 用) |
| `ObjectMaskPass` | 輪郭・マスク系エフェクト用のオブジェクトマスク |
| `ReflectionProbeCapturePass` | リフレクションプローブのキャプチャ |
| `LightProbeBakePass` | Light Probe GI の捕捉・ベイク・膨張 |

### ポストプロセスパス

| パス | 概要 |
|---|---|
| `SSAOPass` / `GTAOPass` | スクリーンスペース AO (排他選択、いずれも CS) |
| `ContactShadowsPass` | コンタクトシャドウ (CS) |
| `SSRPass` | Screen Space Reflection (CS) |
| `VolumetricLightPass` / `FroxelFogPass` | 体積光とフロクセルフォグ (クラスタ経路) |
| `VolumetricCloudPass` / `CloudNoiseBake` | 3D ノイズをベイクしてレイマーチするボリュメトリッククラウド |
| `AutoExposurePass` | 輝度ヒストグラムによる自動露出 |
| `BloomPass` | Downsample → Upsample (CS) |
| `MotionBlurPass` | モーションベクターによるブラー (CS) |
| `TAAPass` / `PostProcessOutputPass` | アンチエイリアシング (TAA と FXAA の排他選択。FXAA は最終出力のパスが担う) |
| `LensFlarePass` | スクリーンスペースレンズフレア |
| `CustomPostProcessPass` | スクリプトから挿入するユーザー定義パス (`.mat` + 多段 + 反復) |
| `IBLBakePass` | HDRI から Irradiance / Prefiltered EnvMap / BRDF LUT をベイク |
| `CompositePass` | トーンマップ + カラーグレーディング |
| `UpscalePass` | 解像度スケールの復元 (UI の直前) |
| `UIPass` | UI 描画 |

デバッグ用に `ScriptDebugDrawPass` / `SelectionMaskPass` / `SelectionOutlinePass` と、コライダー・NavMesh・ラグドール・制約・ライト範囲・VFX ギズモの各オーバーレイパスがある。

### パイプライン概略

```mermaid
graph LR
    Skin["Skinning\n(Compute Shader)"]
    Shadow["Shadow\nCSM + Spot / Point\n(PCSS)"]
    GBuf["GBuffer\nAlbedo / Normal\nRoughness / Metallic / Emissive"]
    Cluster["Cluster Light Cull\nFroxel へライト分配"]
    AO["AO\nSSAO or GTAO (CS)"]
    Contact["Contact Shadows\n(CS)"]
    Decal["Decal"]
    Light["Deferred Lighting\nDir / Point / Spot / Area\nSphere / Tube + IBL"]
    Sky["Sky / Terrain"]
    Fwd["Forward 透過\nParticle / Trail / Water"]
    Vel["Velocity\nモーションベクター"]
    SSR["SSR (CS)"]
    VL["Volumetric Light\nFroxel Fog / Cloud"]
    Exp["Auto Exposure\n輝度ヒストグラム"]
    Bloom["Bloom\nDownsample → Upsample"]
    MB["Motion Blur (CS)"]
    AA["TAA or FXAA"]
    PP["PostProcess\nFog / Color Grading / Vignette\nDoF / Film Grain / LUT など"]
    LF["Lens Flare"]
    Comp["Composite\nTone Mapping"]
    Up["Upscale"]
    UI["UI Pass"]
    BB["バックバッファ"]

    Skin --> GBuf
    Shadow --> Light
    GBuf --> AO
    GBuf --> Contact
    GBuf --> Cluster
    GBuf --> Decal
    Cluster --> Light
    AO --> Light
    Contact --> Light
    Decal --> Light
    Light --> Sky --> Fwd
    Fwd --> Vel
    Vel --> SSR
    Vel --> VL
    SSR --> Exp
    VL --> Exp
    Exp --> Bloom
    Bloom --> MB
    MB --> AA
    AA --> PP
    PP --> LF
    LF --> Comp
    Comp --> Up
    Up --> UI
    UI --> BB
```

### ライティング

- **クラスタードライティング** — Froxel ごとにローカルライトを絞る。多数灯モードでは重要度に基づいて評価数を制限し、選択確率で寄与を補正する。 [多数灯の設計と計測](Docs/design/many-light-sampling.md)
- **ライトの種類** — Directional / Point / Spot / Area / Sphere / Tube。強度は「intensity = 1 で albedo と同じ明るさ」を基準に逆二乗で減衰させる
- **IBL** — HDRI の Irradiance Convolution と Prefiltered EnvMap を CS でベイク。加えて**実行時の空をキャプチャして環境光へ反映**する
- **影** — 2048² のアトラスにカスケードと Spot / Point を手前順で詰める。PCSS・Contact Shadows・ライトクッキー

### そのほか

| 機能 | 概要 |
|---|---|
| `OcclusionCuller` | CPU ソフトウェアラスタライザーによるオクルージョンカリング |
| `RenderLayer` | 描画レイヤー分離 |
| `DebugDraw` / `Gizmo` | 線・矩形・球・カプセルの即時描画とエディターギズモ |
| `FontAtlas` / `DynamicFontSource` | `stb_truetype` による実行時ラスタライズとアトラス配置 |
| `DynamicBufferPool` | フレームを跨いで安全に使い回す動的頂点 / 定数バッファ (3 列輪番) |
| `RenderState` | ブレンド・深度・ラスタライザー状態の正本。DX12 の PSO へ変換する |
| GPU 駆動描画 | 条件に応じて GPU カリング／`ExecuteIndirect`／Mesh Shader を選べる。既定は CPU 側の描画指示。 [適用条件と計測](Docs/design/gpu-driven-geometry.md) |
| レイトレーシング | DXR／Path Tracing は DeveloperMode の実験機能。 [RT 実験](Docs/design/rt-experiment.md) |
| PostProcess 効果 | Fog / Color Grading / Vignette / Film Grain / Lens Distortion / Chromatic Aberration / Sharpen / Depth of Field / LUT (32³) |

### シェーダー (HLSL)

`Assets/Shaders/` 以下をカテゴリで分けて置く。エディターと CMake が自動収集し、`compile_shaders.ps1` が **include 依存を含む差分だけ**を DXC でコンパイルする (SM 6.8 / DXIL)。

| カテゴリ | 内容 |
|---|---|
| `Material/Surface` | PBR / Lit / BlinnPhong / Phong / Toon / Unlit / RimLight / Subsurface / Anisotropic / Dissolve |
| `Material/Skinned` | 上記の Skinned バリアント |
| `Material/Effects` | Particle (CPU) / ParticleGPU / ParticleGpuSim (CS) / ParticleGpuSort 3 段 (CS) / ParticleReactive / ParticleSelfShadowDensity / Trail / MeshTrail / VFXLine / RainDrop |
| `Material/Sky` `Material/Decal` `Material/Custom` | 空・デカール・ユーザー拡張テンプレート |
| `Pipeline/` | Deferred (GBuffer / DeferredLighting) / Lighting / Shadow / Clustered / Skinning / Mask |
| `PostProcess/` | AmbientOcclusion / AntiAliasing / Bloom / Cloud / Color / Flare / Lighting / Motion / Outline / Reflections / Shadow / Upscale / Water / Custom |
| `IBL/` | EquirectToCubemap / IrradianceConvolution / PrefilteredEnvMap (すべて CS) |
| `Bake/` | Fluid ソルバー / VolumeFlipbook ベイク (CS) |
| `Motion/` `Terrain/` `Water/` `UI/` `Debug/` | 速度・地形・水面・UI・デバッグ表示 |
| `Rendering/` `Common/` | `BRDF` / `Lighting` / `ClusteredLights` / `Shadow` / `IBL` / `Atmosphere` / `Cloud` / `Fog` / `ToneMap` / `ParticleCommon` などの共通 `.hlsli` |
| `Platform/` | `Backend.hlsli` / `DX12.hlsli` — バックエンド機能フラグを 1 か所へ集約する薄い層 |

---

## 数学ライブラリ

`Projects/Math` は他のどこにも依存しない。左手座標系・行優先・列ベクトル (`M * v`、`TRS` は `T * R * S`)。シェーダーでは `mul(v, M)` と書く。

ベクトル、行列、Quaternion の実装は [LinearAlgebra](Projects/Math/src/LinearAlgebra/)、レイ、平面、視錐台は [Geometry](Projects/Math/src/Geometry/) にある。[Math のテスト](Projects/Tests/Math/Auto/) も同じ分類で参照できる。

| 型 | 内容 |
|---|---|
| `Vector2` / `Vector3` / `Vector4` | 基本演算・内積 / 外積・射影・補間 |
| `Matrix3` / `Matrix4` | 合成・逆行列・TRS 分解・ビュー / 投影 (深度 0..1) |
| `Quaternion` | オイラー変換・Slerp・Look 回転・軸角 |
| `Ray` / `Segment` / `Plane` / `Frustum` | 交差判定とカリング |
| `MathUtils` / `Easing` | 補間・イージング・角度ユーティリティ |
| `MathContract` | 契約違反 (長さ 0 の正規化など) の通報。`assert` で落とさず (0,0,0) を返して**通報**する |

## 物理エンジン

`Projects/Physics` は `Math` を公開依存とし、剛体の TOML 読み書きに toml++ を内部で使う。

| 追いたい処理 | 実装とテスト |
|---|---|
| コライダーの形状、三角形メッシュ、高さ場 | [Collision/Shapes](Projects/Physics/src/Collision/Shapes/) · [テスト](Projects/Tests/Physics/Auto/Collision/Shapes/) |
| 衝突候補の絞り込み、GJK・EPA、CCD | [Collision/BroadPhase](Projects/Physics/src/Collision/BroadPhase/) · [Collision/NarrowPhase](Projects/Physics/src/Collision/NarrowPhase/) · [テスト](Projects/Tests/Physics/Auto/Collision/) |
| Raycast、SphereCast、Overlap | [Queries](Projects/Physics/src/Queries/) · [テスト](Projects/Tests/Physics/Auto/Queries/) |
| 物理ステップ、登録、剛体の積分 | [World](Projects/Physics/src/World/) · [Dynamics](Projects/Physics/src/Dynamics/) |
| 接触応答、拘束、XPBD、布 | [Solver](Projects/Physics/src/Solver/) · [Constraints](Projects/Physics/src/Constraints/) · [Cloth](Projects/Physics/src/Cloth/) |
| 浮力・流れの領域、診断用ジオメトリ | [Volumes](Projects/Physics/src/Volumes/) · [Debug](Projects/Physics/src/Debug/) |
| Scene の剛体、コライダー、関節、接地、物理効果領域 | [Component 宣言](Projects/Engine/include/Engine/Scene/Components/Physics/) · [同期・更新システム](Projects/Engine/src/Scene/Systems/Physics/) |

上記の機能別フォルダは実装とテストの配置。スタンドアロンで使う C++ ヘッダーは [Physics の公開 include](Projects/Physics/include/Physics/) にあり、SDK からも `Physics/World/World.hpp` などのパスで読む。

| 機能 | 概要 |
|---|---|
| 衝突形状 | AABB / OBB / Sphere / Capsule / Cylinder / ConvexHull / TriangleMesh / HeightField |
| ブロードフェーズ | 二分 AABB BVH を保持し、変更した葉と祖先を refit。所属変更や品質劣化で再構築 |
| ワールド照会 | 専用 BVH で Raycast、球スイープ、オーバーラップの候補を絞る。三角形メッシュと HeightField は形状内部にも BVH を持つ |
| ナローフェーズ | GJK + EPA と形状別の判定。接触応答を `ContactCache` で warm start |
| CCD | `CCDSolver` の swept sphere と衝突時刻。`World` の剛体 CCD では球同士の進行を制限する |
| コンストレイント | Distance / Hinge / Spring / Rope / Chain / Fixed / Slider |
| ソルバー | 逐次インパルスによる剛体接触と、**XPBD** による関節・接触・姿勢追従・把持。布にも専用 XPBD ソルバーを持つ |
| `BodyHandle` / `ColliderHandle` | world の再構築を跨いで有効な独自ハンドル |
| `Layer` | レイヤー衝突行列。**「当たらない組」だけ**を宣言する |
| `PhysicsMaterial` (`.physmat`) | 摩擦・反発の合成規則と density からの質量算出 |
| `Volume` / `ColliderVolume` | 浮力・領域判定 |

---

## シーンとコンポーネント

GameObject の階層と型別の `ComponentArray` を使う。世代付き EntityID から sparse set で参照を引き、密側のチャンクを走査する。削除は末尾要素で穴を埋める。 [コンポーネント格納](Projects/Engine/include/Engine/Scene/Components/ComponentArray.hpp) · [一括処理](Docs/design/ecs-bulk-processing.md)

| クラス | 概要 |
|---|---|
| `Scene` / `SceneManager` | エンティティ管理・システム実行・シーン遷移 |
| `GameObject` | `AddComponent<T>` / `GetComponent<T>` |
| `Transform` | 位置・回転・スケール。親子階層とワールド行列キャッシュ |
| `SceneSerializer` | TOML (`.scene` / `.prefab`) の往復。各コンポーネントの `Reflect()` が唯一の真実 |
| `Script` / `ScriptComponent` | 内部の実行基盤。C# の公開コールバックは `Start` / `Update` / `FixedUpdate` / `LateUpdate` / `OnDestroy` など |
| `EntityRef` / `PrefabRef` / `Ref<T>` / `DataAssetRef` | エンティティ・プレハブ・コンポーネント・データアセットへの安全な参照 |
| `PrefabInstantiate` / `PrefabPool` | プレハブ生成と、解析済み TOML を取り置くプール |
| `MeshBuilder` / `ProceduralMeshComponent` | 実行時に頂点を組み立てる手続きメッシュ |
| `SocketAttach` | 骨・ノードへの追従取り付け |

### 主なコンポーネント

| 領域 | コンポーネント |
|---|---|
| 描画 | `MeshRenderer` / `SkinnedMeshRenderer` / `MaterialComponent` / `ProceduralMeshComponent` / `LODGroupComponent` / `DecalComponent` |
| カメラ | `CameraComponent` / `CameraRigComponents` |
| ライティング | `LightComponent` (Directional / Point / Spot / Area / Sphere / Tube) / `EnvironmentLightComponent` / `ReflectionProbeComponent` |
| 空・天候 | `SkyRenderer` / `SunMoonRenderer` / `VolumetricCloudComponent` / `WeatherComponent` / `PostProcessVolumeComponent` の Fog |
| ポストプロセス | `VolumeComponent` (グローバル) / `PostProcessVolumeComponent` (ローカル) |
| 物理 | `ColliderComponent` (8 形状) / `RigidBodyComponent` / `CharacterControllerComponent` / `ConstraintComponents` / `JointComponent` / `RagdollComponent` |
| アニメーション | `AnimatorComponent` / `BoneComponent` / `IKSolverComponent` / `MotionWarpComponent` / `SpringBoneComponent` / `SequencePlayerComponent` |
| エフェクト | `ParticleEmitter` (CPU / GPU) / `ParticleGpuSimulation` / `ParticleLightSelection` / `ParticleColorSpace` / `VFXComponent` / `VFXElement` / `VFXBeamComponent` / `VFXLineComponent` / `VFXScreenEffect` / `VFXAudioEnvelope` / `TrailComponent` / `MeshTrailComponent` / `ForceField` |
| 地形・水 | `TerrainComponent` / `TerrainGridComponent` / `WaterComponent` |
| ナビ・AI | `NavMeshAgent` / `NavMeshSurface` / `NavMeshModifier` / `NavMeshOffMeshLink` / `NavMeshPatrol` / `NavMeshSensor` / `BehaviorTreeComponent` |
| 音 | `AudioSourceComponent` / `AudioListenerComponent` / `AudioSpatialComponents` |
| UI | `UICanvas` / `UICanvasGroup` / `UIElement` / `UIRect` / `UIImage` / `UIText` / `UIButton` / `UIControls` / `UILayoutGroup` / `UIAnimator` |
| その他 | `LifetimeComponent` / `SplineComponents` / `PresentationComponents` |

### システムと実行順序

`SystemScheduler` が Phase ごとに実行する。各システムは `ComponentAccess` (読む / 書くコンポーネント) を申告し、**同じ Phase で衝突しないものは並列に走る**。`RunMode` で「編集中のみ」「Play 中のみ」も選別する。

| Phase | システム |
|---|---|
| `PreScript` | `TransformEditorPreview` / `NavMeshBakeSystem` |
| `Script` | `ScriptSystem`（C# の `Update`） |
| `PrePhysics` | `TransformPrePhysics` |
| `Physics` ※固定ステップ | `PhysicsSystem` / `FixedScriptSystem`（C# の `FixedUpdate`） |
| `PostPhysics` | `TransformPostPhysics` / `WaterSystem` |
| `Navigation` | `NavMeshSensorSystem` → `NavMeshPatrolSystem` → `NavigationSystem` / `BehaviorTreeSystem` |
| `LateScript` | `LateScriptSystem`（C# の `LateUpdate`） / `VFXSystem` / `VFXBeamSystem` / `VFXLineSystem` / `SequenceSystem` / `AudioSystem` / `UIAudioSystem` / `LightFlickerSystem` |
| `Cleanup` | `LifetimeSystem` / `FlushDestroyQueueSystem` |
| `LateUpdate` | `TransformLateUpdate` / `AnimatorSystem` / `IKSystem` / `SpringBoneSystem` / `RagdollSystem` / `ParticleSimulationSystem` / `RuntimeMeshSystem` / `LODSystem` / `WeatherSystem` / `UIAnimatorSystem` / `GameplayComponentSystems` (5 種) |

```mermaid
graph LR
    IN["Input 更新"]
    PRS["PreScript\nTransform (編集プレビュー)\nNavMeshBake"]
    SC["Script\nUpdate"]
    PRE["PrePhysics\nTransform (物理前同期)"]
    PH["Physics ※固定ステップ\nPhysicsSystem / FixedUpdate"]
    POST["PostPhysics\nTransform (書き戻し) / Water"]
    NV["Navigation\nSensor → Patrol → Agent\nBehaviorTree"]
    LS["LateScript\nLateUpdate / VFX\nSequence / Audio / LightFlicker"]
    CL["Cleanup\nLifetime / 破棄キュー"]
    LU["LateUpdate\nTransform / Animator / IK\nSpringBone / Ragdoll / Particle\nLOD / Weather / UIAnimator"]
    RE["Render\nRenderSystem → RenderGraph\nUISystem"]

    IN --> PRS --> SC --> PRE --> PH --> POST --> NV --> LS --> CL --> LU --> RE
```

`Physics` だけが固定ステップで、1 フレーム内に複数回回ることがある (上限は `maxCatchUp`)。`RenderSystem` / `UISystem` はスケジューラーではなく描画側から駆動する。

---

## スクリプティング

### C# ゲームコード

ゲームスクリプトの現行契約と利用方法は [C# 導入手順](Docs/csharp-start.md)、[作者向け API](Docs/design/csharp-authoring.md)、[C# 専用 gameplay 方針](Docs/design/csharp-only-gameplay.md)を参照。

| 機能 | 概要 |
|---|---|
| Script API | C# の `Script` / `Component` 基底と SDK 公開の Engine facade |
| ビルド・差し替え | Roslyn の生成・診断、`hostfxr` による .NET の起動、collectible `AssemblyLoadContext` による世代管理。検証を通った候補を適用 |
| データ | public field と `Setting` 等の schema を Inspector・保存・AI が共有 |
| DataAsset (`.fzdata`) | 複数 C# スクリプトで共有する調整値をアセット化 |

Engine 実装型を直接公開せず、SDK の C# facade と固定 bridge から機能を提供する。API の正本は配布 SDK と [`script.api.catalog`](Docs/csharp-start.md)である。

---

## アセットパイプライン

| 機能 | 概要 |
|---|---|
| `AssetDatabase` | `.meta` に持つ **GUID** でアセットを同定。改名・移動しても参照が切れない |
| `AssetManager` | モデル・テクスチャ・マテリアル・アニメーションのキャッシュ管理 |
| `ResourceManager` / `ResourcePool` | GPU リソース (`IBuffer` / `ITexture` / `IShader`) のプール管理 |
| `AssetFileWatcher` | ファイル変更を監視して自動再インポート・ホットリロード |
| `ModelImporter` / `FbxImportTool` | Assimp 経由で FBX を Model / Skeleton / AnimationClip / Material / Texture のサブアセットへ分解 |
| `ImportCacheStore` | 指紋による差分インポート (起動のたびに焼き直さない) |
| `Library/Baked` | ベイク済みバイナリの隔離置き場。ソースアセットと混ざらない |

**独自フォーマット**: `.fzasset` (汎用バイナリ) / `.mesh` / `.scene` / `.prefab` / `.mat` / `.tex` / `.terrain` / `.animcontroller` / `.anim` / `.skel` / `.mask` / `.physmat` / `.sequence` / `.synth` / `.fluid` / `速度場 PNG` / `.curve` / `.gradient` / `.ibl` / `.fzdata`

FBX をドラッグ & ドロップすると自動インポートし、`.mat` をドロップしてマテリアルを差し替え、Collider を自動フィットできる。

---

## アニメーション

| 機能 | 概要 |
|---|---|
| `Skeleton` / `AnimationClip` | ボーン階層とキーフレーム列 (位置・回転・スケール) |
| `AnimatorControllerAsset` (`.animcontroller`) | ノードベースのステートマシン。レイヤー・ブレンド・パラメーター |
| `AvatarMaskAsset` (`.mask`) | 部位マスク。上半身レイヤーでの抜刀などに使う |
| GPU スキニング | Compute シェーダーでボーン行列を適用 |
| IK | `IKSolverComponent` + `IKSystem`。Look-At / Foot IK / 任意チェーン |
| Motion Warping | `MotionWarpComponent` によるルートモーション補正 |
| 二次モーション | `SpringBoneComponent` の揺れもの、`RagdollComponent` の XPBD 関節体・部位制御 |
| `SequencePlayerComponent` (`.sequence`) | カットシーン / タイムライン再生 |
| 外部ポーズ | スクリプトから骨を直接並べる `externalPose` 経路 |

## ナビゲーションと AI

| 機能 | 概要 |
|---|---|
| NavMesh ベイク | 歩行面の格子サンプル、登坂角・障害物の判定、エージェント半径による侵食、三角形化と凸結合、portal 接続 |
| 経路探索 | A* でポリゴン列、Funnel で通路の折れ点を求め、局所回避と高さ照会で追従 |
| オフメッシュリンク | ジャンプ・梯子などの特殊接続 |
| 通行コスト調整 | `NavMeshModifierComponent` で領域ごとに変更 |
| パトロール / センサー | ウェイポイント巡回と視野・感知判定 |
| ビヘイビアツリー | `BehaviorTreeAsset` + `Blackboard`。エディターにノードエディターを持つ |
| 群集 | 近傍索引を使う steering、意思決定頻度の LOD、一括転送と共有姿勢 |

## 地形・水面・天候

| システム | 概要 |
|---|---|
| テレイン | ハイトマップ編集・レイヤーテクスチャのペイント・`HeightFieldCollider` の自動生成・タイル分割 (`TerrainGridComponent`) |
| 水面 | 水の種類 (Ocean / Lake / River / Flat) を `.mat` で切り替え。環境風で波が育ち、川は物体を押し流す。浮力・着水の波紋・コースティクス・SSR 反射 |
| 天候 | 降雨と濡れ表現、雲との連動。風は `ForceField` に統一してワールド解決する |

## VFX と流体

Fluid の数値計算は [Gas](Projects/Fluid/src/Gas/) と [Liquid](Projects/Fluid/src/Liquid/) に分かれる。噴出源・外力・障害物の評価は [Operators](Projects/Fluid/src/Operators/)、時間刻みは [Stepping](Projects/Fluid/src/Stepping/)、波と速度場の標本化は [Fields](Projects/Fluid/src/Fields/) を参照。GPU 実行とベイクは Engine が担当する。 [流体の設計](Docs/design/fluid-library.md)

| 機能 | 概要 |
|---|---|
| パーティクル | CPU / GPU 両対応。GPU 経路は**シミュレーションとソートを CS** で実行する |
| 見た目の分離 | 発光・6-way ライティング・フリップブック・歪みなどの表現は `.mat` の `[particle]` が正本 (34 項目) |
| ライティング | セルフシャドウ・点光源の自動選択・6-way マップ |
| 力場 | `ForceField` に統一 (風・渦・引力)。`channels` マスクで効く相手を選ぶ |
| 速度場 (`速度場 PNG`) | 32³ タイルの速度場を Texture3D として供給 |
| ビーム / ライン | `VFXBeamComponent` / `VFXLineComponent`。雷や斬撃を純関数で形作り、VS でカメラへ向ける |
| トレイル | `TrailComponent` (帯) / `MeshTrailComponent` (メッシュ残像) |
| 流体ベイク (`.fluid`) | 気体は格子ソルバー、液体は PBF。GPU ソルバーの結果をフリップブック / ボリュームへ焼く |
| フリップブック | モーションベクター付きのアトラス生成とミップ (DDS) 対応 |
| スクリーンエフェクト | `VFXScreenEffect` による全画面演出、`VFXAudioEnvelope` で音と同期 |

## オーディオ

| 機能 | 概要 |
|---|---|
| `XAudio2Device` | `IAudioDevice` 実装。3D サウンド再生とボイスプール |
| `AudioBus` | バス階層と音量の積。マスター / BGM / SE などを束ねる |
| `Synth` (`.synth`) | 手続き生成 SFX。エディターの SfxEditor で編集する |
| `AudioSpatialComponents` | 距離減衰・オクルージョン・リバーブゾーン |

## UI

| 機能 | 概要 |
|---|---|
| レイアウト | `UIRect` の anchor + pivot に統一。`UILayoutGroup` で自動整列 |
| 表示 | `UIImage` / `UIText` (リッチテキスト) / `UIButton` / `UIControls` (スライダー・トグル等) |
| 合成 | `UICanvasGroup` で不透明度・入力可否をまとめて切る |
| マテリアル | `UICommon.hlsli` を include するのが契約。パラメーターは `b2` |
| アニメーション | `UIAnimator` + `UIAnimatorSystem` |
| 入力 | `UIPointer` によるレイキャストとドラッグ & ドロップ |

---

## エディター

ImGui 製。主なパネルは以下のとおり。

| パネル | 概要 |
|---|---|
| Hierarchy | GameObject ツリーの表示・選択・作成・削除。`Add Object > Script Object` は必須コンポーネント宣言から一式を組み立てる |
| Inspector | 全コンポーネントの編集。カテゴリ別実装 (Animation / Core / Effects / Environment / Lighting / Material / Navigation / Physics / Rendering / TerrainWater / UI) + 複数選択の同時編集 |
| AssetBrowser | インポート・プレビュー・ドラッグ & ドロップ、C# スクリプトの制作、依存参照の確認 |
| Viewport | シーン / ゲームビュー・Gizmo 操作・ピッキング |
| AnimationGraph (+ Inspector) | ノードベースのアニメーションステートマシンエディター |
| AnimationMaskPreview | アバターマスクの骨単位プレビュー |
| BehaviorTree | ビヘイビアツリーエディター |
| VFXTimeline | VFX のタイムライン編集 (実シミュレーション直結) |
| Sequence | カットシーン / シーケンス編集 |
| FluidEditor / VolumeFlipbookBake | 流体レシピの編集と、ボリューム / フリップブックへのベイク |
| SfxEditor / SpriteEditor / IblBake | 手続き SFX・スプライトスライス・IBL ベイク |
| MapEditor | マップレイアウト編集 (オーバーレイ表示) |
| Navigation | NavMesh ベイク設定と可視化 |
| DependencyView / AssetAudit / AssetMaintenance | アセット依存関係の可視化、使っていない素材・重複・重いテクスチャ・LOD の無いモデルの検査、GUID 重複などの修復 |
| Console / BuildOutput | ログ表示と、`file:line` へジャンプできるビルド出力 |
| Analysis / StatusBar / UndoHistory / HotkeyEditor | プロファイル分析・ツールバー・Undo 履歴・キーバインド編集 |
| BuildSettings / ProjectSettings / AiSettings | ビルド・プロジェクト・AI 連携の設定 |
| Preview | メッシュ・マテリアル・アニメーションのプレビュー |

| 基盤 | 概要 |
|---|---|
| `EditorOperator` | エディターの「操作」を第一級オブジェクト化した登録簿。メニュー・ホットキー・コマンドパレット・検索・AI バスはすべてこの**投影** |
| `UndoStack` / `SceneDirtyTracker` | 任意操作の Undo / Redo と未保存変更の追跡 |
| `PlayModeController` | Play / Stop によるシーン状態のスナップショット復元 (`SceneSerializer` 往復) |
| `BuildPipeline` / `Compiler` / `ToolchainLocator` | アセットパッキングを含むゲームビルドと MSVC ツールチェーンの呼び出し |
| ManagedScriptRuntime | C# assembly の候補検証・実行・世代更新 |
| `ImGuiReflector` | `Reflect()` の宣言 (表示名・範囲・単位・節・表示条件を `FieldSpec` で添える) から Inspector UI を生成する。[設計](Docs/design/reflect-inspector.md) |
| ローカライズ | 鍵は英語原文。`"訳###原文"` 形式で日英を切り替える |

---

## AI 連携 (MCP)

エディターに **Named Pipe のコマンドバス**を立て、JSON プロトコルで状態取得と操作を外へ公開している。`Projects/EditorMcp` はそこへ繋ぐ TypeScript 製 **MCP サーバー** (`fbzz-editor-mcp`) で、Codex や Claude Code からエディターを操作できる。[Codex のセットアップ](Docs/conventions/codex.md)に MCP と編集フックの設定例がある。

| 領域 | 例 |
|---|---|
| アニメーションと AI | ステート・遷移・パラメーターの編集、ビヘイビアツリーと自動レイアウト |
| シーンと制作 | 階層の照会・編集、Operator 実行、材質・地形・流体の編集とベイク |
| C# スクリプト | 公開 API と型カタログ、managed ビルド要求、設定・参照の接続 |
| 検証 | Playtest、入力注入、スクリーンショット、画像比較、プロファイル |

読み取り専用ツールには `readOnlyHint` を付け、書き込みは権限モードで dry-run に落とせる。共通の編集操作は `EditorOperator` を通し、検証用には状態照会・入力注入・Playtest 実行などの API も提供する。

---

## GameHub と配布

### GameHub

Unity Hub に相当する Electron / React / TypeScript 製プロジェクト管理ランチャー。エディターとは独立したアプリケーションとして動く。

| 機能 | 概要 |
|---|---|
| `renderer.tsx` / `ui` | プロジェクト一覧・作成・設定画面の React UI |
| `main` | プロジェクト検証・サムネイル取得・エディター起動 (`EditorLauncher`) |
| テンプレート | プロジェクトテンプレートからの新規作成 |
| `ConfigStore` | C++ 版と互換性のある TOML 設定の永続化 |
| `preload` / `ipc` | Renderer と OS 権限を分離する安全な API 境界 |

### SDK publish とスタンドアロン

現行版は `SDK/0.10.0/`。Core / Graphics も公開ヘッダーと DLL を配布する。Development 構成では `include/Core/`・`include/Graphics/`、`lib/Development/FBZZCore.lib`・`FBZZGraphics.lib`、`bin/Development/FBZZCore.dll`・`FBZZGraphics.dll` に配置する。SDK 0.9.1 は GreenWare 用の旧版として保持する。

`.lib` は DLL のインポートライブラリ。実行時は Graphics / Core と必要なランタイム DLL を同梱する。SDK と利用側は同じ構成・共有 CRT を使う (Debug は `/MDd`、Development / Release は `/MD`)。

エンジンは**版ごとの SDK** として `SDK/<version>/` へ publish し、ゲームプロジェクトは CMake の IMPORTED package として参照する。VS Code タスクの `Distribution: Assemble` が、実行ファイル・`Library/Baked`・EngineAssets・DXC ランタイム (`dxcompiler` / `dxil`) を含むスタンドアロンパッケージを組み立てる。

Editor の通常起動も SDK を正本にする。VS Code の Build Editor は同構成の SDK を公開し、Build All も全体ビルドの成功後に公開する。VS Code と GameHub は `SDK/<version>/tools/<Config>/Editor/FBZZEditor.exe` を起動し、ゲーム DLL と EngineAssets も同じ SDK を参照する。更新と構成の契約は [共有 Engine SDK](Docs/design/shared-engine-sdk.md) を参照。

---

## サンプルゲーム

### 初期シーンと制作サンプル

| シーン | 内容 |
|---|---|
| [`Assets/Scenes/`](Assets/Scenes/) | `Main.scene` はカメラと方向光の最小構成。`Title.scene` / `Load.scene` / `Result.scene` に画面アセットを収録 |
| [`SurfaceExamples`](Assets/Samples/SurfaceExamples/) | 表面の作例シーンと画像確認用の Playtest |
| [`ParticleAuthoring`](Assets/Samples/ParticleAuthoring/) | パーティクル制作の作例シーン |

### GreenWare — SDK 0.9.1 の旧作

SDK 0.9.1 で制作した二刀の剣戟ボスアクション。C++ Script の原本とゲーム資産は[専用リポジトリ](https://github.com/HasegawaJin/GreenWare)に保持し、現行 SDK のゲーム例・互換性試験には含めない。

| 要素 | 内容 |
|---|---|
| 構成 | Title → ステージ選択 → ステージ → リザルトの 1 本道。評価とランクを持つ |
| ボス | 4 足歩行の「ポラリティ・コア」と、節を折って進める蛇型の「ポラリティ・サーペント」 |
| 戦闘 | 5 連撃・溜め斬り・ロックオン・ジャスト回避・ジャストパリィ。拍 (リズム) に乗ると手応えが返る |
| 演出 | 刀身が通った面を張る軌跡・当たりの一閃・ヒットストップ・部位破壊の増悪・ラグドール撃破 |
| 独立性 | `Assets/` `Src/` `ProjectSettings/` を持つ独立プロジェクト。設計文書は[専用リポジトリの `Assets/Docs/`](https://github.com/HasegawaJin/GreenWare/tree/main/Assets/Docs) |

プレイヤーモデル (MiniBot C) は Blender で自作し、専用リポジトリの `Tools/BlenderExport/` で LOD 3 段・54 骨・22 クリップを書き出している。

---

## ビルド方法

### 要件

| ツール | バージョン |
|---|---|
| OS | Windows 10 / 11 |
| Visual Studio | 同梱プリセットは Visual Studio 18 2026 / x64 |
| CMake | Visual Studio 18 2026 generator に対応する 4.2 以上 |
| Windows SDK | 同梱プリセットは 10.0.26100.0、DXC が必要 |
| Node.js | GameHub / EditorMcp をビルドする場合のみ |

### 手順

```powershell
git clone https://github.com/HasegawaJin/FBZZ_Engine.git
cd FBZZ_Engine
```

通常ビルドは構成プリセット `vs2026` を使い、ビルドプリセットで `debug`、`development`、`release` を選ぶ。生成先は `build/VisualStudio/`、実行ファイルの出力は `Binaries/<Config>/` で構成ごとに分かれる。カバレッジの計装ビルドは `coverage` を選ぶ。
VS Code なら `Ctrl+Shift+P` → `Tasks: Run Task` から `CMake: Build All (Debug)` などを実行すると、初回に自動で Configure される。再構成には `CMake: Configure (Visual Studio)` を使う。

Visual Studio で C++ をステップ実行するには、`build/VisualStudio/FBZZEngine.slnx` を開き、ツールバーで `Debug | x64` などの構成を選んで F5 を押す。既定の起動プロジェクト `Sandbox` がサンプルプロジェクトをエディターで開く。以前に別の起動プロジェクトを選んでいる場合は、ソリューション直下の `Sandbox` を右クリックして「スタートアップ プロジェクトに設定」を選ぶ。

エディターのソースは `Editor/FBZZEditor`、エンジンのソースは `Engine` と `Engine/Modules` にある。主要な C++ プロジェクトでは、`src` と `include` をディスク上と同じ階層で辿れる。テストは `Tests`、シェーダー生成などの補助ターゲットは `Build` にまとまっている。

シェーダーはエディターと CMake が自動収集し、`Assets/Shaders/compile_shaders.ps1` が include 依存を含む差分だけをコンパイルする。

人は VS Code / Visual Studio のタスク、AI は `Tools/AgentBuild.ps1` をビルドの入口にする。Visual Studio 環境の検出は `Tools/VsEnvironment.ps1` に集約している。ビルドは同時に 1 本だけ実行する。SDK は `FBZZSDK` ターゲットで公開する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Tools/AgentBuild.ps1 check <変更したC++ファイル>
powershell -NoProfile -ExecutionPolicy Bypass -File Tools/AgentBuild.ps1 build FBZZSDK
powershell -NoProfile -ExecutionPolicy Bypass -File Tools/AgentBuild.ps1 test -Filter 'GraphicsStandaloneTest|RenderSceneExtractorTest'
```

`check` はリンクせず変更単位をコンパイルする。起動中エディターの DLL と衝突しないため、通常の C++ 検証はここから始める。

`ThirdParty/` はすべてベンダー済み (FetchContent 不使用) なので、clone 直後にネットワークなしでビルドできる。

### VS 更新後に Configure が失敗する場合

`CMAKE_CXX_COMPILER` のフルパスがキャッシュに残るため、MSVC ツールセットを更新すると古いパスを参照して落ちる。VS Code CMake Tools の **Delete Cache and Reconfigure** で `build/VisualStudio/` のキャッシュを作り直す。

---

## テスト

GoogleTest / GoogleMock による自動テスト。規約は [`Docs/conventions/test.md`](Docs/conventions/test.md)。

### 構成

| 層 | 置き場所 | CTest 登録 | 判定 |
|---|---|---|---|
| **Auto** | `Projects/Tests/<Domain>/Auto/` | する | コードが自動判定 |
| **Manual** | `Projects/Tests/<Domain>/ManualTest/` | しない | 開発者が目で判定 (OS 状態を書き換えるため) |
| **Bench** | `Projects/Tests/Bench/` | しない | 絵を見て判定 (`FBZZTestBench.exe`) |

テスト対象は**自作した部分**に絞っている。数学・物理・メモリ・シリアライズはゼロから実装しており、壊れても目視では気づけないため。

| スイート | 対象 |
|---|---|
| `FBZZTestsMathAuto` | Vector3 / Quaternion / Matrix4 — 左手座標系の規約、合成順、投影の深度範囲 |
| `FBZZTestsPhysicsAuto` | GJK / EPA / Collider / AABB / BVH / XPBD |
| `FBZZTestsCoreAuto` | アロケーター 4 種 / Scheduler / TaskSystem / Signal / Logger / Time |
| `FBZZTestsGraphicsStandalone` | Engine をリンクしない Forward / Deferred 構成、描画入力の独立性、DX12 描画と CPU 読み戻し |
| `FBZZTestsEngineAuto` | RenderGraph / SceneSerializer / AssetDatabase / GUID / Transform / パーティクル・流体・フリップブックの各コーデックとソルバー / ラグドール |
| `FBZZTestsEditorAuto` | AI バスのプロトコル / import 指紋判定 / Undo / プレハブオーバーライド / 地形ブラシ / managed script completion |
| `FBZZTestsCoreManual` | Window / Cursor (OS 状態を書き換える) |

共通の土台は `FBZZTestKit`。数学型の近似比較マクロ、失敗メッセージ用の `PrintTo`、テスト名から決まる固定シード乱数、一時ディレクトリ、Logger の fake と mock を持つ。

### 検証記録 (2026-09-21)

Graphics 分割では関連 **369 テストが合格**。Fiber・スキニング・Light Probe GI・水面・粒子を GPU で確認した。FiberLifecycle は現行材質に合わせて基準を更新した後、**93 手順と 10 枚の完全一致**を確認している。これは対象を絞った検証であり、全スイート実行の件数ではない ([Graphics の記録](Docs/design/graphics-library.md)、[Fiber の記録](Docs/design/fiber-rendering.md))。

### 実行

VS Code から `Ctrl+Shift+P` → `Tasks: Run Task`：

| タスク | 内容 |
|---|---|
| `Tests: Build & Run Suite (Debug)` | スイートを選んでビルド → 実行 |
| `Tests: Shuffle Suite (Debug)` | 順序を混ぜて 10 回。実行順依存の炙り出し |
| `CMake: Build Tests (Debug)` | 全スイート + ベンチをビルド |
| `Tests: Coverage (Debug)` | 行 (C0) カバレッジ計測 |
| `Coverage: Branch + MC/DC (clang-cl)` | 分岐 (C1) / 条件・MC/DC (C2) カバレッジ計測 |
| `Bench: Build & Run (Debug)` | ビジュアル検証ベンチ |

```powershell
ctest --test-dir build/VisualStudio -C Debug --output-on-failure
ctest --test-dir build/VisualStudio -C Debug -R Physics          # 名前で絞る

# 実行順に依存したテストの炙り出し (定期的に回す)
.\build\VisualStudio\Binaries\Debug\Tests\FBZZTestsPhysicsAuto.exe --gtest_shuffle --gtest_repeat=10
```

デバッガーを付けるときは `F5` から `Physics — GJK / EPA / Collider / AABB / BVH / XPBD` 等を選ぶ (`--gtest_filter` を対話入力)。exe を直接起動した場合、結果のコンソールは**終了時に自動で閉じない**。文字サイズは画面の DPI に合わせて調整され、`FBZZ_CONSOLE_FONT_SIZE` で上書きできる。

### ビジュアル検証ベンチ

`FBZZTestBench.exe` は、数値では判定できない挙動を目で確かめる層。ImGui の 2D 直交ビューに物理をそのまま描く。

- **XPBD: 刻みと静止位置** — substep 2 / 8 / 32 を並走させ、静止位置が一致するか
- **XPBD: 関節の鎖** — 可動域で止まるか、トルク上限で力負けするか
- **GJK / EPA: 接触の法線と深さ** — 形状を動かしたときに法線が飛ばないか
- **BVH: 木の形と問い合わせ** — 枝刈りの効き具合 (総当たり件数を常時併記)
- **CCD / ConvexHull / Ragdoll** — 各シーンで挙動を確認

### カバレッジ

網羅基準ごとに 2 系統ある。**普段は C0 の方だけを回す。**

| | 計測 | 網羅基準 | ツールチェーン |
|---|---|---|---|
| **C0** | `Tools\Coverage\RunCoverage.ps1` | 命令網羅 | MSVC + OpenCppCoverage |
| **C1 / C2** | `Tools\Coverage\RunCoverageLLVM.ps1` | 分岐・条件網羅 + MC/DC | clang-cl + llvm-cov |

計測対象と除外条件は [テスト規約](Docs/conventions/test.md) と `Tools/Coverage/` の設定を参照する。Core / Graphics の物理分割でソースの配置が変わっているため、過去のカバレッジ値と比較するときは対象パスと分母を確認する。

#### C0 — 行カバレッジ (CI が回すのはこちら)

```powershell
winget install OpenCppCoverage.OpenCppCoverage
dotnet tool install -g dotnet-reportgenerator-globaltool   # HTML / バッジ / lcov 用 (任意)

.\Tools\Coverage\RunCoverage.ps1
```

| 出力 | 中身 |
|---|---|
| `Artifacts/Coverage/summary.md` | CI のしきい値判定が読む**正の数字** |
| `Artifacts/Coverage/report/index.html` | ReportGenerator の HTML。**履歴グラフ**付き |
| `Artifacts/Coverage/report/badge_*.svg` | README へ貼れるバッジ |
| `Artifacts/Coverage/report/lcov.info` | VS Code の Coverage Gutters が読む |
| `Artifacts/Coverage/html/index.html` | OpenCppCoverage 素の HTML (ReportGenerator 未導入時の保険) |

#### C1 / C2 — 分岐・条件・MC/DC

MSVC には分岐を数える機構が無いため、こちらだけ clang-cl でビルドし直す (`build/Coverage`、Ninja + clang-cl)。Visual Studio インストーラーの **「C++ Clang compiler for Windows」** が要る。

```powershell
# VS Code タスク "Coverage: Build (clang-cl)" でビルドしてから
.\Tools\Coverage\RunCoverageLLVM.ps1
```

clang は `&&` / `||` の**項ごと**に分岐リージョンを作るため、`branch` は判定単位 (C1) だけでなく条件単位 (C2) まで数えている。`mcdc` はさらに厳しく、「各条件が単独で結果を変える組み合わせを通ったか」を見る。

`ryanluker.vscode-coverage-gutters` を入れると、行番号の横に到達 / 未到達が色で出る (`Coverage Gutters: Watch`)。

### CI

[`.github/workflows/tests.yml`](.github/workflows/tests.yml) が `windows-latest` で configure → テスト exe のみビルド → `ctest` → カバレッジ計測 → PR コメント / ジョブサマリー / HTML レポートのアーティファクト添付までを行う。

リポジトリ変数 `FBZZ_COVERAGE_MIN` を設定すると、その値を下回った時点で CI が落ちる (未設定なら素通り)。

---

## ドキュメント

| ファイル | 内容 |
|---|---|
| [`Docs/`](Docs/README.md) | ドキュメント全体の索引 |
| [FBZZ Engine 内部仕様](Docs/design/engine-internal-spec.md) · [ランタイム最適化仕様](Docs/design/runtime-performance.md) | フレーム処理、所有権と同期、各最適化の適用条件と計測方法 |
| [`AGENTS.md`](AGENTS.md) | コーディング規約・アーキテクチャ方針・禁止パターン (人にも AI にも同じものを渡す) |
| [`CLAUDE.md`](CLAUDE.md) | Claude Code の作業手順 |
| [`Docs/conventions/`](Docs/conventions/) | ビルド時間・Git 運用・テストの規約 |
| [`Docs/design/`](Docs/design/) | 機能単位の設計文書 (ラグドール・オーディオ・シーケンス・流体ベイク・Blender パイプラインなど) |
| [GreenWare の専用リポジトリ](https://github.com/HasegawaJin/GreenWare/tree/main/Assets/Docs) | デモゲームの企画書と仕様 |
| [`LICENSE`](LICENSE) / [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md) | 本体のライセンスと、サードパーティの告知一覧 |

### 主な規約

- 数学・物理は自作 (GLM / Bullet / PhysX / Box2D 不使用)。ウィンドウ・入力は Win32 直 (GLFW 不使用)
- ヘッダーは `.hpp` + `#pragma once`。全ファイルに `@file` / `@brief` / `@author` / `@date` の 4 行ヘッダー
- `new` / `delete` の直接使用は禁止 (`make_unique` / `make_shared`)
- `throw` / `std::exception` は禁止。回復可能は `bool`、回復不可能は `assert()`
- コメントは Doxygen 形式で、契約・根拠・順序依存などコードから読み取れないことを書く。詳細は [コメント規約](Docs/conventions/comments.md)
- サードパーティは `ThirdParty/` へベンダーする (FetchContent 不使用)

---

## 使用ライブラリ

| ライブラリ | 用途 |
|---|---|
| DirectX 12 SDK | レンダリング API |
| DXC | シェーダーコンパイラー (SM 6.8 / DXIL) |
| Microsoft::WRL (ComPtr) | COM リソース RAII |
| XAudio2 | 3D オーディオ |
| Assimp | FBX / OBJ メッシュ・スケルタルデータ読み込み |
| ImGui | エディター UI |
| [ImPlot](https://github.com/epezent/implot) | Profiler・メモリ・描画時間の履歴グラフ (拡大 / 移動 / 値確認) |
| ImGuizmo | エディター Gizmo |
| ImNodes | ノードエディター (アニメーショングラフ / ビヘイビアツリー) |
| toml++ | シーン・設定のシリアライゼーション |
| stb_image | テクスチャ読み込み |
| stb_truetype / stb_rect_pack | フォントの実行時ラスタライズとアトラス配置 |
| DirectXTex | テクスチャ処理 (DDS / ミップ生成) |
| TinyEXR | HDR / EXR テクスチャ読み込み (IBL 用 HDRI) |
| GoogleTest / GoogleMock | 単体テスト |
| Electron / React (GameHub) | プロジェクトランチャー |
| Model Context Protocol SDK (EditorMcp) | AI エージェント連携 |

**使用していない**: GLM / GLFW / Bullet / PhysX / Box2D — 数学・物理・ウィンドウ管理は自作方針のため。

## 使用アセット

- 一部テレインテクスチャ: [ambientCG](https://ambientcg.com/) (CC0)
- 粒子画像: [Kenney Particle Pack](https://kenney.nl/assets/particle-pack) (CC0)
- 同梱フォント: Roboto・M PLUS 1p・Cinzel・Bungee Outline (SIL Open Font License 1.1)
- 新規プロジェクトのひな形のデバッグキャラクター・アニメーション: [Mixamo](https://www.mixamo.com/) (Adobe 無償ライセンス)

---

## ライセンス

**MIT License** — 詳細は [LICENSE](LICENSE) を参照。

適用範囲は、このリポジトリで自作したソースコード (`Projects/` `Assets/Shaders/` `CMake/` `Tools/` `Docs/`) とテスト用 JetFlame PNG fixture。GreenWare のソース・アセットは専用リポジトリ側のライセンスに従う。

`ThirdParty/` のベンダー済みライブラリと、上記「使用アセット」の外部アセットは対象外で、それぞれの提供元の条件に従う。一覧とライセンス全文は [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) にまとめてある (各ライブラリの `ThirdParty/<Name>/LICENSE` にも同じものを置いている)。

スタンドアロンパッケージを配るときは、`LICENSE` と `THIRD-PARTY-NOTICES.md` を必ず添えること。BSD-3-Clause と MIT はどちらもバイナリ配布時の告知同梱を条件にしている。
