# ビューごとのカリングを 1 回にまとめる

`Docs/design/math-simd.md` 段 4。今は描画パスが物体ループの中で 1 個ずつ境界を計算して錐台と比べており、同じビューで同じ物体を 2〜3 回判定している。これをビューごとに 1 回の «集める → 一括で判定する → 各パスが結果を引く» に直す。

## 1. 今の形

> **注記 (境界リファクタ フェーズ 4)**: この節は §2 の計測時点 (2026-09) の記述で、表の `IsMeshVisible` / `IsSkinnedVisible` と `ForwardPasses.cpp` などの行番号は GameObject を全走査していた旧経路のもの。呼び出し元が無くなっていたため、Engine から関数ごと削除した。§2 の計測結果と見送りの判断、§3 の設計は記録として残す。

| パス | 判定の入口 | ループ |
|------|-----------|--------|
| Forward (静的 / スキン) | `IsMeshVisible` / `IsSkinnedVisible` (`ForwardPasses.cpp:119, :173`) | `ctx.scene.GameObjects()` を全走査 |
| GBuffer (Deferred / Forward の前段) | `IsMeshVisible` (`DeferredPasses.cpp:138`) | 同上 |
| Deferred の半透明・Forward 専用・スキン | `DeferredPasses.cpp:412, :520, :578` | 同上 |
| Velocity | `VelocityPass.cpp:115, :163` | 同上 |
| 遮蔽カリング | 判定の後に `ComputeWorldBounds` をもう一度 (`ForwardPasses.cpp:281`, `DeferredPasses.cpp:163`) | ソート済みの列 |
| 影 | `ShadowCasterCollector::CollectStatic` / `CollectSkinned` がカスケードごとに `IntersectsSphere` (`ShadowCasterCollection.cpp`) | フレームに 1 回の収集 |

- 境界 (`ComputeWorldBounds`) は判定のたびに作り直している。`GetWorldMatrix` と sqrt 3 回。スキンは親をたどって `GetComponent<AnimatorComponent>` を引く
- 判定の回数: Deferred で約 2 回 (GBuffer か半透明 + Velocity)、Forward + 前段 GBuffer (AO / SSR / 接触影が有効なとき) で 3 回
- 境界の余白はどのパスも `ctx.cullingBoundsPadding` で同じ。Fiber だけ毛の長さぶん別の余白を足す
- 統計 (`stats.frustumCulled` ほか) は Forward + 前段 GBuffer で**二重に数えている** (Velocity は退避・復元しているが前段 GBuffer はしていない)。Analysis パネルと AI バスの «描いた数» がずれる

## 2. 先に測る (段 4-0)

平面判定そのものは段 3 で 1 個 1.6 ns になった。重いのは境界の再計算と `GetComponent` のほうだと見ているが、測っていない。**作り直す前に、今の判定にかかる時間を測る。**

- `IsMeshVisible` / `IsSkinnedVisible` の時間と呼び出し回数を `RenderViewInputs` に足し込み、`RenderStats` を経て AI バスの `profiler.snapshot` に出した。計時の費用 (`steady_clock` 2 回) は起動時に 1 度測って併記し、回数倍を差し引いて読んだ
- 場面: GreenWare の Stage_01〜03 を Play し、入力なしで 120 フレーム進めてから 30 フレームおきに 10 回 `profiler.snapshot` を取るシナリオを `--batch` で回した
- scenario の `bus` で `query` を投げたときの応答は報告 (`report.json` の `steps[].result`) に残るようにした (PlaytestRunner。これは残す)
- 計時のコードとシナリオは見送りと決めた後に外した。計時は 1 回 25 ns で判定そのものと同じくらいかかるため。測り直すときは上の手順で入れ直す
- **進む条件**: 合計がビューあたり 0.2 ms (60fps の 1 フレームの約 1%) 以上なら 4-2 へ進む。下回れば段 4 はここで止める

### 結果 (2026-09-19) — 見送り

`FBZZEditor.exe --batch` で 3 ステージを回した 10 回の平均 (Development / i7-14700F + RTX 4070)。正味 = 計時込みの値 − 回数 × 計時の費用 (25 ns)。

