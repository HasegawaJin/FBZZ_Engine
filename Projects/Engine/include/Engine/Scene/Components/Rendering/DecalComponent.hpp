/// @file    DecalComponent.hpp
/// @brief   デカール投影コンポーネント
/// @author  Hasegawa Jin
/// @date    2026-08-23
///
/// @note Transform の OBB をプロキシとして深度バッファからワールド座標を復元し、
/// @note テクスチャを投影する。lifetime < 0 で永続、>= 0 で時間経過によりフェードアウト→削除。
#pragma once
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

/// @brief デカール投影コンポーネント。
struct DecalComponent {
    bool enabled = true; ///< このデカールをビューの描画抽出対象に含める。
    uint64_t lastExtractionFrame = UINT64_MAX; ///< 最後に age を更新したリソースフレームの番号。未抽出は UINT64_MAX。

    /// @name マテリアル
    /// @{
    /// @note .mat への参照。空なら組み込みの Decal.hlsl と下のテクスチャ / 色で描く。
    ///
    /// @note 着弾痕・血痕は「テクスチャを 1 枚貼って薄める」用途が大半なので、.mat を必須に
    /// @note せず組み込みで描ける。.mat はメッシュ材質と同じ形式を使い回し、
    /// @note render_path = "decal" で用途だけ区別する (専用形式にすると二重管理になる)。
    std::string materialPath; ///< デカール用 .mat の参照。空なら組み込みシェーダーを使う。
    /// @}

    /// @name テクスチャ (materialPath が空のときだけ使う)
    /// @{
    std::string albedoTexPath;      ///< ベースカラーと不透明度のテクスチャ参照。組み込み描画の t0 に結合する。
    std::string normalTexPath;      ///< 投影する法線テクスチャの参照。組み込み描画の t1 に結合する。
    std::string emissiveTexPath;    ///< 投影する発光テクスチャの参照。組み込み描画の t3 に結合する。
    /// @}

    /// @name サーフェスパラメータ (materialPath が空のときだけ使う)
    /// @{
    float albedoColor[4]   = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 組み込み描画のテクスチャに掛ける RGBA 色。
    float normalStrength   = 1.0f; ///< 組み込みの法線テクスチャが受け面の法線を変える強さ。
    /// @}

    /// @name 角度フェード
    /// @{
    /// @note 受け面の法線が投影軸から傾くほどデカールを薄くする。
    /// @note OBB 投影は斜めな面でテクスチャが伸び、壁と床の角をまたぐ痕として露見する
    /// @note (最も目立つ破綻)。投影ボリュームと一体で決まる値なので .mat 側には置かず、
    /// @note 壁用・床用で別々に調整できるようにする。
    float angleFadeStrength = 1.0f; ///< 0 = フェードなし
    float angleFadeDegrees  = 70.0f; ///< これ以上寝た面では完全に消える [0, 89]
    /// @}

    /// @name エミッシブ (materialPath が空のときだけ使う)
    /// @{
    float emissiveColor[3] = { 1.0f, 1.0f, 1.0f }; ///< 組み込み描画の発光に掛ける RGB 色。
    float emissiveScale    = 0.0f; ///< 組み込み描画の発光強度。0 で発光を加えない。
    /// @}

    /// @name ライフタイム
    /// @{
    float lifetime = -1.0f; ///< < 0 で永続
    float fadeTime = 1.0f; ///< 消える前のフェード時間 (秒)
    float age      = 0.0f; ///< DecalPass が毎フレーム加算する

    /// @note 出現時のフェード時間 [秒]。0 で «いきなり全濃度» (既定 = 従来の挙動)。
    ///
    /// @note 永続デカール (lifetime < 0) でも効く。DecalPass は fadeInTime > 0 か
    /// @note フリップブックが有効な永続デカールに限り age を進める (常に進めると
    /// @note 編集中に age がシーン差分として増え続ける)。
    float fadeInTime = 0.0f; ///< 出現時のフェード時間（秒）。0 で即座に設定濃度を適用する。

