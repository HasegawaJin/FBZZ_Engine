# Component の Inspector を Reflect から描く

## 目的
Component のフィールド・表示名・範囲・単位・説明・表示条件を、`Reflect()` と手書きの Inspector の 2 か所に並べない。`Reflect()` に 1 回だけ宣言し、保存・AI バス・Inspector が同じ宣言を読む。

## 宣言の置き場
- 正本は各 Component の `Reflect(IReflector&)`。保存キーは `Field` の第 1 引数で、表示名を変えても変わらない。
- 表示用のメタデータは [FieldSpec.hpp](../../Projects/Engine/include/Engine/Reflection/FieldSpec.hpp) の `FieldSpec` で添える。
  - `Label` 表示名 / `Range` `Min` 範囲 / `Gauge` 塗りつぶしゲージ (`FloatRange` / `IntRange`) / `Slider` 塗りなしの通常スライダー / `Step` ドラッグ刻み / `Unit` 単位の接尾辞 / `Decimals` 小数桁数 / `Format` printf 書式の丸ごと指定 / `Files` ファイル選択の拡張子 / `Tip` 説明 / `VisibleIf` 表示条件 / `AsColor` 色 / `Disabled` 灰色の編集不可 (経過時間のような実行時の値。保存と AI バスからの書き込みは通る)。
  - `Format` は `Unit` と `Decimals` より優先する (例: Night Altitude の `-%.1f°`)。変換指定は 0 または 1 個の d / i / f だけ許し、`%s` と `%n` は `IsSafeNumberFormat` が弾く。
  - 値で変わる書式 (Light の Shadow Distance の `Render Settings`、Decal の `Permanent` / `Instant` / `Off` / `Fit lifetime`) は、`Reflect()` の呼び出し時点の値で `Format` を選んで渡す。数値の変換指定を含まない固定文は `IsSafeNumberFormat` を通る。
  - Vec2/3/4 の `Range` は全成分に同じ最小・最大を掛ける (Wind Direction は ±1)。成分ごとに違う範囲は未対応。
  - `SpecField(r, "key", value, FieldSpec{}...)` が `BeginField` → 設定 → `Field` → `Tooltip` → `EndField` を 1 呼び出しにまとめる。列挙は `SpecEnum` (保存は整数のまま)。
- 節の見出しと補足文は `IReflector::Section` / `IReflector::Remark`。Inspector だけが描き、保存・AI バスでは何もしない。
- 表示条件は `VisibleIf` で表す。条件で `Field` の呼び出し自体を省くと、保存からキーが消えてモードを戻したときに設定が失われる。`Remark` は保存に影響しないので `if` で囲んでよい。
- 範囲の上限が別の値に依存するもの (例: Detail Size の上限は Cloud Size) は、`Reflect()` が毎フレーム呼ばれるので、呼び出し時点の値を渡せばよい。

## 描画
- 自動 Inspector (`ComponentInspectorMode::Automatic`) と、専用の部品を足す Component の両方が [InspectorCommon.hpp](../../Projects/Editor/src/Panels/Inspector/InspectorCommon.hpp) の `DrawReflectedFields` を通る。
- `ImGuiReflector` は `m_honorFieldSpec` が true のときだけ、宣言された表示名・範囲・単位・節を反映する。`DrawReflectedFields` が true にする。マネージドスクリプトの設定など別の宣言経路は false のままで、見た目が変わらない。
- 専用の部品が要る Component は `FBZZ_CUSTOM_COMPONENT` のまま `DrawComponentSection` の中で `DrawReflectedFields` を呼び、後ろへ自分の部品 (ボタン・プレビュー・図) だけを描く。

表示名・節・選択肢・補足は画面の言語に訳す。訳の置き場と、元の名前の見せ方は [editor-ui-text.md](editor-ui-text.md) にある。

## ファイル I/O
Inspector は読み書きをしない。ボタンは Operator を呼ぶだけにする。地形アセットは `terrain.asset.create` / `terrain.asset.save` / `terrain.asset.load` ([TerrainAssetOperators.cpp](../../Projects/Editor/src/Op/World/TerrainAssetOperators.cpp))。Create と Load は Undo に載る。