| ステージ | 判定の回数 / フレーム | 正味 / ビュー | 1 回あたり | 計時込みの最大 |
|---|---:|---:|---:|---:|
| Stage_01 | 152 | 0.0062 ms | 41 ns | 0.012 ms |
| Stage_02 | 647 | 0.0212 ms | 33 ns | 0.041 ms |
| Stage_03 | 22 | 0.0018 ms | 83 ns | 0.004 ms |

- 最も重い Stage_02 でも基準の約 1/10。**4-2 以降は行わない**。1 物体を 2〜3 回判定していても、1 回が 30〜80 ns なので合計は描画 CPU 時間 (Stage_02 で約 18 ms) の 0.1% 程度にしかならない
- Stage_03 は描画対象 1051 のうち `IsMeshVisible` / `IsSkinnedVisible` を通るのが 22 回だけ。残りは地形・Fiber・パーティクルなど別の入口で判定している
- 統計の二重計上 (§1) は 4-2 とは切り離して直した (`c9ab285a`)。前段 GBuffer と地形の前段が `CullStatsRollback` で加算を打ち消す。Stage_02 を Forward+ で回し、候補数・錐台・可視の数が Deferred+ と一致することを確かめた
- 物体数が 1 桁増えるステージを作るときは、§2 の手順で測り直す

## 3. 決めたこと (段 4-2)

### 3.1 どこで判定するか

`RenderSystem()` が `pipeline.Execute(passCtx, …)` を呼ぶ直前 (`RenderSystem.cpp` の錐台を `passCtx` へ入れた後) に、ビューごとのカリング `CullView(passCtx)` を 1 回呼ぶ。

- RenderGraph のパスにはしない。GPU リソースを読み書きしないパスは依存が無いとして捨てられうる (`render-graph.md`)。カリングはパスの前提を作る CPU の準備で、錐台や距離の設定と同じ層に置く
- `FBZZ_PROFILE_SCOPE("RenderSystem::CullView")` で囲み、Profiler に出す
- LOD (`lodVisible`) と Animator の骨はこの時点で更新済み (どちらも描画より前の Phase)

### 3.2 何を持つか

```
ViewCullResult  (ビューごと、EntityID.index で引く)
  sphere : Vector4   xyz = 中心、w = 半径 (余白込み)。w <= 0 は境界なし
  state  : uint8     Visible / NoBounds / Distance / SmallObject / Frustum / NotGathered
  generation         EntityID.generation。一致しなければ «集めていない» 扱い
```

- 集める: `GameObjects()` を 1 回走査し、`MeshRenderer` か `SkinnedMeshRenderer` を持つものだけ境界を作って詰める
- 判定: 錐台は `Frustum::IntersectsSpheres` で一括。距離と極小は今の `TestBoundsVisible` と同じ式・同じ優先順 (距離 → 極小 → 錐台) で理由を 1 つに決める
- 配列は `ViewRenderTargets` に置き、フレームをまたいで容量を使い回す (ビューをまたぐ状態を static に置かない。毎フレーム作り直す束には置けない)

### 3.3 パスからの引き方

- `IsMeshVisible` / `IsSkinnedVisible` の中身を «結果を引く» に替える。呼び出し側のループは変えない
- 結果が無いとき (`NotGathered`: 集めた後に生まれた物体・世代違い・結果を持たない派生コンテキスト) は今までどおりその場で計算する。挙動は変えず、落ちない
- 遮蔽カリング前の `ComputeWorldBounds` もキャッシュした境界を使う
- 統計は `CullView` が 1 回だけ数え、各パスの加算はやめる。**二重計上が直るので、Forward + 前段 GBuffer の構成では表示される «カリング数» が約半分に変わる** (正しい値へ)

### 3.4 影 (段 4-3)