    /// @note 不透明度の倍率 [0, 1]。ライフタイムフェードと同じ場所 (DecalCB::alpha) へ掛かる。
    ///
    /// @note albedoColor は .mat 割り当て時に効かなくなるため、VFX カーブやスクリプトが
    /// @note 毎フレーム書く先として投影側 (DecalCB) にこの倍率を持つ。毎フレーム動く量なので
    /// @note シーンへは保存しない (オーサリング時の濃さは albedoColor / .mat の tint が正本)。
    float opacity  = 1.0f; ///< 材質とライフタイムフェードに掛ける実行時の不透明度倍率（0〜1）。
    /// @}

    /// @name フリップブック (コマ送り)
    /// @{
    /// @note 1 枚のアトラスへ横並びに詰めたコマを時間で進める «痕そのものが変化する» 絵。
    /// @note コマ番号は共有実体の .mat ではなく投影側 (DecalCB) に置く
    /// @note (.mat に置くと同じ .mat の痕が全部同じコマになる)。
    /// @note frameCount <= 1 で無効 (UV は素通し = 従来と同じ絵)。
    int   frameCount   = 0; ///< アトラス内のコマ総数。1 以下でコマ送りを無効にする。
    int   framesPerRow = 1; ///< アトラスの横方向のコマ数。縦の段数は frameCount から切り上げで決まる。
    /// @note [fps]。0 なら «寿命いっぱいで 1 周» する (lifetime < 0 では進まない)。
    ///
    /// @note 0 は「消えるまでに終わる」動きを表す。秒数指定だと lifetime を触るたびに
    /// @note fps を計算し直すことになる。
    float frameRate    = 0.0f; ///< コマ送り速度（fps）。0 なら有限の寿命内で 1 周する。
    /// @note 最後のコマまで行ったあと先頭へ戻る。false なら最後のコマで止まる (既定)。
    /// @note 焦げ・傷は «進んで止まる»、電気の走る痕は «回り続ける»。
    bool  frameLoop    = false; ///< 最後のコマの次に先頭へ戻る。false では最後のコマを保つ。
    /// @}

    /// @name 重なりの前後
    /// @{
    /// @note 小さいほど先に描く (= 後ろになる)。同値なら GameObject の走査順のまま。
    ///
    /// @note デカールは深度を書かず順番どおり合成するだけなので、これが無いと重なる痕の
    /// @note 前後が Hierarchy の並び順でしか決まらず「血だまりの上に足跡」を作れなかった。
    int sortOrder = 0; ///< デカールの合成順。小さい値から描く。
    /// @}

    /// @name レイヤーフィルタ
    /// @{
    /// @note デカールを受け取るレイヤーマスク。このマスクに含まれない GameObject には投影しない。
    fbzz::LayerMask receiverLayerMask = fbzz::Layer::Everything; ///< 投影を受けるオブジェクトのレイヤーマスク。
    /// @}

