<!-- @file    render-extraction-scan-optimization.md -->
<!-- @brief   描画抽出の構造世代・走査融合・比較と安全なフォールバックの契約。 -->
<!-- @author  Hasegawa Jin -->
<!-- @date    2026-10-24 -->
# 描画抽出の構造世代と走査融合

この変更は通常の描画候補・形状入力を生成するCPU側の最適化であり、可視判定やGPU描画品質を変更しない。現在値の全確認を通知だけで置き換える設計ではない。

## 観察できる計測名

- `Scene::RendererCandidates`: 所属確認・順序構築・IDコピーを含むCPU scope。
- `Scene::RendererIndexRevisionReuse` / `RendererIndexRevisionRefresh` / `RendererIndexFullCheck`: 版で再利用した、版が変わって照合した、版が使えず毎回照合した、のどれかを示すmarker。
- `Scene::RendererIndexRebuild`: 必要になった既存の再整列scope。

markerは回数の証跡であり、0msの処理時間と解釈しない。親子scopeのinclusive時間は足し合わせない。TimingOnly計測ではProfilerを無効化し、詳細計測とCPUフレームの値を別にする。Scene の変更と同じ Scene の抽出を並行実行しない。

## 構造更新の境界

`ComponentArray`はdense Entity列を非公開で所有する。Addは既存の新規lifetimeを構造tokenとして再利用し、Removeと非empty Clearは同じ既存allocatorから新しいtokenを発行する。moveは内容とtokenを移譲し、移動元は空・token0になる。Component値の直接編集では構造tokenは変わらない。

Sceneは所有位置を変えるCompact、MoveToIndex、Fixup、Clearでowner tokenを更新する。末尾への非Renderer生成や削除中のhole化は既存位置を変えず、Rendererの所属変化は配列側tokenで検出する。並べ替え、親子操作、serializer・Undo復元、複製・Play用Sceneの生成も既存の正規構造APIを通る。

`AcquireRendererCandidates` は、要求された種類の Component 配列と所有順の構造識別値を照合する。一致時は ID 列を共有し、呼び出し側が取得済みの列は Scene の後続編集やキャッシュの退役後も保持される。メッシュ抽出、影境界、スキニングはこの入口を使う。値コピーが必要な呼び出し側は返された列を自分の vector へコピーする。構造識別値が違えば現在の所属と順序を照合し、必要な集合だけを作り直す。

要素があるのにtokenが0 (不明) の配列があるSceneでは、ready状態を破棄して現在値から照合し、そのScene世代では毎回照合する。

保証対象はSceneの正規構造API。公開Iterator内部を使った所有unique_ptrの直接swap/resetやGameObject全体の代入で、ID逆引き・所有位置の不変条件を壊すコードの自動修復は保証しない。従来の全照合でも、そのような不整合の修復を保証していない。今回Iterator APIやGameObject代入の互換性は変更しない。

## 現在値確認と不変snapshot

Transform/Mesh/enabled/layer/Materialなどの公開値の直接変更、親からのworld更新、共有Mesh、skinned poseは従来どおり検証・抽出する。tokenをこれらの完全なdirty通知として使わない。

callbackがないgeometry append中にMaterialComponent.enabledを読み、同じ全objectを後から再解決するpassを持たない。slotの表示と能力は材質の準備で読む。材質同期callbackより前に形状・skinned入力を確定する契約は維持する。

static/skinnedはEntity順に混在する。skinnedを単一suffixと仮定せず、最初から最後のskinnedを含む半開区間と、区間内のskinned判定を使う。staticだけなら空区間。範囲は共有geometryと同時にキャッシュへ入れ、cache hitではその範囲だけを調べる。公開済みのgeometry/material値を後から書き換えない。camera、shadow、reflection、Rayの個別状態を共通可視リストへ統合しない。

## 計算量とメモリ

NはScene全個体、Rは要求Renderer候補、Kは構造変更件数、Sは最初から最後のskinnedを含む区間長。Uは型ごとの確保済みsparse領域、Cは確保済みchunk内の構築済みComponent数とする。以下はユーザーcallback自身の任意の計算を除く。

| 操作 | 期待・最悪の境界 |
|---|---|
| 構造変更なしの revision 照合 | 対象の配列は3種類以下なので O(1)。コピー API を使う場合だけ O(R) の ID 転記が発生する。 |
| 構造変更後 | 現在値照合O(R)、必要な並べ替えO(R log R)。K=1でもO(K)更新とはしない。 |
| Add/Remove token更新 | O(1)。Addは既存lifetime発行を再利用、Removeは追加で1回のatomic発行。元の確保・要素move費は別。 |
| Component Clear | 元の実要素破棄O(R)とsparse初期化O(U)を持ち、容量を保持する。token更新だけをO(1)と呼び、操作全体をO(1)とはしない。 |
| 配列move・Scene並べ替え | 内容/tokenの移譲自体はO(1)だが、move先の旧chunk破棄はO(C)を含む。Sceneの所有配列操作・所有位置修復はO(N)。 |
| 色可否 | mandatory traversalへ融合し、追加の全object再解決passを除く。形状生成自体はO(R)。 |
| skinned範囲 | O(S)。staticだけならO(1)、交互配置などでは最悪O(R)。 |