## 手書きのまま残すもの
ControlPoint 系 (ControlPoint・AdditionalControlPoint・TargetPointReference・Water・Terrain) は別の作業で扱う。Rigid Body・Animator など、レイヤー名の選択・図・プレビュー・ベイクのボタンを本体と混ぜて描くものは、部品を差し込む口 (`ReflectedFieldHooks`) へ段階的に移す。Light と Decal は 6-2 の後続 (E2c) で宣言 + フックへ移した。

## 検証
[FieldSpecTests.cpp](../../Projects/Tests/Engine/Auto/Serialization/FieldSpecTests.cpp) が、変換した Component の保存キーの並び・表示名・範囲・表示条件と、TOML の往復を調べる。

## 手書きの部品を差し込む口 (ReflectedFieldHooks)
`DrawReflectedFields(value, ctx, hooks)` の `ReflectedFieldHooks` で、宣言順と UI 順が違う Component や専用部品が要る行を扱う。
- `selfDrawnKeys` に書いた保存キーの行は自動では描かない。呼び出し側が `afterRow` の中などで自分で描く。
- `afterRow(key)` は、そのキーの行の直後に呼ばれる。Camera は `farZ` の直後に Clear / Background / Culling Mask、`maxDrawDistance` の直後に Distance Mode と Layer Cull Distances を差し込む。
- `Reflect()` の宣言順と保存キーは変えない。UI 順を宣言順に合わせるために並べ替えると保存形式が動くため、フックで合わせる。
- `beforeSection(label)` / `afterSection(label)` は `IReflector::Section` の見出しの前後に呼ばれる。見出しの前の区切り線 (Light の旧 `Separator` + `SeparatorText`)、灰色の範囲の開始 (Decal の `.mat` 指定時)、見出しの下へ置く専用の行 (4 つの float を 1 色にまとめる行・レイヤーマスク) に使う。見出しを描かないとき (`m_honorFieldSpec` が false など) は呼ばれない。
- `DrawReflectedRow(component, ctx, key)` は `Reflect()` を走らせて key の行だけを宣言から描く。`selfDrawnKeys` で飛ばした行を `afterRow` / `beforeSection` の中で画面の位置へ置く。ラベル・範囲・書式・ツールチップは宣言のものなので、手書きと二重管理にならない (Light の Color・Source Radius / Length・Shadow Bias、Decal の Fade Time)。1 行に収まらないカーブ・リストには使わない。
- フックの注意: `afterRow` / `beforeSection` は表示されなかった行 (`VisibleIf` が false・`selfDrawnKeys`) では呼ばれない。`BeginDisabled` と `EndDisabled` を別のフックに分けるときは、両方が必ず呼ばれる行・見出しに置く。`SpecEnum` は戻り値の書き戻しが行の描画の後なので、Enum の行の `afterRow` が読むその Enum の値は、切り替えたフレームだけ 1 フレーム古い。
- ツールチップ: `Tooltip()` は直前の項目のホバーを見る。`afterRow` が行の直後に別の項目を描くと食い違うため、`EndRow` が `afterRow` の前にホバーを控え、`Tooltip()` がそれを使う。飛ばした行 (`selfDrawnKeys`・1 行描き) の後の `Tooltip()` は何もしない (以前は直前の別の行へ説明が付いた)。

## ImGui ID・節見出し・カード順
- 旧 `property::Draw*` の ID は節スコープ下の `###Label`、新しい経路は `PushID(保存キー)` + `##v`。どちらも imgui.ini には保存されない (ini に残るのは窓・テーブル・ドッキングの状態で、ツリーの開閉は窓内ストレージ)。このため ID の差は保存済みの UI 状態に影響しない。
- 節見出しは `loc::Text(label)` を通す。対象の見出しは翻訳表に項目がなく、素通しなので表示は変わらない。
- 既定のカード順は `DrawComponentSection` の呼び出し順で決まり、Automatic の Component は Custom の後ろに描かれる。Sky / SunMoon / VolumetricCloud / NavMeshModifier は `FBZZ_CUSTOM_COMPONENT` のまま (ComponentRegistry.inl は HEAD と同じ)、`InspectorEnvironment.cpp` と `InspectorNavigation.cpp` から `DrawReflectedComponentSection<T>` を HEAD と同じ位置で呼ぶ。