- キャスターの収集でもキャッシュした境界を使う (同じ余白)
- カスケード・Spot/Point の各錐台について `IntersectsSpheres` を 1 回ずつ呼び、ビットを立てて `cascadeMask` / `punctualMask` を作る。テクセル大きさの判定は今の関数のまま
- スキンのサブメッシュごとの再判定 (`ShadowCasterCollection.cpp` の `ShadowCasterCollector::Collect`) は対象外 (サブメッシュ単位の境界はキャッシュしない)

## 4. 正しさの確かめ方

- **判定の結果は 1 物体も変わらない**。境界は同じ関数・同じ余白で作り、錐台の一括判定は単体版と一致する (`ScalarParityTests.BatchedSphereCullingMatchesOneByOne`)。したがって Playtest の基準画像は画素単位で一致しなければならない
- Debug ビルドでは引いた結果とその場で計算した結果を突き合わせ、ずれたら物体名つきで報告する
- 統計の数だけは変わる (§3.3)。二重計上は 4-0 の後に単独で直した (§2 結果)

## 5. 段取り

| 段 | 内容 | 確かめ方 |
|----|------|---------|
| 4-0 | 判定にかかる時間を測る (挙動は変えない) | §2 の場面で数字を取り、進むか決める |
| 4-2 | `CullView` とキャッシュ。カメラ用のパスと遮蔽カリングが結果を引く。統計の二重計上も直る | 基準画像が一致・§2 の手順で 4-0 と比べる |
| 4-3 | 影の収集がキャッシュした境界と一括判定を使う | 同上 (影の基準画像を含む) |

## 6. やらないこと (今は)

- Fiber (余白が違う)・パーティクル (エミッターの境界)・地形と水 (チャンクの AABB): 入口も境界の出どころも別
- 境界をビューをまたいで共有する (Scene View と Game View で同じ物体の境界は同じ): 効くが、フレームの印で無効化する仕組みが要る。4-2 の数字を見てから
- 集める処理の並列化・GPU カリング

## 7. 広域地形の遮蔽（2026-11-07）

上記は 2026-09-19 時点の境界キャッシュ改修の判断。現在の地形・Fiber・水・大量配置の遮蔽への接続は [共通遮蔽契約](occlusion-culling.md) に従う。4-2 の Scene 境界キャッシュ全体を再開する変更ではなく、既存の個別入力にビュー単位の遮蔽深度を供給する。

## 8. 広域マップの遠クリップ

Scene View と新規ゲームカメラの遠クリップの既定値は 24,000 m。ゲームカメラの Inspector では 100,000 m まで調整でき、保存済みの `farZ` はシーン読み込み時に採用する。8.192 km 四方の対角は約 11.6 km で、既定値にはマップ外から俯瞰する余裕も含む。

カメラ視点のカリングは Reversed-Z の VP から遠平面を直接取り出す。通常 Z でほぼ等しい行同士を引くと、Near に対して Far が大きい場合に境界がずれる。遠平面の係数が小さくても単位法線へ正規化し、球や AABB をワールド単位で判定する。

## 9. ゲームカメラのカリングを上から確かめる（2026-12-11）

Scene View の Overlays にある「Game Camera Culling」（オペレーター `render.scene_view_game_camera_culling`）を有効にすると、Scene View は自分の視点で描いたまま、カリングだけをゲームカメラから見て行う。`RenderSystemOptions::cullingCamera` にゲームカメラを渡し、RenderSystem はビューの組み立てで判定ビューをそのカメラから作る。

**規則と判定ビュー（2026-12-11）**: 見えるか（視錐台・CPU/GPU の遮蔽）は判定ビュー、見え方（LOD・距離・極小物・描画の行列）は描くカメラで決める。判定ビュー `RenderCullingView`（`RenderCullingState::cullingView`）は `MakeRenderCullingView` がビューごとに 1 回だけ組み立て、別カメラを読むのはこの関数だけにする。判定ビューは判定のカメラ・`viewProjection`（遮蔽深度と Hi-Z を作る行列。Hi-Z を読む判定もすべてこれで投影する）・`frustum`・判定のカメラの位置と向き・近クリップ・`terrainOccluders` を持つ。通常のビューでは描くカメラ（TAA ジッター込み）から、Game Camera Culling ではゲームカメラ（ジッターなし）から作る。パス・Features・Engine の抽出は判定ビューの値を読むだけで、別カメラかどうかで分岐しない（AgentLint `occlusion-camera-outside-assembly`）。

