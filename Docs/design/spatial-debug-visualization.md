# Spatial debug visualization

Scene View の **Overlays → Spatial Visualization**、または **Debug** メニューの Physics Broadphase から操作する。起動時は無効。

| 表示内容 | 描くもの |
|---|---|
| BVH hierarchy | 実際の衝突 broadphase の二分BVHのノード境界 |
| Broadphase proxy bounds | broadphase proxy の境界 |
| Observed candidate pairs | NarrowPhase 前に受理された候補ペアを結ぶ線 |

候補ペアは接触確定ではない。World の空間クエリ木、三角形メッシュ内のBVH、単なる collider gizmo と区別する。内部ノードに STATIC / DYNAMIC 分割を捏造しない。proxy の色は実際の static 状態から決まる。

## 操作と取得できない状態

- 階層、proxy 境界、候補ペアを個別に指定する。階層の深さ範囲は 0–64。描画コマンドの上限は 1–4096 で、有効にした内容すべてが同じ上限を共有する。
- 選択対象のみ、深度テストも指定できる。複数選択時は先頭の有効なEntity、複数Collider時は同期順の最初の有効Colliderを使う。
- Playの実ステップ後に取得する。Pause中の値は最後に完了したステップのもので、表示に sequence を示す。sleep等で照会が省略された場合は候補を未取得と表示し、前の候補を再利用しない。
- 上限、選択検索の打ち切り、Scene不一致は状態欄に表示する。検索の打ち切りを「対象なし」と説明しない。

階層は灰、proxy は静的青／動的橙、候補ペア線は黄。探索／除外ノードの状態は取得していない。

公開Operatorは `render.set_spatial_debug`、読み取りは `render.get_spatial_debug`。設定フィールドは `enabled`、`hierarchy`、`proxy_bounds`、`candidate_pairs`、`min_depth`、`max_depth`、`max_draw_commands`、`selected_only`、`depth_test`。読み取り結果には設定、状態文字列 (`status`)、前回のScene View描画コマンド数 (`draw_commands`)、runtime状態が含まれる。これはEditorの一時診断設定であり、Scene / Materialへ保存しない。

## 所有権と寿命

`Physics/World` の診断setter/getterは物理所有スレッド専用。Editorは呼ばない。`PhysicsSystem` のthread-safeなbridgeが要求を集約し、EndSceneSync後にEntity世代と現存ColliderHandleを解決してStep前へ渡す。Step後の値だけを要求revisionとScene寿命を再検証して公開する。World epochはWorld再生成後の同じhandle値と区別する。

Play停止、Scene寿命変更、Editor終了で公開値を無効化し、古い処理からの再公開も拒否する。snapshotにはScene、Collider、Body、木の所有者へのポインタを含めない。保持した古いsnapshot自体は値として安全だが、新しいScene表示には使わない。

UIはsnapshotから `ScriptDebugDrawCommand` の値だけを生成し、Scene View固有のspanとして同期RenderSystemへ渡す。既存DebugDrawのcapture/replayを使い、Script GizmosをOFFにしても診断表示は有効にできる。共有Sceneスクリプトキューへ積まず、Game Viewにも流さない。

## 計算量と性能測定

OFF時は診断木の追加走査、bounds照会、全件コピー、snapshot確保を行わない。要求の有効フラグと同一性の確認だけが残る。

node／proxy／pairの出力を各4096以下に制限し、各走査の検査数もそれぞれ65536までとする。World側の選択探索とhandle解決も別々に65536まで。全体を無制限に走査してから先頭だけをコピーする設計ではない。打ち切り時は部分snapshotとして明示する。pair数が大きいシーンでも診断のためだけに全候補を複製しない。本番候補配列自体のサイズは既存アルゴリズムのもの。

ON時はsnapshot作成、mutex／共有所有、線の構築とGPU描画の追加コストがある。性能測定時はOFFにする。デバッグ表示の件数が少ないことを本番性能改善の証拠にしない。

## 検証境界

Physicsテストは無効時の追加AABB読取りなし、BVH／brute-force／sleep、上限、削除とID再利用、World再生成を扱う。Engine bridgeとEditorのテストは所有境界、要求変更、有限bounds、複合表示上限、OFFを扱う。実描画の成否は別に確認する。
