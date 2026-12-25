<!-- @file    EditorDirectApi.md
@brief   画面表示に依存しないエディター操作の共通契約。
@author  Hasegawa Jin
@date    2026-11-04 -->
# Editor の直接 API

操作の正本は `Editor/src/Op/` の `OperatorRegistry` とする。MCP は既存の
`editor_op_list`、`editor_op_query`、`editor_op_invoke` を使う。画面を開く要求や
座標指定のクリックを、設定変更・変換・保存の代わりに使わない。

`editor_op_list` の `params`、`kind`、`availability` を最初に確認する。`query` は照会、
`action` は作業状態やファイル操作、`mutation` は共通 Undo に載る編集である。
設定の入れ子は各 `inspect` の結果を正本にし、フィールド名を推測しない。

`requiredArgs` は必須引数名の配列。`available` は引数なしで評価した実行条件を表す。
`availability.code` は `READY`、`ARGUMENTS_REQUIRED`、`POLL_REJECTED`、`DIALOG_REQUIRED` を返す。
`dialog` は `none`、`possible`、`required`、書き込み操作の宣言が無ければ `unknown` を返す。
実際の引数で変更操作を確かめるときは `editor_op_invoke` に `dryRun=true` を渡す。
たとえば `scene.open` の Operator はファイル選択を必要とし、`scene_open` はパス指定で開ける。

## 操作群