    /// @name マテリアルのこのデカールだけの上書き (ランタイム専用)
    /// @{
    /// @note .mat は全デカールが共有する実体なので、個体差分はここに持つ (共有は .mat、
    /// @note 差分はここ)。着弾ごとに変わる量なのでシーンへは保存しない。
    /// @note スクリプトからは decal.SetMaterialFloat() などで書く。
    std::unordered_map<std::string, std::vector<float>> materialParamOverrides; ///< このデカールだけで上書きする材質パラメータ名と数値列。
    std::unordered_map<std::string, std::string>        materialTextureOverrides; ///< このデカールだけで上書きするテクスチャスロット名とアセット参照。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Decal"; }
    /// @brief 面の節 (色・法線・角度フェード・発光) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectSurfaceAndFade(IReflector& r)
    {
        r.Section("Surface");
        r.Field("albedoR",         albedoColor[0]);
        r.Field("albedoG",         albedoColor[1]);
        r.Field("albedoB",         albedoColor[2]);
        r.Field("albedoA",         albedoColor[3]);
        SpecField(r, "normalStrength", normalStrength, FieldSpec{}.Label("Normal Strength").Gauge(0.0f, 2.0f));

        // 行に複数アイテムがあるため、ホバーの説明はゲージ自身が扱う (FieldSpec の Tip)。
        r.Section("Angle Fade");
        SpecField(r, "angleFadeStrength", angleFadeStrength,
            FieldSpec{}.Label("Angle Fade").Gauge(0.0f, 1.0f)
                .Tip("Fades the decal the more the receiving surface tilts away from the projection axis (0 = disabled).\n"
                     "OBB projection onto a slanted surface stretches the texture into long streaks.\n"
                     "This is the most conspicuous decal artifact: bullet marks and blood stains show up as \"stretched smears\"\n"
                     "the moment they cross the corner of a wall and floor."));
        SpecField(r, "angleFadeDegrees", angleFadeDegrees,
            FieldSpec{}.Label("Fade Limit (deg)").Gauge(0.0f, 89.0f).Format("%.0f\xc2\xb0")
                .Tip("On surfaces lying flatter than this, the decal vanishes completely."));

        r.Section("Emissive");
        r.Field("emissiveR",       emissiveColor[0]);
        r.Field("emissiveG",       emissiveColor[1]);
        r.Field("emissiveB",       emissiveColor[2]);
        SpecField(r, "emissiveScale", emissiveScale, FieldSpec{}.Label("Emissive Scale").Step(0.01f).Range(0.0f, 100.0f));
    }

    /// @brief 寿命の節 (寿命・フェード・経過時間) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectLifetime(IReflector& r)
    {
        // 値で書式が変わる行 (永続・即時・自動) は、数字の代わりに意味を文字で見せる。数値の変換指定を含まない書式は許される。
        r.Section("Lifetime");
        SpecField(r, "lifetime", lifetime,
            FieldSpec{}.Label("Lifetime (s)").Step(0.1f).Range(-1.0f, 3600.0f)
                .Format(lifetime < 0.0f ? "Permanent" : "%.1f s"));
        SpecField(r, "fadeTime", fadeTime,
            FieldSpec{}.Label("Fade Time (s)").Step(0.05f).Range(0.0f, 60.0f)
                .Tip("Fade time before it disappears. Has no effect when Lifetime is Permanent."));
        SpecField(r, "fadeInTime", fadeInTime,
            FieldSpec{}.Label("Fade In (s)").Step(0.05f).Range(0.0f, 60.0f)
                .Format(fadeInTime <= 0.0f ? "Instant" : "%.2f s")
                .Tip("Time over which it darkens on appearance. 0 jumps straight to full density (old behavior).\n"
                     "Creates the process of a 'mark being made', such as a pool of blood spreading or scorching burning in.\n"
                     "Also works on Permanent decals."));
        // 経過時間は DecalPass が進める値で、編集は止める。
        SpecField(r, "age", age, FieldSpec{}.Label("Age (s)").Decimals(2).Unit(" s").Disabled());
    }