- 視錐台: 判定ビューの `frustum`（ゲームカメラの VP から作る）。通常メッシュ・スキン・Fiber・地形・水・粒子・Engine の抽出（スキニング・材質の要求）・InstancedMesh・メッシュレットの平面・GPU の視錐台判定がすべてこれを使う。
- 遮蔽: CPU の遮蔽深度（`OcclusionCuller::Reset` と遮蔽物の登録）と、GPU の遮蔽深度・Hi-Z を、判定ビューのカメラとジッターで作る。別カメラにはジッターを掛けない（画面に描かないので、掛けると判定だけがフレームごとに揺れる）。遮蔽深度の解像度は Scene View のまま。
- 地形の遮蔽は描くカメラの視点で組んであるので、別カメラの判定ビューは `terrainOccluders = false` になり、地形を遮蔽物に載せない。
- Hi-Z を読む判定（通常メッシュの `MeshOcclusionCull`・InstancedMesh の GPU 判定・Mesh Shader のクラスター）は、判定ビューの `viewProjection` で候補を投影する。クラスターの定数は、見えるかの行列（`cullViewProjection`、256 バイト目から 64 バイト）と、細かさの選択に使う描くカメラの行列（`clusterClipRows`）を分けて持つ。このため別カメラのときもクラスター経路を本番と同じに使う。影のパスでは見えるかの行列は光源の行列。
- 遮蔽の判定そのものは、同じ Overlays の「Occlusion Culling」(`sceneViewOcclusionCulling`、既定 OFF) が有効なときだけ行う。無効なら Game Camera Culling でも視錐台だけが切り替わり、Stats の Occlusion 行は Off になる。
- 距離カリングと極小物カリングは Scene View のカメラのまま。
- Scene View のカメラアイコンの錐台は、この切り替えの間だけ遠平面を 10 m で打ち切らずに描く。

## 10. 通常メッシュの視錐台を GPU でも判定する（比較用、2026-12-11）

§6 では GPU カリングを見送った。CPU の判定は 1 物体 30〜80 ns で、GPU へ移しても得るものが小さいと見たため。それを数字で確かめられるよう、遮蔽の GPU 判定に回る通常メッシュに限って、視錐台も GPU で判定できる切り替えを足した。既定は CPU のまま。

- 切り替え: エディターの Overlays と Debug メニューの「GPU Frustum Culling」(オペレーター `render.gpu_frustum_culling`)。`RenderSystemOptions::gpuFrustumCulling` から `RenderCullingState::gpuFrustumCulling` へ渡し、Scene View と Game View の両方に効く。
- 対象: `CullOccludedMeshes` の候補になる通常メッシュだけ。GPU の遮蔽判定が動かないビュー (カメラの遮蔽カリングが無効、ワイヤーフレーム、GPU 駆動でない描画方式)、スキン、候補に入らない材質は、有効でも CPU で判定する。GPU インスタンシングの描画は以前から `GpuInstanceCull` が GPU で判定している。
- 候補集め: `CollectMeshOcclusionCandidates` は視錐台を見ず、距離と極小物だけで落とす。候補は視錐台の外の物も含むので、CPU で判定するときより増える。
- シェーダー: `MeshOcclusionCull.cs.hlsl` は CPU の `Frustum::IntersectsSphere` と同じ 6 平面 (`WriteFrustumPlanes`) と同じ式で判定し、外なら Hi-Z を読まずに `instanceCount` を 0 にする。ビュー定数に平面とフラグ (`MESH_CULL_FRUSTUM` / `MESH_CULL_OCCLUSION`) を足し、176 バイトになった。
- 描画パス: `CullsFrustumOnGpu` が真の物 (項目がすべて GPU の判定結果を持つ物) だけ、`IsRenderObjectVisible` の `gpuFrustum` を立てて CPU では視錐台で落とさない。統計の見積もりのための CPU の判定は残る。視錐台の外の物も間接描画の呼び出しは出す (`instanceCount` が 0)。
- 比べ方: Stats の「Mesh cull CPU / GPU」に、`CullOccludedMeshes` パスの CPU 時間と GPU 時間を並べる。物体数を変えた計測は、検証用プロジェクト EngineTestProject の `Tests/Playtests/GpuFrustumBench.playtest.json` で行う。止まったカメラの周りに 4 m おきに箱を N 個並べたシーン (`Assets/Scenes/Bench/PF_FrustumBench_<N>.scene`) を開き、CPU と GPU を 2 回ずつ交互に切り替えて、パスの時間と Game View の画像を集める。