| ID | 契約 |
|---|---|
| `authoring.context` | 接続先project・Scene世代・Edit/Play状態・現在のScript API配置先を取得する。 |
| `authoring.placement.preview/apply` | 明示対象のworld整列・等間隔配置・水平面への配置を計画し、計画と対象状態を照合して一つのUndoで適用する。 |
| `asset.model.inspect/configure/import/status` | FBX・glTF・GLB・OBJ 原本の内容、変換設定、変換ジョブ、生成物の参照を扱う。 |
| `asset.texture.inspect/configure/reset/import/trim` | テクスチャの全インポート設定と Sprite 矩形を扱う。型の変更でも既存の矩形と ID を保持する。 |
| `asset.creation_catalog`、`asset.create` | 種類・拡張子・プリセットを照会し、通常の Create と同じ既定内容を生成する。 |
| `asset.move/rename/duplicate/extract/trash` | 本体と meta をまとめて扱う。移動は GUID を維持し、複写は再発行する。既存の出力は上書きしない。 |
| `asset.move_batch.preview/apply` | Prefab を含む複数の GUID 付きファイルについて、移動・改名前に本体と meta の新旧パスを確認する。実行中の失敗では、移動済みファイルを逆順に戻す。 |
| `asset.guid.inspect/repair` | Asset Maintenance と同じグループと修復規則を使う。最古の meta を保持し、生成物と import fingerprint も追従させる。 |
| `asset.migrate.inspect/apply` | Assets 配下の旧形式の `.scene` / `.prefab` / `.vfx` / `.terrain` / `.meta` (FBX の旧 import 記録 `[cache]`) を一覧し (inspect)、現行形式で書き直す (apply)。旧拡張子 `.animctrl` は `.meta` ごと `.animcontroller` へ改名する。旧キーは移行時に取り除かれ、読み込み側は旧キーを読まない。設定ファイルの旧キーは `Projects/DevTools/SettingsMigrate` が移行する。 |
| `asset.audit.start/status` | 使っていない素材・同じ中身のファイル・テクスチャの GPU 使用量・LOD の無いモデルを、画面と同じ検査で調べる。ファイルは書き換えない。判定の決まりは [アセット検査](asset-audit.md)。 |
| `asset.references.scan/status` | Find References と同じ保存済みの直接参照を、根拠のフィールド・行番号付きで返す。ファイルは別スレッドで読むので、`finished` になるまで `status` を繰り返す。 |
| `asset.dependencies.scan/status` | GUID 起点の保存済み参照を双方向にたどり、間接的な影響範囲・参照切れ・根拠を返す。詳しくは [参照調査](asset-reference-visibility.md#guid-を起点にたどる-mcp-操作)。 |
| `project.settings.inspect/configure/reset/reload/save` | プロジェクト設定を部分編集する。編集・初期化・再読込は共通 Undo に載る。 |
| `input.bindings.inspect/configure/reset/reload/save/rebind/cancel_rebind/preview` | 入力設定の編集・保存とリバインドを扱う。編集・初期化・再読込は共通 Undo に載る。 |
| `workspace.settings.inspect/configure/reload/save` | エディター設定、ホットキー、パネル設定をライブ状態へ反映する。 |
| `workspace.layout.inspect/configure/save` | ドッキング配置の INI 本文を取得・適用・保存する。 |
| `sequence.inspect/open/configure/save/reload/close/undo/redo/control` | Timeline の作業ドキュメントとパネル内履歴を共有し、非表示でも編集・プレビューできる。 |
| `animation.preview.inspect/open/control/analyze/capture/status` | 単体クリップ・遷移のプレビュー、再生位置、ルートモーション解析、PNG 撮影を扱う。 |
| `ibl.inspect/configure/bake/cancel` | HDRI ベイクの設定・要求・進捗・完了結果を扱う。DDS の書き出しが始まる前に中止できる。 |
| `renderpass.inspect/configure/capture` | パネル非表示でも描画パス・資源・途中画像を捕捉できる。 |
| `viewport.overlays.inspect/configure` | Scene View の Overlays にあるコライダー・物理・アニメーション・VFX・ナビゲーション等の表示を照会し、指定した項目だけ変更する。当たり判定は `colliderStatic` / `colliderMoving` / `colliderSleeping` / `colliderTriggers` / `colliderCharacters` (扱われ方) と `colliderPrimitives` / `colliderHulls` / `colliderMeshes` / `colliderTerrain` / `colliderWheels` (形)、`colliderSelectedOnly` で絞り込む。 |
| `physics.explain_collision` | 2 つの GameObject が当たる・当たらない理由を 1 つ返す (`verdict` / `reason` / `remedy`)。`a` と `b` に instanceId を渡す。省略すると選択中の 2 つを調べる。形・レイヤー・間隔・食い込み・すり抜けの恐れも返す。 |
| `viewport.game.inspect/configure` | Game View の比率、Play表示・実行方式、一時カーソル設定、明示的な最大化を名前付きの選択肢で扱う。 |
| `sfx.editor.inspect/configure` | SFX Editor の自動試聴を照会・変更し、個人設定へ保存する。 |
| `volume.flipbook.inspect/configure/reset_look/control/bake/cancel/apply/preview_vfx` | 解析 puff の全設定・再生・比較・ベイク・材質適用をパネルと共有する。 |
| `fluid.editor.inspect/open/configure/save/save_as/reload/keep_local/close/control/part/bake` | 未保存レシピ・履歴・競合・再生位置・部品表示を Fluid Editor と共有する。 |
| `vfx.timeline.inspect/control` | トラック一覧と非表示で維持されるスクラブを扱う。 |
| `map.grid.inspect/create/configure/cell/fill` | グリッドとセルの生成・割当解除・選択・フォーカスを扱う。寸法変更でも座標を維持する。 |
| `console.inspect/select/clear` | 検索・Collapse を適用した表示行、安定した通し番号による選択とコピー内容、消去を扱う。 |
| `profiler.{performance,script,memory}.history/history_control` | 同じ保持フレームと表示選択を使い、固定・再開・取得・選択・消去する。 |
| `profiler.memory.set_recording/baseline/diff` | メモリ履歴の記録と Renderer リソース台帳の基準・増減・Play/Stop 結果を扱う。 |
| `profiler.performance.render_plan/save_render_plan` | 最新または明示した保持フレームの描画計画を取得・保存する。 |
| `component.collider.rebuild` | Renderer またはモデルの CPU メッシュから再構築する。失敗時は古い形状を保持する。 |
| `component.light_probe.inspect/bake` | プローブのベイク要求と要求後の進捗を扱う。 |
| `component.animator.create_controller` | 現在の状態から Controller を作り、GUID で接続する。Undo は接続を戻す。 |
| `asset.hlsl.create` | プロジェクトの HLSL テンプレート生成をメニューと共有する。 |
| `asset.vector_field.inspect/bake` | 速度場の内容照会と手続きベイクを扱う。 |
| `asset.flipbook.scan_sequence/bake_atlas/generate` | 連番を番号順に読み、アトラスと手続き画像を生成する。材質を指定すると Particle 描画パスに切り替え、画像と分割設定を保存する。 |
| `edit.history.inspect/control` | 共通 Undo 履歴の照会・移動・消去を扱う。 |
| `ai.setup.inspect/registration_command/codex_config/register_desktop/launch_desktop` | 待受状態・パイプを診断し、Claude Code の登録コマンドと Codex の MCP 設定を取得する。Claude Desktop の登録と起動も扱う。 |
| `build.package_reset/package_launch` | 配布結果のリセットと、完了済みの配布ゲームの起動を扱う。 |
| `material.preview.inspect/configure/reset`、`inspector.material.preview.inspect/configure/reset` | 2 つの材質ビューを個別に設定する。形状、チャンネル、照明、背景、露出、視点、アニメーション、Fiber 表示を扱う。 |
| `build.output.inspect/control` | ビルド履歴、選択中の診断、最新の生ログを返す。履歴の選択・消去、最新追従、先頭エラーへの移動、診断欄の比率を扱う。 |
| `component.ui_image.set_native_size` | Inspector と同じ原寸解決を使い、ストレッチしていない軸を変更して Undo に記録する。 |
| `search.everything/refresh/focus_object` | Search Everything と同じ索引でシーンとアセットを横断検索し、再索引、オブジェクトの選択とカメラ移動を行う。 |
| `build.settings.inspect/configure` | 配布パネルの設定を共有する。シーンの追加・削除・有効化・順序変更を一覧として保存できる。 |
| `animation.graph.view.inspect/control`、`behavior_tree.view.inspect/control` | ズーム、パン、リセット、全体表示と選択範囲表示を扱う。 |
| `hierarchy.view.inspect/configure` | 検索・マップ絞り込みと、オブジェクト指定による枝の開閉を扱う。 |
| `sprite.editor.inspect/open/configure/control` | 作業コピー、矩形の編集、選択、パン・ズーム、全体表示、適用と破棄を扱う。 |
| `asset.browser.{1..4}.inspect/configure` | ブラウザーごとの検索、型フィルター、フォルダー横断検索、Grid/Listを扱う。 |
| `asset.folder_color.inspect/set/clear` | Asset Browser のフォルダ色を照会・設定・解除する。 `path` は `Assets/Characters` のようなプロジェクト相対パスまたはブラウザー内の絶対パス。 `set` は `color` を `#RRGGBB` で指定し、`set/clear` は `recursive: true` で表示対象のサブフォルダにも適用する。 |

## 画面別の照合

画面の生成元は `EditorApp` の `m_panels` とする。アセットプレビューと
補助画面も含め、現在の操作経路を下表に示す。

| 画面 | 直接 API の経路 |
|---|---|
| Scene Hierarchy | ノード作成・移動・削除、選択、Prefab 操作、検索・絞り込み・枝の開閉 |
| Inspector | コンポーネント照会・変更・並べ替え、原寸、材質プレビュー、`workspace.settings` のセクション表示状態 |
| Preview | Animation と Material のプレビュー操作、アイコンの表示 |
| Animation Mask Preview | マスクのアセット操作、`animation.mask.preview.*` の対象・視点・骨選択 |
| Animation Graph | グラフ、状態、遷移、条件、モーション、レイヤー、パラメータ、表示位置・拡縮 |
| Behavior Tree | ノード、リンク、ブラックボードの編集、表示位置・拡縮 |
| SFX Editor | `sfx.*` の合成・編集 |
| Sequence | `sequence.*` の文書・再生・保存、`sequence.curve.*` の選択と表示範囲 |
| Fluid Editor | `fluid.editor.*` の文書・再生・部品・ベイク |
| VFX Timeline | `vfx.timeline.*` とコンポーネント編集 |
| Sprite Editor | テクスチャ設定、スライス、リネーム、トリム、作業コピーと表示操作 |
| Scene / Game / UI Viewport | カメラ、撮影、レンダー設定、ギズモ、`viewport.overlays.*`、Game Viewの入力状態と制御 |
| Console | 行・選択・消去 |
| Script Requirements | `script.requirements.validate/reveal` |
| Build Output | `build.output.*`、ビルド実行・状態、ログフィルター、診断行のソースを開く |
| Asset Browser | ファイル・インポート・GUID・参照検索、参照先への移動、各ブラウザーの絞り込み・表示モード |
| Undo History | `edit.history.*` |
| Hotkeys | ワークスペース設定のキー割当、`hotkey.capture.*` の待受・競合表示 |
| Project Settings | `project.settings.*`、`input.bindings.*` |
| Build Settings | 配布の検査・実行・状態・停止・起動、シーン一覧と設定 |
| Profiler | 履歴・固定・取得・消去、描画計画・出力、`profiler.performance.view.*` の表示方法・分類・検出閾値 |
| Profiler > Scripts | 計測履歴・固定・取得・選択・消去 |
| Profiler > Memory | 履歴・記録・基準・差分、`profiler.memory.view.*` の軸範囲 |
| Render Pass Viewer | パス照会・設定・捕捉 |
| Map Editor | 編集モード・グリッド・セル選択とフォーカス・`map.grid.cell(action=create)` の地形追加・`workspace.settings` の `terrain_tool` ブラシ設定 |
| Dependency View | 保存済み参照のスキャン、`asset.reveal(select=true)` で参照元へ移動 |
| IBL Bake | `ibl.*` |
| Volume Flipbook Bake | `volume.flipbook.*` |
| Navigation | ベイク・可視化・コンポーネント設定 |
| Asset Maintenance | GUID の照会・修復 |
| AI Settings | `ai.command_bus` と `ai.setup.*`。Codex・Claude Code・Claude Desktop の設定はタブで選ぶ。 |
| Search Everything | 横断検索、再索引、アセットを開く、オブジェクト選択と視点移動 |
| Status Bar / 通知 | ビルド状態、Play 制御、先頭エラーへの移動、通知の表示状態・消去 |

## 部分編集と保存

### Game View とプレビューの設定

`viewport.game.configure` は `aspect`、`playFocusMode`、`executionMode`、
`cursorOverride`、`layout` の指定項目だけを変更する。文字列の候補は操作目録にある。
Play の表示・実行方式は実行中には変更できない。`layout` の `maximized/normal/automatic` は
現在の表示への明示要求・復元・通常のPlay設定への復帰であり、Map Mode中は変更できない。
自動操作の物理入力・フォーカス分離を変更しない。解除すると直前の通常配置へ戻る。
比率と次回Playのモードは従来の `game_view` に保存し、一時的な最大化とカーソル解除は保存しない。
`viewport.game.input` は要求値・実効値に加え、要求元、優先度、勝者、カーソル解除設定を返す。

SFX の自動試聴は `sfx_editor.auto_preview`、Fluid の表示・品質・パン・ズーム・編集視点・
参照平面・ギズモ・ループ設定は `fluid_editor_state.view` として個人状態へ保存する。
Fluid の実行中ジョブ、再生中フラグ、時刻、入力の所有権、GPU資源は復元しない。
`fluid.editor.inspect` の `playback` は `control.settings` が受け取る表示項目を全て返す。
保存済み表示設定のない旧ファイルは従来の既定値で開く。
編集カメラのyawは度で保持し、ドラッグで一周を超えた値も往復させる。
パネルの幅・高さは個人設定に含め、大きな表示領域で使った値も復元する。

`viewport_capture` と `viewport_capture_semantic` の `w/h` は出力PNGの上限枠とする。
指定があれば元画像の縦横比を維持して枠内へリサイズし、片方だけならもう片方を比率から求める。
両方省略したCommand Bus要求は元の寸法で返す。返却する `width/height` と意味座標は
同じ出力PNGを指し、`sourceWidth/sourceHeight` は描画元の寸法を示す。
描画先の寸法、カメラの投影、フレームの出自は撮影サイズの指定では変更しない。

設定オブジェクトは指定キーだけを変更し、配列は全体を置換する。未知キー、型不一致、
受理後に別の値になる範囲外入力は、ライブ状態・ファイル・履歴を変更する前に拒否する。
モデル・テクスチャの enum は `inspect` が返す文字列、設定ドキュメントは通常保存のキーを使う。

Project Settings と入力は、ファイルの読込から値の解析を分離する。プロジェクト設定だけの
編集・Undo が `Input.inputactions` を再読込して入力を置き換えることはない。
Undo/Redo は対象プロジェクトと期待する現在値を検査し、外から変更された値を上書きしない。

`project.settings.save` は保存要求を受け付ける。`inspect.data.saveState` が `saved` に
なるまで確認する。エディター設定は通常と同じ共有ファイルと個人状態へ振り分ける。
Sequence の履歴はドキュメント固有なので `sequence.undo/redo` を使う。未保存文書を
閉じる・読み直す・切り替える操作は、保存または明示した `discard=true` を必要とする。

ファイルの生成・移動・ごみ箱への退避はシーンの Undo と分離する。未保存アセットは先に
保存する。`asset.trash` は `.fbzz/Trash` の退避先を返し、元の meta も保持する。

### Scene View のオーバーレイ

`editor_op_query` で `viewport.overlays.inspect` を呼ぶと、現在の表示設定が `data` に入る。
`editor_op_invoke` に次の引数を渡すと Collider のワイヤー表示を有効にできる。

```json
{ "id": "viewport.overlays.configure", "args": { "colliders": true } }
```

`colliders: false` で非表示にする。`terrainCollision` や `navMesh` なども同時に指定でき、
省略した項目は現在値を保つ。対応する項目は `editor_op_list` の `search: "viewport.overlays"` で確認できる。
描画結果は `viewport_capture` の `view: "scene"` で確認できる。
物理が最後に解決した接触点は `contacts` で表示する。
NavMesh の描画モードは `render.set_navmesh_draw_mode`、物理の Broadphase は
`render.get_spatial_debug` と `render.set_spatial_debug` で扱う。

### Prefab とアセットの一括移動・改名

`editor_op_query` で `asset.move_batch.preview` に `args.moves` を渡す。各項目の
`path` はプロジェクト相対の `Assets/...` または既存の `guid:...` 参照、
`destination` はプロジェクト相対の移動先。移動先の親フォルダは先に作成する。

```json
{
  "id": "asset.move_batch.preview",
  "args": {
    "moves": [
      { "path": "Assets/Props/Lamp.prefab", "destination": "Assets/Lighting/Lamp.prefab" },
      { "path": "Assets/Props/Lamp.mat", "destination": "Assets/Lighting/LampBody.mat" }
    ]
  }
}
```

`data.moves` に GUID、`source`、`destination`、`sourceMeta`、`destinationMeta` が順に並ぶ。
内容を確認したら書き込み権限の `editor_op_invoke` で `asset.move_batch.apply` に
`args.receipt` を渡す。レシートは直近のプレビューに対して 1 回使える。実行直前にも
移動元本体のサイズと更新時刻、meta のバイト列と GUID、移動先の空きを検査する。
条件が変わった場合はプレビューからやり直す。

1 回につき 1〜32 件の既存ファイルを扱う。保存・登録済みで GUID のある通常ファイルが対象。
フォルダ、モデル原本、編集中のシーン、別形式への変更、出力の上書きは拒否する。
移動は同一ボリュームで行い、通常の GUID 参照は同じアセットを指し続ける。
Prefab の定義やアセットの内容を編集する場合は、それぞれの保存操作を使う。

全件成功してから GUID 索引を更新する。移動途中の失敗では、本体と meta を含め、
移動済みの全ファイルをその呼び出し内で逆順に戻す。復元も OS に拒否された場合は、
元に戻せなかったパスをエラーに含める。移動の完了後、元に戻すには逆向きの計画を作る。
プロセス中断や電源断からの自動復元は対象外。

## 変換・撮影の完了

モデル変換は `asset.model.import` が返す `job` を `asset.model.status` へ渡す。
`state=done` と `imported/optionsSaved/cacheSaved` を確認し、`outputs` の `reference` を
アニメーター等へ接続する。原本 FBX を `.anim` として接続しない。UI と MCP の変換は同じ
処理で直列化し、変換中の meta 設定確定と別の設定保存を競合させない。
アニメーションの再変換は一時ファイルから公開する。削除共有で開いた読み手は既存の内容を
引き続き読める。再変換の失敗時に既存の出力ディレクトリを一括削除しない。

`animation.preview.capture` はジョブを受け付け、次の描画フレームでプレビューを記録する。
提出後の次の更新で PNG を読み戻し、`animation.preview.status` の `state=done` と
`path/width/height` を返す。DX12 の描画記録はフレーム内、画像読戻しはフレーム外で行う。
失敗は `state=failed` と理由を返し、受付を撮影成功として扱わない。

IBL は `ibl.bake` の後に `ibl.inspect` の `state` を確認する。描画パスは
`renderpass.configure` で捕捉を有効にし、対象ビューの描画後に `inspect/capture` を呼ぶ。
撮影結果の `data.provenance` にシーン・カメラ、パス名と出現順、解決済み出力、描画フレームが入る。
`capture.args.minFrame` に `editor_get_state.frameIndex` を渡すと、そのフレーム以降の画像だけを受け付ける。
編集、シーンの入れ替え、ビューのリサイズなどで撮影元が無効なときは `CAPTURE_NOT_READY` を返し、PNG は書き出さない。
リソース一覧から撮った出力には `renderPass: "FrameEnd"` と実行されたパス一覧を返す。

`viewport_capture`、`viewport_capture_semantic`、`editor_perceive` は `provenance` を返す。
ビューポート全体の撮影は `renderPass: "ViewportOutput"`、実行されたパスは `passes` を読む。
Game View がノードのカメラで描かれた場合は `cameraId`、Editor カメラを使った場合は
`cameraKind` で判別する。Play 中に登録シーンへ遷移した場合、`sceneName` と `sceneGeneration` が描画元を示す。
MCP は要求時点のアプリケーションフレーム以降の描画を待つ。撮影ツールの `minFrame` でさらに下限を指定できる。
意味付き撮影のノード情報は、同じビューの描画入力時点の値を使う。
出力名・ビュー・表示設定が一致しない古い画像を、現在の要求の結果として返さない。

参照検索は保存済みファイルのスナップショットであり、動的参照・未保存・外部所有者・
推移参照を証明しない。`finished/limited/stale` と未読・未対応・解析失敗の件数を確認する。
検索後にプロジェクトが変わった場合、古いプロジェクトの読取りを進めない。

## 実装の接続点

Roslynによるソース解析と読み取り専用SQL索引はMCP側に置く。配置は共通Opを使う。
入力範囲、保存互換性、索引の鮮度と検証は [AI制作ツール](ai-authoring-tools.md)に従う。

- `IPanel::OnRegisterOperators` は生成後に一度呼び、パネル固有の操作も同じ登録簿へ載せる。
- `IPanel::OnUpdate` は表示状態に依存せず呼ぶ。シーン復帰を反映した後で進める。
- `IPanel::OnRenderFrame` は GPU フレーム内で呼ぶ。Fluid と解析ボリュームは、ここで表示状態に依存せずプレビューや完了処理を進める。
- Project Settings・入力・EditorSettings・Sequence は通常入出力と API の値解析を共用する。
- アセットのファイル操作と Create の既定内容は UI と API の共通関数へ集約する。
- C++ の回帰テストは `Projects/Tests/Editor/Auto`、実操作は通常の Command Bus を呼ぶ Playtest で確認する。
