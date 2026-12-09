/// @file    UIImage.hpp
/// @brief   UI スプライト描画コンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-23
///
/// @note 位置とサイズは GameObject::transform の local 値から読む。
/// @note Texture は ResourceHandle で参照し、AssetManager / ResourceManager が所有する。
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Engine/Scene/Components/UI/UIRect.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

/// @note Canvas 1 単位あたりのピクセル数。Sprite の pixelsPerUnit を UI の寸法へ直す基準。
/// @note UI 座標は Canvas ピクセルだが pixelsPerUnit は「ワールド 1m あたりのピクセル数」で桁が違う。
/// @note pixelsPerUnit = 100 の素材を「1px = 1 Canvas px」と定義して橋渡しする。
inline constexpr float kUIReferencePixelsPerUnit = 100.0f;

/// @note UIImage の塗り潰し基点。fillAmount < 1 のとき、どこを起点に残すかを決める。
/// @note 体力ゲージのように「左から減る」「下から伸びる」といった方向制御に使う。
///
/// @note 辺 (0-3) は Edge / Radial 360 / Radial 180 が、角 (4-7) は Radial 90 が使う。
/// @note 方式に合わない値は NormalizeFillOrigin が近い側へ寄せるので、組み合わせで壊れない。
enum class UIImageFillOrigin {
    Left        = 0, ///< @note 左端を固定し右側を削る (一般的な体力バー)
    Right       = 1, ///< @note 右端を固定し左側を削る
    Bottom      = 2, ///< @note 下端を固定し上側を削る (縦ゲージ)
    Top         = 3, ///< @note 上端を固定し下側を削る
    BottomLeft  = 4,
    TopLeft     = 5,
    TopRight    = 6,
    BottomRight = 7,
};

/// @note 塗り潰しの削り方。
/// @note Edge       … fillOrigin の反対側から直線的に削る
/// @note Radial 360 … 要素の中心を軸に一周させる (クールダウン表示)
/// @note Radial 180 … fillOrigin の辺の中点を軸に半周させる (半円ゲージ)
/// @note Radial 90  … fillOrigin の角を軸に四半周させる (扇形ゲージ)
/// @note 90/180 は軸が辺の中点や角へ移り、その形で要素全体をちょうど覆う。360 を部分利用しても同じ絵にはならない。
enum class UIImageFillMethod {
    Edge      = 0,
    Radial360 = 1,
    Radial180 = 2,
    Radial90  = 3,
};

/// @note 方式が受け付けない fillOrigin を、意味の近い値へ寄せる。
/// @note Radial 90 は角を、それ以外は辺を要求する。
[[nodiscard]] inline UIImageFillOrigin NormalizeFillOrigin(
    UIImageFillMethod method, UIImageFillOrigin origin)
{
    using Origin = UIImageFillOrigin;
    const bool isCorner = origin >= Origin::BottomLeft;
    if (method == UIImageFillMethod::Radial90) {
        if (isCorner) {
            return origin;
        }
        switch (origin) {
        case Origin::Left:
            return Origin::TopLeft;
        case Origin::Right:
            return Origin::TopRight;
        case Origin::Bottom:
            return Origin::BottomLeft;
        case Origin::Top:
            return Origin::TopLeft;
        default:
            return Origin::BottomLeft;
        }
    }
    if (!isCorner) {
        return origin;
    }
    switch (origin) {
    case Origin::BottomLeft:
        return Origin::Bottom;
    case Origin::BottomRight:
        return Origin::Bottom;
    case Origin::TopLeft:
        return Origin::Top;
    case Origin::TopRight:
        return Origin::Top;
    default:
        return Origin::Left;
    }
}

/// @note Simple は 1 枚を矩形いっぱいに伸ばす。
/// @note Sliced は Border を保ったまま中央だけを伸縮し、Tiled は原寸のまま敷き詰める。
enum class UIImageType {
    Simple = 0,
    Sliced = 1,
    Tiled  = 2,
};