## 11. GPU で判定した配置物の統計（2026-12-12）

InstancedMesh の GPU カリング（`InstanceLodCull.cs.hlsl`・Mesh Shader）は個体ごとに視錐台で判定していたが、Stats では候補をすべて「GPU visibility unknown」に入れ、Triangles / Vertices は配置の総数 × 全 LOD で数えていた。そのため画面外の個体まで描いているように見えた。CPU へ可視数を読み戻さない方針（[instanced-mesh.md](instanced-mesh.md)）は保ったまま、次のように数える。

- 要求の旗: `RenderSystemOptions::cullingStatsRequested` から `RenderCullingState::cullingStatsRequested` へ渡す。エディターは Stats の表示中（`showStats`）に Scene View と Game View で立てる。旗が立っていないフレームは CPU で数え直さず、追加の費用は 0。
- 見積もり: 旗が立っているフレームだけ、GPU で判定したセットを `InstanceCpuSelector::Count` で数え直す。描画の CPU 選別（`Select`）と同じ `AcceptPlacement` を通るので規則は 1 か所。錐台は判定ビュー、遮蔽は GPU の Dispatch と同じ CPU 深度。植生の区画と境界階層の枝でまとめて外せる分はまとめて数える。
- 欄の意味は §10 と同じ: 除外数（Frustum・Occlusion・Distance・Small）に CPU の見積もりが入る。見積もった候補の数を `gpuVisibilityEstimatedObjects` に出し、Stats は「Frustum (CPU + est.)」と表示する。§10 の通常メッシュの見積もりも同じ欄で数える。Hi-Z の遮蔽は CPU で見積もれないので、視錐台などを通った数を `gpuVisibilityUnknownObjects` に残す。
- 三角形数: 間接描画の `instanceCount` は GPU が書く個数の上限（配置の総数）なので掛けない。見積もった LOD ごとの個数 × 部品の三角形数・頂点数で足す。見積もりが無ければ足さず、`gpuDeterminedDrawCalls` に数える（Stats は「Triangles (known)」と「GPU-sized draws」）。影の間接描画も個数を掛けない（影は見積もらないので、三角形数へ足さない）。Hi-Z を使うセットの三角形数は、隠れているかもしれない個体を含む上限になる。
- 通常のメッシュの束（`InstanceBatcher` が 64 個以上の静的メッシュ・32 個以上の変形メッシュを GPU で視錐台の外を省く間接描画で出す経路）も同じ規則で数える（2026-12-12）。間接描画の個数は束の候補の数で掛けず、旗が立っているフレームだけ束の境界球を GPU の選別（`GpuDeformedInstanceCull.cs.hlsl` の 6 平面と球の判定）と同じ `Frustum::IntersectsSphere` で数えた個数 × 三角形数で足す。旗が立っていなければ `gpuDeterminedDrawCalls` に数える。影の束は見積もらない。集計は配置物と同じ `AccumulateGpuSizedDrawStats`（`RenderPassOutputs.hpp`）。除外数（Frustum）の見積もりは、以前から描画パスの `IsRenderObjectVisible` が物体ごとに数えている。
- 判定ビューの錐台が無い（nullopt）ビューは、配置物も視錐台で落とさない（ビュー入力の `counts[3]` を 0 にする）。錐台はビューの組み立てで作った判定ビューの 1 つだけを使い、パスで作り直さない。