    /// @brief コマ送り・描画順・受け手のレイヤーマスクを登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectFlipbookAndSorting(IReflector& r)
    {
        r.Section("Flipbook");
        SpecField(r, "frameCount", frameCount,
            FieldSpec{}.Label("Frame Count").Step(1.0f).Range(0.0f, 4096.0f)
                .Format(frameCount > 1 ? "%d" : "Off")
                .Tip("Number of frames packed into the atlas. 0 or 1 disables it (UV passes through).\n"
                     "Spreading scorch, drying blood, and progressing cracks can be made with textures alone.\n"
                     "Bilinear filtering picks up the neighboring frame at frame borders, so leave a margin around each frame."));
        // コマ送りが有効 (2 コマ以上) のときだけ、残りの行を出す。
        const bool flipbook = frameCount > 1;
        SpecField(r, "framesPerRow", framesPerRow,
            FieldSpec{}.Label("Frames Per Row").Step(1.0f).Range(1.0f, static_cast<float>(std::max(frameCount, 1)))
                .VisibleIf(flipbook)
                .Tip("Number of frames horizontally. The number of rows is the Frame Count rounded up."));
        SpecField(r, "frameRate", frameRate,
            FieldSpec{}.Label("Frame Rate").Step(0.5f).Range(0.0f, 240.0f)
                .Format(frameRate > 0.0f ? "%.1f fps" : "Fit lifetime")
                .VisibleIf(flipbook)
                .Tip("At 0 it plays one loop over the full Lifetime (it does not advance for Permanent).\n"
                     "If > 0, frames per second."));
        SpecField(r, "frameLoop", frameLoop,
            FieldSpec{}.Label("Frame Loop").VisibleIf(flipbook)
                .Tip("OFF: Stops at the last frame (scorches and scratches 'progress and remain')\n"
                     "ON : Returns to the first frame and repeats (marks of running electricity)"));

        r.Section("Sorting");
        SpecField(r, "sortOrder", sortOrder,
            FieldSpec{}.Label("Sort Order").Step(1.0f).Range(-1024.0f, 1024.0f)
                .Tip("Smaller values are drawn earlier = end up behind.\n"
                     "Decals do not write depth, so only the compositing order decides which is in front.\n"
                     "Decals with the same value keep the Hierarchy order."));

        r.Section("Receiver Layer Mask");
        // IReflector は uint32_t 非対応のため int 経由でシリアライズする。
        // ~0u (-1) も含め正しくラウンドトリップする。
        { int v = static_cast<int>(receiverLayerMask);
          r.Field("receiverLayerMask", v);
          receiverLayerMask = static_cast<fbzz::LayerMask>(static_cast<uint32_t>(v)); }
    
    }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        // 画面の並び (節・表示条件・値で変わる書式) は Inspector が宣言から描く。保存キーと呼び出し順は変えない。
        // 4 つの float を 1 つの色として見せる行 (albedo・emissive) と、保存しない opacity・レイヤーマスクのチェックボックスは
        // Inspector が selfDrawnKeys で飛ばして手書きする (InspectorEnvironment.cpp)。fadeTime は画面で fadeInTime の下に置くため同じ扱い。
        r.Field("enabled",         enabled);
        r.Section("Material");
        SpecField(r, "materialPath", materialPath,
            FieldSpec{}.Label("Material (.mat)").Files(".mat")
                .Tip("Only a .mat with render_path = \"decal\" can be used.\n"
                     "When empty, the built-in shader draws it with the texture and color below."));

        // .mat 指定時は組み込みの値が渡らない。Inspector はこの先 (Textures から Normal Strength まで) を灰色にする。
        // 拡張子は Editor の widgets::kTextureAssetFilter と同じ並びにすること (ReflectedInspectorParityTests が突き合わせる)。
        static constexpr const char* kTextureExtensions = ".fztex,.png,.jpg,.jpeg,.tga,.dds,.bmp,.hdr,.exr";
        r.Section("Textures");
        SpecField(r, "albedoTexPath", albedoTexPath, FieldSpec{}.Label("Albedo (t0)").Files(kTextureExtensions));
        SpecField(r, "normalTexPath", normalTexPath, FieldSpec{}.Label("Normal (t1)").Files(kTextureExtensions));
        SpecField(r, "emissiveTexPath", emissiveTexPath, FieldSpec{}.Label("Emissive (t3)").Files(kTextureExtensions));
        ReflectSurfaceAndFade(r);
        ReflectLifetime(r);
        ReflectFlipbookAndSorting(r);
    }
    /// @}
};

}