各ComponentArrayとSceneへ構造tokenの保持を追加する。tokenは大小や経過時間ではなく同一性だけを比較し、move後に単調増加する番号とは仮定しない。反復変更は最後のtokenへ集約され、配送queueや購読者を追加しないが、K回の変更時の更新費O(K)は残る。sidecarは最大4Sceneを保持する。個別Scene/キャッシュの容量はRに依存し、4Sceneをbyte上限とは扱わない。

公開native layoutが変わるため、C++ SDK consumerは新しいheaderとDLLで再ビルドする。Scene/Materialの保存形式は変更しない。実測、P50/P95/P99、条件別の採否・限界は今回の検証報告を参照する。速度改善やGPUフレーム改善を件数やコンパイル成功だけで主張しない。

## 動的な影境界の再合成

静的メッシュの境界を再利用できるフレームでは、動的な個体ごとに合成前後の球を保持する。境界が変わった場合は最初の変更の直前から同じ Scene 順で再計算し、最後の変更以降で球が前回の値に一致した時点から残りを再利用する。合流しない場合は末尾まで再計算する。地形表面の変更世代は動的な境界の確認と同じ走査で合成する。`RenderSystem::ReuseShadowBoundsTail` で末尾を再利用したことを確認できる。

静的メッシュが動いたフレームや、メッシュを差し替えたフレームでも、候補は取り直さない。次の変更番号のどれかが進んだときだけ、個体ごとに入力 (割り当て・ローカル球・ワールド TRS) をバイト単位で比べ、変わった個体の境界だけを計算し直してから先頭から合成する。煙や帯のように毎フレーム形を作り直す物があっても、候補を集め直す費用は掛からない。変わった位置は記録しないため、前回の途中結果へは合流させない。所属・親子関係・レイヤー・表示の変更は候補の走査からやり直す。

- 採用済みの姿勢: `SceneRenderState::GetShadowPoseRevision`
- メッシュの割り当てと有効状態: `MeshRenderer::ShadowBindingRevision`
- メッシュのローカル球と頂点形式: `Mesh::ShadowBoundsRevision`

## 材質の既定データのフレーム間再利用

シェーダー記述子、アセット既定値を適用した定数の CPU バイト列と GBuffer コピー計画を、不変の材質原本ごとに再利用する。資源管理者、リセット世代、シェーダー版が一致する場合だけ使う。スロット固有の上書き、GPU の材質・定数バッファ、テクスチャの要求と束縛は、ビューごとの既存処理で現在値を使う。

抽出スレッドごとに最大257件の既定データを保持し、競合するスロットは差し替える。同一プロセスの後続ビューまたはフレームでも同じ原本を再利用し、ホットリロードと編集では別の原本または資源版で作り直す。`RenderSceneExtractor::MaterialDefaultsBuild` で実際の再構築を確認する。

スロットの上書きまで適用した有効値 (`EffectiveMaterialTemplate`) は、スロットごとに持ち越す。独自の頂点契約を持つシェーダーも対象で、版の照合に頂点契約を含める。テクスチャ参照のハッシュと、albedo が画像の一部 (Sprite) を指すかどうかも有効値と一緒に持ち、同じ長いパスを毎フレーム計算し直さない。

## 材質スロットのフレーム間再利用

前のフレームから変わっていないスロットは、同期を省いて、前に同期した結果 (シェーダー、定数バッファ、テクスチャ、GBuffer の定数) を写す (`CopyUnchangedSlotMaterial`)。結果はスロットが持ち、次の条件をすべて満たす間だけ使う。

- スロットの設定と材質アセットの原本が、同期したときと同じ番地にある。原本は不変で、編集とホットリロードは別の原本を公開する。結果が原本を所有するので、同じ番地が別の原本に使い回されることはない。
- シェーダーの版、資源の世代、定数の並びが同じで、定数バッファをそのスロットの材質がまだ持っている。
- 描く対象で、スキンの有無が同じ。実行時のテクスチャ差し替えと、画像の一部 (Sprite) を指す albedo は対象にしない。

テクスチャは、使い回すときも毎回、今の画面上の大きさで要求する。読み込みの優先度と残しておく期限が、この要求で決まるため。返ったハンドルかバインドレス番号が違えば、同期からやり直す。要求がほかの処理を呼び戻すことがあるので、条件は要求の前と後の 2 回確かめる。代わりに使うエラー材質は覚えない。

ブレンド、描画キュー、両面、深度バイアス、葉の風の強さ (境界球の余白に使う) は、スロットと材質アセットの原本だけで決まる。同じ原本の組の間は覚えた値を使い (`material_detail::CurrentSlotState`)、`RenderSceneExtractor::MaterialStateEvaluate` で求め直しを確認する。GBuffer へ描けるかはシェーダーの読み直しでも変わるので、シェーダーの版と一緒に別に覚える。

## 変わりようのない全件走査の省略

- `SyncSceneMaterials` は、材質アセットの読み込みを待つスロットが無いと確かめ終えると、待つスロットが生まれ得る変更 (材質の参照、MaterialComponent の所属) が無い間は走査しない。非アクティブな個体に待つスロットが残ったときだけ、表示と親子関係の変更でも走査し直す。
- `LODSystem` は、LODGroup が 1 つも無い Scene では、Renderer の顔ぶれが同じ間、LOD の状態を戻す走査をしない。`LODSystem::RestoreRenderers` で、実際に戻したことを確認する。
