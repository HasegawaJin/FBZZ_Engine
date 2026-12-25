<!-- @file    collider-visualization.md -->
<!-- @brief   当たり判定の表示・接触点の表示・当たらない理由の診断が、物理と同じ形と規則を使う契約。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-12-23 -->

# 当たり判定の表示

Scene View の **Overlays → 当たり判定の形** から操作する。「当たらない」の原因が、形・位置・レイヤー・区分のどれにあるかを、線を見て分けられることを目的にする。

## 物理と同じ形・同じ姿勢で描く

- 線は `physics::Collider` の実体から作る。コンポーネントの設定値から形を組み直さない。設定値から描くと、構築に失敗した形や古い形も正しく見えてしまう。
- 停止中は `PhysicsSystem` が形を作らないので、`SyncRenderSceneState` が描画の前に同期する。描画パスは読むだけにする。
- コライダーがどの剛体に属するかは `FindColliderBodyOwner` が唯一の正本。物理への登録、接触の通知、布の接触、表示が同じ関数を使う。
- 祖先の剛体に付けたコライダー (`attachToParentBody`) は、その剛体の向きになる。物理は剛体の回転だけで当たりを動かすため、自分の Transform の向きで描くと、見えている形と当たる形がずれる。
- 非アクティブな物、無効なコライダー、実体の無いコライダーは描かない。

## 線の作り方

`physics::BuildColliderDebugGeometry` が輪郭と面の線を分けて返す。輪郭は濃く、面は薄く描く。

| 形 | 輪郭 | 面 |
|---|---|---|
| 箱・球・カプセル・円柱 | 全ての線。長さが 0 の部分は省く (半長 0 のカプセルは球になる) | なし |
| 凸包 | 向きの違う面の境目だけ。同じ平面を分ける対角線は出さない | なし |
| 三角形メッシュ | 折れ曲がった辺と、片側にしか面が無い辺 | 視点の近くの三角形。遠くの短い線は省く |
| 地形 | なし | 格子。間隔は視点からの距離に合わせて粗くする。近くは衝突の三角形そのもの |
| 車輪 | 最も縮んだ位置の円柱、最も伸びた位置の円柱 (薄い)、その間を結ぶ線 | なし |

メッシュと地形を BVH の箱で代用しない。箱は探索のための範囲で、当たる形ではない。以前は線の数が上限を超えると遠い側から箱に置き換わり、さらに超えると消えていた。今は視点からの距離で細かさを決めるので、広い地形でも途中で切れない。

画面の外の物と、1 画素ほどにしか見えない物は、線を作る前に省く。

三角形メッシュと地形の線は 1 個で 1 万本を超える。形と視点が変わらない間は `physics::ColliderDebugGeometryCache` が前のフレームの線を返す。257×257 の地形 1 枚で、作り直しの 0.5 ms が 0.003 ms になる (Linux、`-O2` での計測)。

- 形が変わったかは `GetShapeRevision()` で見る。形か姿勢を書き換える処理は、必ずこの番号を進める。
- 使い回す線は `SceneRenderState::ColliderLines()` が持つ。描画パスは作り直されることがあるので、パスには持たせない。
- コライダーは寿命の弱参照で見分ける。アドレスだけで見分けると、同じ場所に作られた別の形の線を返してしまう。
- 箱や球は線が少なく、調べるより作る方が安いので対象にしない。

## 奥と手前

線はシーンの深度を読み、物に隠れた部分を薄くする。破線にはしない。破線は短い線ほど角が欠け、形が分からなくなる。`DebugDraw::SetOcclusion` を呼んだパスだけがこの描き方になり、`BeginFrame` で元へ戻る。

## 区分

色はシミュレーションでの扱われ方で決める。上から順に調べ、最初に当てはまった区分になる。色の正本は `Engine/Rendering/ColliderDebugFilter.hpp` で、メニューの凡例も同じ値を読む。

| 区分 | 色 | 意味 |
|---|---|---|
| トリガー | 紫 | 重なりを調べるだけで、ぶつからない |
| キャラクター | 赤 | CharacterController が動かす |
| 動かない | 緑 | 剛体が無いか、静的な剛体 |
| 休止中 | 黄土 | 止まって計算を休んでいる剛体 |
| 動いている | 黄 | 計算中の剛体 |

車輪とサスペンションは水色で描く。選択した物とその子は明るくする。

形 (箱・球・カプセル / 凸包 / 三角形メッシュ / 地形 / 車輪) でも絞り込める。扱われ方と形の両方が有効な物だけを描く。隠している種類の数をメニューに出すのは、「線が無い = コライダーが無い」と読み違えないためである。「選択した物だけ」は、選択した物とその子に限る。