/// @brief UI スプライト描画コンポーネント。
struct UIImage {
    /// @note 親のどこを基準に、自分のどこを合わせるか。既定は左上/左上で、
    /// @note アンカー導入前の挙動と同じ (UIRect.hpp 参照)。
    UIAnchor      anchoring{}; ///< 親の矩形を基準としてこの画像の矩形を配置するアンカー設定。
    /// @note .mat への参照。空なら組み込みの UISprite で描く。
    /// @note texturePath だけで済む用途が大半なので、素材を増やさずに済む既定。マテリアルは
    /// @note メッシュ材質と共有し、render_path = "ui" で UI 用途を区別する。
    std::string   materialPath = ""; ///< 描画に使う UI マテリアルの参照パス。空なら組み込みの材質。
    std::string   texturePath = ""; ///< 描画するテクスチャまたはスプライトを読み込むための参照パス。
    std::string   videoPath; ///< Play 中にループ再生する MP4。初回表示までは texturePath のポスターを使う。
    renderer::ResourceHandle<renderer::TextureTag> texture = {}; ///< 描画に使う解決済みテクスチャの非所有ハンドル。
    math::Vector4 color  = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 画像の各画素に乗算する RGBA 色。
    math::Vector2 uvMin  = { 0.0f, 0.0f }; ///< 通常描画で使うテクスチャ UV 矩形の最小端。
    math::Vector2 uvMax  = { 1.0f, 1.0f }; ///< 通常描画で使うテクスチャ UV 矩形の最大端。
    int           sortOrder = 0; ///< 同一 Canvas 内の描画順。値が大きい要素ほど手前に描画する。
    bool          enabled = true; ///< この画像を描画対象にするかどうか。
    /// @note 塗り潰し量 [0,1]。1 で矩形全体、0 で非表示。体力・スタミナゲージ等の進捗表現に使う。
    /// @note UISystem が描画時に矩形と UV を fillOrigin 方向へクリップする (transform.scale は変えない)。
    float             fillAmount = 1.0f; ///< 塗り潰しで残す画像の割合。0 は空、1 は全体。
    UIImageFillOrigin fillOrigin = UIImageFillOrigin::Left; ///< ゲージ画像をどの辺または点から塗り始めるか。
    UIImageFillMethod fillMethod = UIImageFillMethod::Edge; ///< ゲージ画像を直線または放射方向に塗る方式。
    /// @note Radial のときの回転方向。Edge では使わない。
    /// @note 90 / 180 では「軸から見てどちらの端から満ちるか」を決める (覆う範囲は同じ)。
    bool              fillClockwise = true; ///< 放射状の塗り潰しを時計回りへ進めるかどうか。
    UIImageType       imageType = UIImageType::Simple; ///< テクスチャを描画矩形へ配置する画像の描画方式。
    /// @note 9-slice の余白 (L,T,R,B ピクセル)。Sliced のときだけ効く。
    /// @note Sprite の Border は Sprite 型の .meta 専用のため、素の .png でも使えるようここに持つ。
    /// @note 全成分 0 (既定) なら Sprite Editor の Border へ譲る (EffectiveBorder 参照)。
    math::Vector4     border = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< スライス描画で固定する四辺の幅。スプライトのピクセル単位。
    /// @note Border とタイルの描画寸法をこの値で割る。1 なら元画像のピクセル寸法どおり。
    /// @note 低解像度の素材を大きな画面で使うとき、素材を作り直さずに角とタイルだけ拡大できる。
    float             pixelsPerUnitMultiplier = 1.0f; ///< スプライトから描画サイズを換算するときの pixelsPerUnit の倍率。
    /// @name マテリアルのこの要素だけの上書き (ランタイム専用)
    /// @{
    /// @note .mat は参照する全要素の共有実体のため、要素ごとの差分はここに持つ。値は毎フレーム
    /// @note 動く量 (HP・充填率等) なのでシーンへは保存せず、ui.SetMaterialFloat() 等で書く。
    std::unordered_map<std::string, std::vector<float>> materialParamOverrides; ///< マテリアルの数値パラメーター名から要素固有の上書き値を引く表。
    std::unordered_map<std::string, std::string>        materialTextureOverrides; ///< マテリアルのテクスチャパラメーター名から要素固有の参照パスを引く上書き表。

    /// @note ランタイム専用: この要素だけ一時的に別の絵で描く (UIButton の状態別スプライト)。
    /// @note texturePath は人が指定しシーンに保存される値なので直接書き換えない。差し替えは
    /// @note 描画側の一時的な上書きとして別フィールドに持つ。
    std::string   overrideTexturePath = {}; ///< 状態や実行時入力によって使用する、テクスチャ参照の上書きパス。
    bool          hasTextureOverride = false; ///< 割り当て済みテクスチャに対して実行時の上書きがあるかどうか。

    std::string   loadedTexturePath = {}; ///< ランタイム専用: 最後にロードしたパスをキャッシュし、毎フレームの Textures().Load を回避する。
    math::Vector2 resolvedSpriteUvMin = { 0.0f, 0.0f }; ///< Spriteサブアセット参照時に.metaから解決したUV。通常TextureではuvMin/uvMaxを使う。
    math::Vector2 resolvedSpriteUvMax = { 1.0f, 1.0f }; ///< 解決済みスプライトのアトラス上の UV 矩形の最大端。
    math::Vector4 resolvedSpriteBorder = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< 左・上・右・下の順 [px]。
    math::Vector2 resolvedTextureSize = { 0.0f, 0.0f }; ///< 解決済みテクスチャを配置する際に参照する画像サイズ [ピクセル]。
    /// @note 切り抜き (Sprite なら矩形、通常テクスチャなら画像全体) のピクセル寸法。
    /// @note Tiled の 1 タイル分の大きさと、Inspector の Set Native Size がこれを読む。
    math::Vector2 resolvedSizePixels = { 0.0f, 0.0f }; ///< 描画サイズ換算に使う解決済みスプライト矩形の幅と高さ [ピクセル]。
    bool          hasResolvedSprite = false; ///< 描画時に使えるスプライトの情報を解決済みかどうか。