## 変換の状況
- 宣言から描く: Sky Renderer / Sun Moon Renderer / Volumetric Cloud / NavMesh Modifier。
- 混在 (宣言 + フック): Volume (Type コンボ) / Character Controller (Enabled・Grounding Mode・実行時の行) / Environment Light / Reflection Probe (Influence Radius) / Mesh Trail (Material 行) / コライダー (共有 PhysicsMaterial の状態行・プリセット) / Camera (上記)。
- 混在 (宣言 + フック、E2c): Light と Decal。
  - Light: Type・Temperature・Intensity (Area は上限 2000・刻み 1)・Range・Cone・Width / Height / Two Sided・Shadow の各行・Shadow Distance (Directional のみ、0 は `Render Settings`)・Shadow Near Plane・Cookie (Spot のみ。`Files` のピッカー)・明滅の全行 (モードで増える。カーブは `Range` の上限が縦軸) を宣言から描く。補足文 (面の向き・タイルの枚数・明滅の注記) は `Remark`。種類ごとの表示は `VisibleIf`。手書きに残すのは、Transform を読み書きする Position・Forward、色温度のプレビュー、種類ごとの単位の説明 (Area は色付き)、昼夜に駆動されるときの灰色と注記 (`IsLightDrivenBySky`)、Directional の影の方式 (保存は 5 値だが画面は 3 択) と焼き込み方向 (Use Current ボタン)、Point のステンシルのチェックボックス。Color・Source Radius / Length・Shadow Bias は宣言順と画面の順が違うので `DrawReflectedRow` で画面の位置へ置く。
  - Decal: 節・マテリアルとテクスチャ (`Files`)・Normal Strength / Angle Fade (ゲージ)・Lifetime / Fade In / Frame Count / Frame Rate (値で変わる書式)・フリップブックの表示条件・Sort Order・Age (`Disabled`) を宣言から描く。手書きに残すのは、4 つ・3 つの float を 1 色にまとめる Albedo / Emissive Color、保存しない Opacity、レイヤーマスクのチェックボックスと 16 進入力、フリップブックの警告とアトラスの大きさ、Frames Per Row の丸め、`.mat` 指定時にテクスチャの節を灰色にする範囲。Fade Time は宣言順が Fade In の前なので `DrawReflectedRow` で下へ置く。
  - 変わるところ: Age の行は、ラベルが灰色にならず値だけが灰色になる (旧 Inspector は行全体を `BeginDisabled` で囲んでいた)。Decal の Material のツールチップは旧 Inspector の文を使うので、AI バスの説明も同じ文になる。AI バスの書き込みは、ゲージにした行 (Flicker Amplitude / Noise / Phase、Normal Strength、Angle Fade、Fade Limit) と Enum (Light の Type・Flicker Mode) で範囲に丸められる。

## 追加した Operator
Inspector のファイル I/O は Operator に移した。`material.asset.save` / `prefab.save_selection` ([AssetSaveOperators.cpp](../../Projects/Editor/src/Op/Asset/AssetSaveOperators.cpp)) と `animator.controller.create` ([AnimationOperators.cpp](../../Projects/Editor/src/Op/Animation/AnimationOperators.cpp))。`Panels/Inspector/` に `EnsureDirectory` は残っていない。InspectorMaterial.cpp と InspectorPanel_Asset*.cpp の `SaveAssetSnapshot` は範囲外で未移行。

## 追加した検証
[ReflectedInspectorParityTests.cpp](../../Projects/Tests/Editor/Auto/Inspector/Editing/ReflectedInspectorParityTests.cpp) は ImGui を使わず `JsonCatalogReflector` で、旧手書き UI のラベル・範囲・書式と宣言を突き合わせる。`JsonReflector` は `maximum` / `format` / `widget` も出す。
- Light: 6 種類 (Directional / Point / Spot / Area / Sphere / Tube) それぞれの行の並びと値、色温度・影の有無・Shadow Distance の書式・Cookie の経路・明滅の 4 モード、Type のラベル。昼夜の駆動 (`IsLightDrivenBySky`) は 6 種類 × 有効 / 無効で判定する (駆動は行の灰色だけを変え、宣言の表は変えない)。
- Decal: フリップブックの無効 / 有効、値で変わる書式 (`Permanent` / `Instant` / `Off` / `Fit lifetime` / `%d`)、Age の編集不可、テクスチャのピッカーの拡張子が Editor の `kTextureAssetFilter` と同じこと。
- 並びは宣言順 (= 保存キーの順) で照合する。フックで置く位置 (画面の順) は ImGui が要るため、ビルドした Editor で見て確かめる。