「地形だけ」「車輪だけ」は、コライダー全体を出していないときに、それだけを出す項目。コライダー全体を出している間は同じ線になるので、選べない状態で示す。

## 接触点

Scene View の **Overlays → 物理 → 接触点** は、物理が最後の計算で解決した接触点 (`World::GetContacts()`) を描く。

| 見え方 | 意味 |
|---|---|
| × 印 | 接触点。面に沿った向きで描く |
| 矢印 | 押し返す向き。2 番目の物から 1 番目の物へ向く |
| 赤い線 | 食い込んでいる深さ |
| 紫 | 片方がトリガー。重なりを知らせるだけで、押し返さない |

休止した物と動かない物の組は物理が判定を省くので、接触点も出ない。衝突イベントは組ごとに 1 点しか持たないため、表示には使わない。箱を床に置いたときの 4 点が 1 点に見えてしまう。

接触点が指す剛体とコライダーは、描く時点で消えていることがある。パスは位置や向きの値だけを読み、ポインターの先に触れない。

## 当たらない理由を調べる

物を 2 つ選ぶと、Inspector に「この 2 つの当たり判定」が出る。編集中でも Play 中でも使える。

`scene::DiagnoseCollision` が、選んだ物と子のコライダーから、いちばん当たりに近い組を 1 つ選んで答える。上から順に調べ、最初に当てはまったものが理由になる。

| 理由 | 直し方 |
|---|---|
| コライダーが無い・非アクティブ・無効・形を作れない | その物のコライダーを直す。どちらの物かも出す |
| レイヤーが互いにぶつからない設定 | レイヤーか、プロジェクト設定のレイヤー衝突表を変える |
| 同じ剛体に属している | 片方に別の剛体を付ける |
| どちらも動かない | 動かしたい方に、静的でない剛体を付ける |
| 判定の無い形の組 (三角形メッシュ・地形どうし) | 動く方を、凸包か単純な形にする |
| 離れている・近いが触れていない | 形がモデルより小さくないか、線を出して見比べる |
| トリガーと重なっている | ぶつけたいなら「トリガーにする」をオフにする |

理由とは別に、1 回の計算で形の厚みより大きく動く物には、すり抜ける恐れを出す。

規則を診断の側に写して持たない。位置を見る前に外す規則は `physics::FilterCollisionPair`、判定できる形の組は `PhysicsSolver::HasPairTest`、触れているかは `PhysicsSolver::NarrowPhase` を、物理と診断の両方が使う。写しを持つと、物理を直したときに診断だけが古い答えを返す。

床の上で休止した物は、物理が判定を省いていても「触れている」と答える。「判定しない」と答えると、壊れているように読めるためである。

## 保存と操作

- 表示の切り替えと絞り込みは、エディターの設定 (`[debug]`、`[debug.collider_filter]`) に個人ごとに保存する。
- Operator は `render.show_colliders`、`render.collider_*`、`render.show_contacts`。まとめて変えるときは `viewport.overlays.configure` を使う。当たらない理由は `physics.explain_collision` で調べる。
- Game View と配布物には出さない。`StripForGameView` は表示の切り替えだけを消し、絞り込みは描き方の設定なので残す。

## 検証

- 形ごとの線: [ColliderDebugGeometryTests.cpp](../../Projects/Tests/Physics/Auto/Debug/ColliderDebugGeometryTests.cpp)
- 線の使い回しと作り直し: [ColliderDebugGeometryCacheTests.cpp](../../Projects/Tests/Physics/Auto/Debug/ColliderDebugGeometryCacheTests.cpp)
- 組を外す規則・判定できる形の組・接触点の数: [PairFilterTests.cpp](../../Projects/Tests/Physics/Auto/Collision/BroadPhase/PairFilterTests.cpp)
- 当たらない理由: [CollisionDiagnosisTests.cpp](../../Projects/Tests/Engine/Auto/Scene/Systems/Physics/CollisionDiagnosisTests.cpp)、理由の説明: [CollisionCheckTests.cpp](../../Projects/Tests/Editor/Auto/Diagnostics/CollisionCheckTests.cpp)
- 属する剛体と向き: [ColliderSyncTests.cpp](../../Projects/Tests/Engine/Auto/Scene/Systems/Physics/ColliderSyncTests.cpp)
- 絞り込みの既定と Game View での扱い: [RenderSettingsTests.cpp](../../Projects/Tests/Engine/Auto/Rendering/Pipeline/RenderSettingsTests.cpp)
- 項目の登録漏れと絞り込みの数: [SceneOverlayCatalogTests.cpp](../../Projects/Tests/Editor/Auto/Op/SceneOverlayCatalogTests.cpp)