    bool overrideThemeColor = false; ///< テーマ色よりもこの画像の色を優先するかどうか。

    /// @brief ピクセル矩形をテクスチャ全体に対する UV の組へ変換する。
    /// @note スクリプトからスプライトシートの切り抜き範囲を設定するときに使う。
    /// @param[in] x 矩形の左端 [px]。
    /// @param[in] y 矩形の上端 [px]。
    /// @param[in] w 矩形の幅 [px]。
    /// @param[in] h 矩形の高さ [px]。
    /// @param[in] texW テクスチャの幅 [px]。
    /// @param[in] texH テクスチャの高さ [px]。
    /// @return 左上の UV と右下の UV の組。
    static std::pair<math::Vector2, math::Vector2> PixelRectToUV(
        float x, float y, float w, float h, float texW, float texH)
    {
        return { { x / texW, y / texH }, { (x + w) / texW, (y + h) / texH } };
    }

    /// @note 実際に描く絵のパス。上書き中はそちら、それ以外は指定された texturePath。
    [[nodiscard]] const std::string& EffectiveTexturePath() const
    {
        return hasTextureOverride ? overrideTexturePath : texturePath;
    }

    /// @note 実際に 9-slice へ使う余白 (元画像のピクセル単位)。border が既定値のままなら
    /// @note Sprite Editor で切った Border を使う。
    [[nodiscard]] math::Vector4 EffectiveBorder() const
    {
        const bool authored = border.x > 0.0f || border.y > 0.0f
                           || border.z > 0.0f || border.w > 0.0f;
        return authored ? border : resolvedSpriteBorder;
    }

    /// @note 元画像のピクセル寸法を描画ピクセルへ直す係数。
    [[nodiscard]] float UnitScale() const
    {
        return pixelsPerUnitMultiplier > 0.0f ? 1.0f / pixelsPerUnitMultiplier : 1.0f;
    }

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "UIImage"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled",     enabled);
        r.Field("overrideThemeColor", overrideThemeColor);
        r.Tooltip("Use this image's local tint instead of the Canvas theme.");
        anchoring.Reflect(r);
        r.Field("materialPath", materialPath);
        r.Tooltip("UI material (.mat). Empty uses the built-in sprite rendering."
                  "Only a material with render_path = \"ui\" can be used");
        r.Field("texturePath", texturePath);
        r.FileField("videoPath", videoPath, ".mp4", "Background video looped during Play");
        r.ColorField("color",       color);
        r.Field("uvMin",       uvMin);
        r.Field("uvMax",       uvMax);
        r.Field("sortOrder",   sortOrder);
        static constexpr const char* kImageTypeLabels[] = { "Simple", "Sliced", "Tiled" };
        int type = static_cast<int>(imageType);
        r.Enum("imageType", type, kImageTypeLabels);
        type = (type < 0 || type > 2) ? 0 : type;
        imageType = static_cast<UIImageType>(type);

        r.FieldIf("border", border, imageType != UIImageType::Simple,
                  "9-slice margins (pixels for left, top, right, bottom)."
                  "If left at 0, the Border cut in the Sprite Editor is used."
                  "In Tiled, only the inside of the margins is tiled");
        r.FieldIf("pixelsPerUnitMultiplier", pixelsPerUnitMultiplier,
                  imageType != UIImageType::Simple,
                  "Divides the drawn size of the Border and the tiles by this value."
                  "1 keeps the original image's pixel size, 2 halves it");
        if (pixelsPerUnitMultiplier <= 0.0f) {
            pixelsPerUnitMultiplier = 1.0f;
        }

        r.FloatRange("fillAmount", fillAmount, 0.0f, 1.0f);
        static constexpr const char* kFillMethodLabels[] = {
            "Edge", "Radial 360", "Radial 180", "Radial 90" };
        int method = static_cast<int>(fillMethod);
        r.Enum("fillMethod", method, kFillMethodLabels);
        method = (method < 0 || method > 3) ? 0 : method;
        fillMethod = static_cast<UIImageFillMethod>(method);
        // 角は Radial 90 専用。他の方式で選ばれたら下の Normalize が辺へ戻す。
        static constexpr const char* kFillOriginLabels[] = {
            "Left", "Right", "Bottom", "Top",
            "Bottom Left", "Top Left", "Top Right", "Bottom Right" };
        int fill = static_cast<int>(fillOrigin);
        r.Enum("fillOrigin", fill, kFillOriginLabels);
        fill = (fill < 0 || fill > 7) ? 0 : fill;
        fillOrigin = NormalizeFillOrigin(fillMethod, static_cast<UIImageFillOrigin>(fill));
        r.FieldIf("fillClockwise", fillClockwise,
                  fillMethod != UIImageFillMethod::Edge,
                  "Which direction to fill in, starting from fillOrigin");
    }
    /// @}
};

}
