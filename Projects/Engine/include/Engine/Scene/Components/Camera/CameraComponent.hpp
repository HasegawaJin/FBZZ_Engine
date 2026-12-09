/// @file    CameraComponent.hpp
/// @brief   カメラの投影・カリング・背景色。位置と回転は Transform が正本。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#pragma once
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Engine/Scene/Rendering/CameraCullingSettings.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::scene {

/// @brief 描画の視点を定めるカメラのコンポーネント。投影・クリップ距離・描画するレイヤーを持つ。
struct CameraComponent {
    float fovY    = 60.0f; ///< 垂直視野角 [度]。
    /// @note RenderSystem の viewport aspect と同期。Script の座標変換 API が同じ投影行列を
    /// @note 再現できるよう Scene 側にも保持する。
    float aspectRatio = 16.0f / 9.0f;
    float nearZ   = 0.1f; ///< ニアクリップ距離 [m]。
    float farZ    = renderer::DEFAULT_CAMERA_FAR_Z; ///< ファークリップ距離 [m]。
    bool  isMain  = true; ///< メインカメラか。メインのカメラが描画に使われる。
    bool  enabled = true; ///< このカメラを使うか。
    fbzz::LayerMask cullingMask = fbzz::Layer::Everything; ///< 描画するレイヤーのマスク。

    /// @note 何も描かれていない画素に残る色 (HDR ターゲットのクリア値)。
    /// @note 空を描くシーンでは空が上書きするため見えない。RGB は 1 を超えてよい。
    ///
    /// @note RenderSettings (プロジェクト共通) ではなく cullingMask と同じ粒度でカメラごとに持つ。
    math::Vector4 backgroundColor = renderer::kDefaultBackgroundColor;

    /// @note 描き始めにバッファをどう初期化するか。詳細は renderer::CameraClearMode。
    /// @note DepthOnly は「前に描かれた絵の上に重ねる」ためのモードで、重ねる相手が
    /// @note 居ないカメラに指定すると前フレームの絵が残る。
    renderer::CameraClearMode clearMode = renderer::CameraClearMode::SolidColor;

    /// @name カリング設定
    /// @{
    /// @note フラスタム / オクルージョンの可否は cullingMask と同じ粒度でカメラごとに持つ
    /// @note (RenderSettings 共通だとゲームカメラとサブカメラで別判断ができない)。

    /// @note false にするとバウンディング球の視錐台テストを行わず、全オブジェクトを提出する。
    /// @note 消失の原因がカリングか別要因かを 1 クリックで切り分けるためのスイッチ。
    bool  frustumCulling = true;

    /// @note CPU ソフトウェアオクルージョンカリング (OcclusionCuller) の有無。
    /// @note 閉メッシュ内部の球と不透明被覆を証明できる静的材質だけを遮蔽者として使う。既定 false。
    /// @see Docs/design/occlusion-culling.md
    bool  occlusionCulling = false;

    /// @note 全バウンディング球へ加算するワールド単位の余白 [m]。
    /// @note 現在姿勢と葉変位を含む外接球へ追加し、遮蔽者の内接球には加算しない。
    float cullingBoundsPadding = 0.0f;

    /// @note 描画距離の上限 [m]。0 以下で無効 (farZ まで描く)。
    /// @note farZ を縮めると深度分解能の配分が変わり Z ファイティングや影品質まで動くため、
    /// @note 投影行列に触れずに描画距離だけを削るための値。
    float maxDrawDistance = 0.0f;

    float layerCullDistances[kCullLayerCount] = {}; ///< レイヤーごとの描画距離上書き [m]。0 以下の要素は maxDrawDistance を使う。

    bool  cullDistanceSpherical = true; ///< 距離の測り方。true = カメラからの球距離、false = 視線方向の深度距離。

    /// @note バウンディング球の画面高さ比がこの値未満なら描かない。0 以下で無効。
    /// @note 単位は LODLevel::screenRelativeHeight と同じ (0.01 = 画面高さの 1%)。
    /// @note LODGroup は設定済みオブジェクトにしか効かない。これはシーン全体への一律の保険で、
    /// @note LOD 未設定アセットが遠景で 1 ピクセル未満の DrawCall を出し続けるのを止める。
    float smallObjectScreenHeight = 0.0f;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Camera"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 表示名・刻み・範囲・説明は Inspector が読む。保存キーと並びは変えない。
        // Clear / Background / Culling Mask / Distance Mode は専用の部品が要るため、Inspector が行の合間に自分で描く。
        SpecField(r, "isMain", isMain, FieldSpec{}.Label("Is Main"));
        SpecField(r, "fovY", fovY, FieldSpec{}.Label("FOV").Step(0.5f).Range(1.0f, 170.0f));
        // 縦横比は RenderSystem が毎フレーム同期する値で、手書き Inspector でも出していなかった。
        SpecField(r, "aspectRatio", aspectRatio, FieldSpec{}.VisibleIf(false));
        SpecField(r, "nearZ", nearZ, FieldSpec{}.Label("Near").Step(0.001f).Range(0.001f, 10.0f));
        SpecField(r, "farZ", farZ, FieldSpec{}.Label("Far").Step(10.0f).Range(1.0f, 100000.0f).Decimals(0).Unit(" m"));
        int cullingMaskValue = static_cast<int>(cullingMask);
        r.Field("cullingMask", cullingMaskValue);
        cullingMask = static_cast<fbzz::LayerMask>(cullingMaskValue);
        SpecField(r, "frustumCulling", frustumCulling,
            FieldSpec{}.Label("Frustum Culling")
                .Tip("Skip objects whose bounding sphere is outside the view frustum.\n"
                     "Turn OFF to check whether a missing object was culled or failed for\n"
                     "another reason (material / lodVisible / disabled renderer).\n"
                     "Applies to meshes, skinned meshes, terrain and water chunks."));
        SpecField(r, "occlusionCulling", occlusionCulling,
            FieldSpec{}.Label("Occlusion Culling")
                .Tip("Cull objects hidden behind opaque geometry in this view.\n"
                     "Indirect and Mesh modes also use a GPU depth prepass and Hi-Z.\n"
                     "Analysis > Rendering shows CPU rejections and GPU candidates."));
        // 余白は「バインドポーズ球からはみ出すモーション」への実務的な逃げ道。
        // Inspector からしか触れないと気付けないので、意図をツールチップに残す。
        SpecField(r, "cullingBoundsPadding", cullingBoundsPadding,
            FieldSpec{}.Label("Culling Bounds Padding").Step(0.05f).Range(0.0f, 50.0f).Decimals(2).Unit(" m")
                .Tip("Extra radius added to every bounding sphere before culling.\n"
                     "Skinned mesh bounds come from the bind pose, so poses that reach far\n"
                     "out (big swings, long weapons) can pop out at the screen edge.\n"
                     "0 = no padding. 0.5-2 m is usually enough for humanoid characters."));
        SpecField(r, "maxDrawDistance", maxDrawDistance,
            FieldSpec{}.Label("Max Draw Distance").Step(1.0f).Range(0.0f, 100000.0f).Decimals(0).Unit(" m")
                .Tip("Stop drawing objects past this distance. 0 = draw up to Far.\n"
                     "Kept separate from Far on purpose: shrinking Far changes how depth\n"
                     "precision is distributed and moves Z-fighting and shadow quality with it.\n"
                     "This only skips draws, the projection matrix is untouched."));
        r.Field("cullDistanceSpherical", cullDistanceSpherical);
        SpecField(r, "smallObjectScreenHeight", smallObjectScreenHeight,
            FieldSpec{}.Label("Small Object Culling").Step(0.0005f).Range(0.0f, 0.5f).Decimals(4)
                .Tip("Skip objects whose bounding sphere covers less than this fraction of the\n"
                     "screen height. Same unit as LOD Group's Screen Relative Height.\n"
                     "LOD Groups only affect the objects you set them up on; this is the\n"
                     "scene-wide safety net that stops un-LODed assets from issuing draw calls\n"
                     "for sub-pixel geometry in the distance.\n"
                     "0 = disabled. 0.002-0.01 is a usual starting range."));
        int clearModeValue = static_cast<int>(clearMode);
        static constexpr const char* CLEAR_MODES[] = { "Solid Color", "Depth Only" };
        r.Enum("clearMode", clearModeValue, CLEAR_MODES);
        clearMode = static_cast<renderer::CameraClearMode>(
            clearModeValue < 0 || clearModeValue > 1 ? 0 : clearModeValue);
        r.ColorField("backgroundColor", backgroundColor);
        // layerCullDistances は固定長配列で IReflector に対応する Field が無い。
        // 永続化は SceneSerializer が配列として書き出す。
    }
    /// @}
};

}
