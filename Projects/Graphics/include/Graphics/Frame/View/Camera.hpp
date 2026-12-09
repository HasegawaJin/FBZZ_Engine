/// @file    Camera.hpp
/// @brief   ビュー・プロジェクション行列とカメラ姿勢、および描画開始時の背景色。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#pragma once
#include <Graphics/Api.hpp>

#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>

namespace fbzz::math {
struct Ray;
struct Vector2;
}

namespace fbzz::renderer {

/// @brief 何も描かれていない画素の色。HDR レンダーターゲットのクリア値。
/// @note Forward / Deferred / CameraComponent の既定値 3 か所が同じ色でなければならない。
/// @note       別々に書くと «描画パスによって色が違う» 壊れ方をする。
inline constexpr math::Vector4 kDefaultBackgroundColor = { 0.005f, 0.005f, 0.02f, 1.0f };

/// @note 8 km 級のマップを対角やマップ外から見渡せる既定の遠クリップ距離 [m]。
inline constexpr float DEFAULT_CAMERA_FAR_Z = 24000.0f;

/// @brief 描画を始めるときにバッファをどう初期化するか。
enum class CameraClearMode : uint8_t {
    /// @brief カラーを backgroundColor で塗り、深度もリセットする。単独カメラの既定。
    SolidColor = 0,
    /// @brief カラーには触れず、深度だけリセットする。前に描かれた絵の上に重ねるためのモード。
    /// @note 深度リセットにより、後から描いたものは前の絵の奥行きに関係なく手前に出る
    /// @note       (一人称の武器が壁にめり込まないのはこれ)。
    /// @note «自分より前に誰かが描いている» ことが前提。単独カメラに指定すると、hdrRT は
    /// @note       フレーム間で使い回すため前フレームの絵が残像として残る。重ねる相手を用意すること。
    DepthOnly = 1,
};

enum class ProjectionMode : uint8_t {
    /// @brief 遠近感のある通常の射影。
    Perspective = 0,
    /// @brief 平行投影。奥行きで大きさが変わらないため、Front / Top / Side からの寸法合わせに使う。
    /// @note m_fovY の代わりに m_orthoHeight が画角を決める。
    Orthographic = 1,
};

/// @brief ProjectionMode ごとの性質。射影の種別による分岐はここから引き、呼び出し側で == を書かない。
struct ProjectionModeTraits {
    bool  orthographic;     ///< 平行投影か。距離による拡縮・視線方向の求め方が変わる。
    float shaderFlag;       ///< シェーダー定数 (isOrthographic 等) へ渡す 0 / 1。
    const char* displayName; ///< UI 表示名。
};

/// @brief ProjectionMode の性質表。添字は列挙値。種別の一覧は列挙の定義とこの表の 2 か所だけに書く。
inline constexpr ProjectionModeTraits PROJECTION_MODE_TRAITS[2] = {
    /* Perspective  */ {false, 0.0f, "Perspective"},
    /* Orthographic */ {true,  1.0f, "Orthographic"},
};

/// @brief 指定射影モードの性質を返す。
constexpr const ProjectionModeTraits& GetProjectionModeTraits(ProjectionMode mode) noexcept
{
    return PROJECTION_MODE_TRAITS[static_cast<size_t>(mode)];
}

/// @brief 平行投影か。
constexpr bool IsOrthographicProjection(ProjectionMode mode) noexcept
{
    return GetProjectionModeTraits(mode).orthographic;
}

static_assert(static_cast<int>(ProjectionMode::Perspective) == 0 && static_cast<int>(ProjectionMode::Orthographic) == 1,
    "ProjectionMode enumerator values must match the saved values");
static_assert(!IsOrthographicProjection(ProjectionMode::Perspective) && IsOrthographicProjection(ProjectionMode::Orthographic));
static_assert(GetProjectionModeTraits(ProjectionMode::Perspective).shaderFlag == 0.0f
    && GetProjectionModeTraits(ProjectionMode::Orthographic).shaderFlag == 1.0f);

/// @brief クリップ空間へ写す行列の深度を反転する (z' = w - z)。xy と w は変えない。
/// @note Reversed-Z の深度バッファへ、通常の Z で組まれた行列 (UI のキャンバス等) を描くときに使う。
/// @note       NDC 深度 0 (最手前) は 1 へ、1 (最遠) は 0 へ移る。
[[nodiscard]] inline math::Matrix4 ReverseClipDepth(const math::Matrix4& toClip)
{
    math::Matrix4 result = toClip;
    for (int col = 0; col < 4; ++col) {
        result.m[2][col] = toClip.m[3][col] - toClip.m[2][col];
    }
    return result;
}

class Camera {
public:
    /// @brief ワールド空間からビュー空間への変換行列を返す。
    FBZZ_GRAPHICS_API math::Matrix4 GetViewMatrix()       const;
    /// @brief CPU 側で使う射影。深度は near → 0、far → 1 (視錐台・レイ・スクリーン座標変換の前提)。
    FBZZ_GRAPHICS_API math::Matrix4 GetProjectionMatrix() const;
    /// @brief CPU 側で使う射影を掛けたビュー射影行列を返す。
    FBZZ_GRAPHICS_API math::Matrix4 GetViewProjection()   const;
    /// @brief GPU へ送る射影。カメラ視点の深度バッファは Reversed-Z なので near → 1、far → 0。
    /// @note xy と w は GetProjectionMatrix と同じ。深度バッファ (RenderTargetDesc::reversedZ) へ
    /// @note       描く・読むシェーダーに渡す行列はすべてこちらから作る。
    /// @see https://docs.unity3d.com/ScriptReference/GL.GetGPUProjectionMatrix.html (Unity, GL.GetGPUProjectionMatrix)
    FBZZ_GRAPHICS_API math::Matrix4 GetGpuProjectionMatrix() const;
    /// @brief GPU へ送るビュー射影行列を返す。深度は GetGpuProjectionMatrix と同じ Reversed-Z。
    FBZZ_GRAPHICS_API math::Matrix4 GetGpuViewProjection()   const;

