# Component の Inspector を Reflect から描く

## 目的
Component のフィールド・表示名・範囲・単位・説明・表示条件を、`Reflect()` と手書きの Inspector の 2 か所に並べない。`Reflect()` に 1 回だけ宣言し、保存・AI バス・Inspector が同じ宣言を読む。

## 宣言の置き場
- 正本は各 Component の `Reflect(IReflector&)`。保存キーは `Field` の第 1 引数で、表示名を変えても変わらない。
- 表示用のメタデータは [FieldSpec.hpp](../../Projects/Engine/include/Engine/Reflection/FieldSpec.hpp) の `FieldSpec` で添える。
  - `Label` 表示名 / `Range` `Min` 範囲 / `Gauge` 塗りつぶしゲージ (`FloatRange` / `IntRange`) / `Slider` 塗りなしの通常スライダー / `Step` ドラッグ刻み / `Unit` 単位の接尾辞 / `Decimals` 小数桁数 / `Format` printf 書式の丸ごと指定 / `Files` ファイル選択の拡張子 / `Tip` 説明 / `VisibleIf` 表示条件 / `AsColor` 色。
  - `Format` は `Unit` と `Decimals` より優先する (例: Night Altitude の `-%.1f°`)。変換指定は 0 または 1 個の d / i / f だけ許し、`%s` と `%n` は `IsSafeNumberFormat` が弾く。
  - Vec2/3/4 の `Range` は全成分に同じ最小・最大を掛ける (Wind Direction は ±1)。成分ごとに違う範囲は未対応。
  - `SpecField(r, "key", value, FieldSpec{}...)` が `BeginField` → 設定 → `Field` → `Tooltip` → `EndField` を 1 呼び出しにまとめる。列挙は `SpecEnum` (保存は整数のまま)。
- 節の見出しと補足文は `IReflector::Section` / `IReflector::Remark`。Inspector だけが描き、保存・AI バスでは何もしない。
- 表示条件は `VisibleIf` で表す。条件で `Field` の呼び出し自体を省くと、保存からキーが消えてモードを戻したときに設定が失われる。`Remark` は保存に影響しないので `if` で囲んでよい。
- 範囲の上限が別の値に依存するもの (例: Detail Size の上限は Cloud Size) は、`Reflect()` が毎フレーム呼ばれるので、呼び出し時点の値を渡せばよい。

## 描画
- 自動 Inspector (`ComponentInspectorMode::Automatic`) と、専用の部品を足す Component の両方が [InspectorCommon.hpp](../../Projects/Editor/src/Panels/Inspector/InspectorCommon.hpp) の `DrawReflectedFields` を通る。
- `ImGuiReflector` は `m_honorFieldSpec` が true のときだけ、宣言された表示名・範囲・単位・節を反映する。`DrawReflectedFields` が true にする。マネージドスクリプトの設定など別の宣言経路は false のままで、見た目が変わらない。
- 専用の部品が要る Component は `FBZZ_CUSTOM_COMPONENT` のまま `DrawComponentSection` の中で `DrawReflectedFields` を呼び、後ろへ自分の部品 (ボタン・プレビュー・図) だけを描く。

## ファイル I/O
Inspector は読み書きをしない。ボタンは Operator を呼ぶだけにする。地形アセットは `terrain.asset.create` / `terrain.asset.save` / `terrain.asset.load` ([TerrainAssetOperators.cpp](../../Projects/Editor/src/Op/World/TerrainAssetOperators.cpp))。Create と Load は Undo に載る。

## 手書きのまま残すもの
ControlPoint 系 (ControlPoint・AdditionalControlPoint・TargetPointReference・Water・Terrain) は別の作業で扱う。Camera・Light・コライダー・Rigid Body・Animator など、レイヤー名の選択・図・プレビュー・ベイクのボタンを本体と混ぜて描くものは、部品を差し込む口 (`DrawReflectedFields` の前後) へ段階的に移す。

## 検証
[FieldSpecTests.cpp](../../Projects/Tests/Engine/Auto/Serialization/FieldSpecTests.cpp) が、変換した Component の保存キーの並び・表示名・範囲・表示条件と、TOML の往復を調べる。

## 手書きの部品を差し込む口 (ReflectedFieldHooks)
`DrawReflectedFields(value, ctx, hooks)` の `ReflectedFieldHooks` で、宣言順と UI 順が違う Component や専用部品が要る行を扱う。
- `selfDrawnKeys` に書いた保存キーの行は自動では描かない。呼び出し側が `afterRow` の中などで自分で描く。
- `afterRow(key)` は、そのキーの行の直後に呼ばれる。Camera は `farZ` の直後に Clear / Background / Culling Mask、`maxDrawDistance` の直後に Distance Mode と Layer Cull Distances を差し込む。
- `Reflect()` の宣言順と保存キーは変えない。UI 順を宣言順に合わせるために並べ替えると保存形式が動くため、フックで合わせる。

## ImGui ID・節見出し・カード順
- 旧 `property::Draw*` の ID は節スコープ下の `###Label`、新しい経路は `PushID(保存キー)` + `##v`。どちらも imgui.ini には保存されない (ini に残るのは窓・テーブル・ドッキングの状態で、ツリーの開閉は窓内ストレージ)。このため ID の差は保存済みの UI 状態に影響しない。
- 節見出しは `loc::Text(label)` を通す。対象の見出しは翻訳表に項目がなく、素通しなので表示は変わらない。
- 既定のカード順は `DrawComponentSection` の呼び出し順で決まり、Automatic の Component は Custom の後ろに描かれる。Sky / SunMoon / VolumetricCloud / NavMeshModifier は `FBZZ_CUSTOM_COMPONENT` のまま (ComponentRegistry.inl は HEAD と同じ)、`InspectorEnvironment.cpp` と `InspectorNavigation.cpp` から `DrawReflectedComponentSection<T>` を HEAD と同じ位置で呼ぶ。

## 変換の状況
- 宣言から描く: Sky Renderer / Sun Moon Renderer / Volumetric Cloud / NavMesh Modifier。
- 混在 (宣言 + フック): Volume (Type コンボ) / Character Controller (Enabled・Grounding Mode・実行時の行) / Environment Light / Reflection Probe (Influence Radius) / Mesh Trail (Material 行) / コライダー (共有 PhysicsMaterial の状態行・プリセット) / Camera (上記)。
- 手書きのまま: Light (`DrawLightFields` が種別・昼夜・クッキー・フリッカー・プレビューで分岐が深い) / Decal (値によって書式が変わる行・レイヤーマスク・フリップブック条件)。ビルドで見た目を確かめられる環境で別途扱う。

## 追加した Operator
Inspector のファイル I/O は Operator に移した。`material.asset.save` / `prefab.save_selection` ([AssetSaveOperators.cpp](../../Projects/Editor/src/Op/Asset/AssetSaveOperators.cpp)) と `animator.controller.create` ([AnimationOperators.cpp](../../Projects/Editor/src/Op/Animation/AnimationOperators.cpp))。`Panels/Inspector/` に `EnsureDirectory` は残っていない。InspectorMaterial.cpp と InspectorPanel_Asset*.cpp の `SaveAssetSnapshot` は範囲外で未移行。

## 追加した検証
[ReflectedInspectorParityTests.cpp](../../Projects/Tests/Editor/Auto/Inspector/Editing/ReflectedInspectorParityTests.cpp) は ImGui を使わず `JsonCatalogReflector` で、旧手書き UI のラベル・範囲・書式と宣言を突き合わせる。`JsonReflector` は `maximum` / `format` / `widget` も出す。