    /// @brief ビューポート内のピクセルを通るワールド空間の選択レイを作る。
    /// @param[in] pixel ビューポート左上からの座標 [px]。右と下が正。
    /// @param[in] viewportSize 描画領域の幅と高さ [px]。どちらも正であること。
    /// @return 正規化した方向を持つレイ。透視投影ではカメラ位置、正投影では指定ピクセルの近平面上を始点とする。
    [[nodiscard]] FBZZ_GRAPHICS_API math::Ray MakeScreenRay(
        const math::Vector2& pixel, const math::Vector2& viewportSize) const;

    /// @brief カメラの前方向 (ワールド空間・正規化) を返す。
    FBZZ_GRAPHICS_API math::Vector3 GetForward() const;
    /// @brief カメラの右方向 (ワールド空間・正規化) を返す。
    FBZZ_GRAPHICS_API math::Vector3 GetRight()   const;
    /// @brief カメラの上方向 (ワールド空間・正規化) を返す。
    FBZZ_GRAPHICS_API math::Vector3 GetUp()      const;

    /// @brief 指定したワールド位置を向くようにカメラの向きを変える。
    /// @param[in] target 注視点 (ワールド空間 [m])。
    FBZZ_GRAPHICS_API void LookAt(const math::Vector3& target);

    /// @note ビュー行列の原点となる、世界空間での視点の位置。
    math::Vector3    m_position = { 0.0f, 0.0f, -10.0f };
    /// @note カメラの前・右・上を世界空間へ向ける回転。
    math::Quaternion m_rotation;

    /// @note 透視投影の縦の画角（度）。投影行列を組むときにラジアンへ変換する。
    float m_fovY   = 60.0f;
    /// @note 描画領域の幅 ÷ 高さ。縦の画角を固定したまま、横に映る範囲を決める。
    float m_aspect = 16.0f / 9.0f;
    /// @note 手前のクリップ面までの距離（m）。これより近い面は投影の範囲外になる。
    float m_near   = 0.1f;
    /// @note 奥のクリップ面までの距離（m）。深度の向きを反転しても、世界空間での意味は同じ。
    float m_far    = DEFAULT_CAMERA_FAR_Z;

    /// @note 遠くの物体を小さく映すか、距離によらず同じ大きさで映すかを選ぶ。
    ProjectionMode m_projection = ProjectionMode::Perspective;
    /// @brief Orthographic のときに映る縦幅 (ワールド単位)。横幅は m_aspect 倍。
    /// @note 半分でなく全体を持つのは、ビューポート上の「1 画面に何 m 入るか」がそのまま値になり
    /// @note       地形サイズやアリーナ直径と直接見比べられるため。
    float m_orthoHeight = 20.0f;

    /// @brief このカメラで描き始めるときの背景色。何も写らない画素に残る色。
    /// @note RGB は 1 を超えてよい (HDR ターゲットへそのまま入る)。m_clearMode が DepthOnly の
    /// @note       ときは使われない。空 (Sky) を描くシーンでは空が上書きするため見えない。
    math::Vector4 m_backgroundColor = kDefaultBackgroundColor;

    /// @note このカメラが描画を始めるとき、前のカメラの色を残すか背景色で消すかを決める。
    CameraClearMode m_clearMode = CameraClearMode::SolidColor;
};

} // namespace fbzz::renderer
