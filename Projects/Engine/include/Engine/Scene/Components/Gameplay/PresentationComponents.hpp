/// @file    PresentationComponents.hpp
/// @brief   2Dスプライト、線、ビルボード、投影表示に使う汎用描画Component。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Scene/ControlPoints/ControlPointModes.hpp>
#include <Engine/Reflection/References/ObjectReference.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::scene {

/// @note CPU で組み直すメッシュを 2 枚持ち、書くたびに入れ替える置き場。
/// @note PresentationSystem が Sprite / Line の帯を焼くのに使う (シーンへは保存しない)。
/// @note 2 枚必要: DX12 は BeginFrame が 2 フレーム前のフェンスまでしか待たないため、1 枚だと
/// @note GPU が読んでいる最中の頂点を上書きする (DX11 は WRITE_DISCARD で無害、DX12 でのみ壊れる)。
/// @note 焼くたびにバッファを作り直すと CPU 時間が掛かるため、既存バッファを再利用する。unique_ptr の単独所有で、
/// @note 複製時は「まだ焼いていない」状態から始める (次フレームで焼き直す)。所有者は常に 1 つなので shared_ptr は不要。
struct DoubleBufferedMesh {
    std::unique_ptr<renderer::Mesh> slots[2]; ///< CPU で組み直したメッシュ。書くたびに入れ替えて、GPU が読んでいる側を上書きしない。
    std::size_t signature = 0; ///< 入力が変わっていないかの判定に使う。変わらなければ書き直さない。
    std::vector<float> geometryInputs; ///< 頂点生成に使った全値を順序付きで保持する。candidate は毎更新の比較用領域を再利用する。
    std::vector<float> candidateInputs; ///< 今回の入力を並べた比較用領域。geometryInputs と比べて変化を判定し、毎更新で再利用する。
    bool geometryValid = false; ///< geometryInputs に対応するメッシュが焼けているか。
    std::uint32_t current = 0; ///< 今 slots のどちらを描いているか。

    /// @brief 空のバッファを作る。
    DoubleBufferedMesh() = default;
    /// @brief 保持するメッシュを破棄する。
    FBZZ_ENGINE_API ~DoubleBufferedMesh();
    /// @brief メッシュを引き取る。
    /// @param[in,out] other 移動元。移動後は空になる。
    FBZZ_ENGINE_API DoubleBufferedMesh(DoubleBufferedMesh&& other) noexcept;
    /// @brief メッシュを引き取り、現在の内容を捨てる。
    /// @param[in,out] other 移動元。移動後は空になる。
    /// @return 自身への参照。
    FBZZ_ENGINE_API DoubleBufferedMesh& operator=(DoubleBufferedMesh&& other) noexcept;
    /// @brief メッシュと入力の記憶を破棄して、未焼きの状態へ戻す。
    FBZZ_ENGINE_API void Reset();

    /// @note コピーで中身を連れていかないのは、Component の複製・プレファブ展開が値コピーのため。
    /// @note GPU バッファまで写すと 2 つの GameObject が同じバッファへ交互に書き、片方が畳まれた
    /// @note 時点でもう片方が消えたバッファを描く。複製先は «まだ焼いていない» 状態から始める。
    DoubleBufferedMesh(const DoubleBufferedMesh&) {}
    /// @brief 自身の内容を初期状態へ戻す。コピー元の内容は引き継がない。
    /// @param[in] other コピー元。
    /// @return 自身への参照。
    DoubleBufferedMesh& operator=(const DoubleBufferedMesh& other)
    {
        if (this != &other) {
            Reset();
        }
        return *this;
    }

    /// @brief 現在描画に使うメッシュを返す。
    /// @return メッシュ。まだ無ければ nullptr。
    [[nodiscard]] renderer::Mesh* Current() const { return slots[current].get(); }
    /// @brief 現在の面にメッシュがあるか返す。
    [[nodiscard]] bool HasMesh() const { return static_cast<bool>(slots[current]); }
};

/// @brief スプライトの描画方式。Simple は 1 枚、Sliced は 9-slice、Tiled は繰り返し。
enum class SpriteDrawMode : int { Simple = 0, Sliced = 1, Tiled = 2 };

/// @brief スプライトを 1 枚の板として描く。
struct SpriteRendererComponent {
    bool enabled = true; ///< false なら描かない。
    std::string spritePath; ///< Sprite のアセットパスまたはサブアセット参照。
    std::string materialPath = "Assets/Materials/Fallback/SpriteFallback.mat"; ///< 描画に使う .mat のパス。
    math::Vector4 color = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 乗算する RGBA。
    math::Vector2 size = { 1.0f, 1.0f }; ///< 板の大きさ [m]。useSpriteNativeSize が true なら Sprite から求める。
    math::Vector2 pivot = { 0.5f, 0.5f }; ///< 板の基準点 (0..1、左下が 0)。useSpriteNativeSize が true なら Sprite から求める。
    /// @note size と pivot を Sprite の .meta から取る (Pixels Per Unit と Pivot)。
    /// @note 既定 false: 既存シーンの size / pivot は手で決めた値で、素材由来の値へ勝手に
    /// @note 置き換えると全部の見た目が変わる。
    /// @note 1 回きりのボタンではなく常時追従にする: Sprite Editor で Pivot を直したら、
    /// @note その絵を使う全オブジェクトが直ってほしいため。
    bool useSpriteNativeSize = false;
    SpriteDrawMode drawMode = SpriteDrawMode::Simple; ///< 描画方式。
    int sortingLayer = 0; ///< 描画順の大きい区分。大きいほど手前。
    int orderInLayer = 0; ///< 同じ sortingLayer 内の順序。大きいほど手前。
    bool flipX = false; ///< 横方向に反転するか。
    bool flipY = false; ///< 縦方向に反転するか。
    bool receiveLighting = false; ///< ライティングの影響を受けるか。
    DoubleBufferedMesh runtimeMesh; ///< PresentationSystem が焼いた描画メッシュ。保存しない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Sprite Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("spritePath", spritePath);
        r.Field("materialPath", materialPath);
        r.ColorField("color", color);
        r.Field("useSpriteNativeSize", useSpriteNativeSize);
        r.Tooltip("Obtains size / pivot every frame from the Sprite's Pixels Per Unit and Pivot");
        r.FieldIf("size", size, !useSpriteNativeSize);
        r.FieldIf("pivot", pivot, !useSpriteNativeSize);
        int mode = static_cast<int>(drawMode);
        static constexpr const char* MODES[] = { "Simple", "Sliced", "Tiled" };
        r.Enum("drawMode", mode, MODES);
        drawMode = static_cast<SpriteDrawMode>(mode < 0 || mode > 2 ? 0 : mode);
        r.Field("sortingLayer", sortingLayer);
        r.Field("orderInLayer", orderInLayer);
        r.Field("flipX", flipX);
        r.Field("flipY", flipY);
        r.Field("receiveLighting", receiveLighting);
    }
};

/// @brief 子孫のスプライトと線に、グループ全体の描画順を足す。
struct SortingGroupComponent {
    bool enabled = true; ///< false ならこのグループの順序を足さない。
    int sortingLayer = 0; ///< 子孫へ加える描画順の区分 (sortingLayer * 1000 + orderInLayer で合算)。
    int orderInLayer = 0; ///< 子孫へ加える区分内の順序。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Sorting Group"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("sortingLayer", sortingLayer);
        r.Field("orderInLayer", orderInLayer);
    }
};

/// @brief 線の点列を解釈する座標系。
enum class LineSpace : int { Local = 0, World = 1 };

/// @note 点列を «どんな断面で» 押し出すか。
/// @note Tube は、Ribbon (板 1 枚をカメラへ向ける) だと «太さのあるもの» (レーザー筒・
/// @note パイプ) が視線が寄ると潰れ、地形へ突き刺さる端が板の切り口として出て刺さって見えないため。
/// @note Ribbon は、軌跡・放電・UI の線は «常にこちらを向く» ことが読みやすさそのもので、
/// @note Tube にすると細い線ほど画面上で消えるため。用途が違うので選択式にする。
enum class LineShape : int { Ribbon = 0, Tube = 1 };

/// @brief Line の一点に対応する安定 ID 付きの参照行。
struct LineControlPointBinding {
    std::uint32_t id = 0; ///< 制御点の安定 ID。順序が変わっても同じ点を指す。
    ObjectReference target; ///< 制御点として使う個体への参照。

    /// @brief 安定 ID と TargetPoint 型参照を公開する。
    FBZZ_ENGINE_API void Reflect(IReflector& reflector);
    /// @brief ID と参照が同じなら等しい。
    FBZZ_ENGINE_API bool operator==(const LineControlPointBinding& other) const;
};

/// @brief 静的ベイクで保持する Line の数値座標。
struct LineControlPointValue {
    std::uint32_t id = 0; ///< 制御点の安定 ID。
    math::Vector3 position = math::Vector3::ZERO; ///< 所有者ローカルの位置 [m]。

    /// @brief 安定 ID と取得済みの位置を公開する。
    FBZZ_ENGINE_API void Reflect(IReflector& reflector);
    /// @brief ID と位置が同じなら等しい。
    bool operator==(const LineControlPointValue& other) const = default;
};

/// @brief 順序と属性を保持したまま Line の点参照を公開する。
FBZZ_ENGINE_API void ReflectLineControlPointBindings(IReflector& reflector,
    std::vector<LineControlPointBinding>& bindings);

/// @brief 安定 ID を持つ Line の数値点を公開する。
FBZZ_ENGINE_API void ReflectLineControlPointValues(IReflector& reflector, const char* fieldName,
    std::vector<LineControlPointValue>& points);

/// @brief 点列をリボンまたはチューブとして描く。
struct LineRendererComponent {
    bool enabled = true; ///< false なら描かない。
    std::vector<math::Vector3> points; ///< INLINE のときの点列。space の座標系で解釈する。
    ControlPointSourceMode pointSourceMode = ControlPointSourceMode::INLINE; ///< 点の取得元 (INLINE か参照)。
    ControlPointRuntimeMode pointRuntimeMode = ControlPointRuntimeMode::LIVE; ///< 参照した点を実行時に毎回読むか (LIVE)、ベイク値を使うか。
    std::vector<LineControlPointBinding> pointBindings; ///< 参照元の点。安定 ID で順序と対応を保つ。
    std::vector<LineControlPointValue> bakedPoints; ///< 静的ベイクした数値点。
    std::uint64_t bakedInputSignature = 0; ///< ベイク時の入力署名。現在の入力と違えばベイクは期限切れ。
    ControlPointSourceMode bakedSourceMode = ControlPointSourceMode::INLINE; ///< ベイク時の取得元モード。
    /// @brief 数値点のベイクに保存する座標系。
    /// @note 設定の座標系を変更するとベイクは期限切れになる。保存した点は再ベイクまで取得時の座標系で解釈する。
    LineSpace bakedSpace = LineSpace::Local;
    std::uint32_t bakedAdapterVersion = 0; ///< ベイクに使った点アダプターのバージョン。現行と違えばベイクは期限切れ。
    bool bakeValid = false; ///< ベイクが有効か。
    std::string materialPath = "Assets/Materials/Fallback/VFXMeshFallback.mat"; ///< 描画に使う .mat のパス。
    math::Vector4 startColor = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 始点側の RGBA。
    math::Vector4 endColor = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 終点側の RGBA。
    float startWidth = 0.05f; ///< 始点側の太さ [m]。
    float endWidth = 0.05f; ///< 終点側の太さ [m]。
    LineSpace space = LineSpace::Local; ///< 点列の座標系。
    bool loop = false; ///< 終点と始点を結んで閉じるか。
    bool billboard = true; ///< Ribbon のときだけ意味を持つ。Tube は形が視点に依存しない。
    LineShape shape = LineShape::Ribbon; ///< 断面の種類。
    int radialSegments = 8; ///< Tube の円周分割数。小さいと角が見え、大きくしても遠目には変わらない。
    int sortingLayer = 0; ///< 描画順の大きい区分。
    int orderInLayer = 0; ///< 同じ sortingLayer 内の順序。
    DoubleBufferedMesh runtimeMesh; ///< PresentationSystem が焼いた描画メッシュ。保存しない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Line Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        ReflectControlPointSourceMode(r, "pointSourceMode", pointSourceMode);
        ReflectControlPointRuntimeMode(r, "pointRuntimeMode", pointRuntimeMode);
        if (pointSourceMode == ControlPointSourceMode::INLINE) {
            r.ListField("points", points);
        }
        ReflectLineControlPointBindings(r, pointBindings);
        ReflectLineControlPointValues(r, "bakedPoints", bakedPoints);
        ReflectControlPointSignature(r, "bakedInputSignature", bakedInputSignature);
        ReflectControlPointSourceMode(r, "bakedSourceMode", bakedSourceMode);
        ReflectControlPointVersion(r, "bakedAdapterVersion", bakedAdapterVersion);
        int bakedSpaceValue = static_cast<int>(bakedSpace);
        static constexpr const char* BAKED_SPACES[] = { "Local", "World" };
        r.Enum("bakedSpace", bakedSpaceValue, BAKED_SPACES);
        bakedSpace = static_cast<LineSpace>(bakedSpaceValue < 0 || bakedSpaceValue > 1 ? 0xff : bakedSpaceValue);
        r.Field("bakeValid", bakeValid);
        r.Field("materialPath", materialPath);
        r.ColorField("startColor", startColor);
        r.ColorField("endColor", endColor);
        r.Field("startWidth", startWidth);
        r.Field("endWidth", endWidth);
        int value = static_cast<int>(space);
        static constexpr const char* SPACES[] = { "Local", "World" };
        r.Enum("space", value, SPACES);
        space = static_cast<LineSpace>(value < 0 || value > 1 ? 0 : value);
        r.Field("loop", loop);
        r.Field("billboard", billboard);
        int shapeValue = static_cast<int>(shape);
        static constexpr const char* SHAPES[] = { "Ribbon", "Tube" };
        r.Enum("shape", shapeValue, SHAPES);
        shape = static_cast<LineShape>(shapeValue < 0 || shapeValue > 1 ? 0 : shapeValue);
        r.Field("radialSegments", radialSegments);
        r.Field("sortingLayer", sortingLayer);
        r.Field("orderInLayer", orderInLayer);
    }
};

/// @brief ビルボードの向きの合わせ方。
enum class BillboardMode : int { FaceCamera = 0, YAxisOnly = 1, MatchCamera = 2 };

/// @brief 毎フレーム、カメラへ向きを合わせる。
struct BillboardComponent {
    bool enabled = true; ///< false なら向きを更新しない。
    BillboardMode mode = BillboardMode::FaceCamera; ///< 向きの合わせ方。
    bool reverseForward = false; ///< 前方向を反転するか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Billboard"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        int value = static_cast<int>(mode);
        static constexpr const char* MODES[] = { "Face Camera", "Y Axis Only", "Match Camera" };
        r.Enum("mode", value, MODES);
        mode = static_cast<BillboardMode>(value < 0 || value > 2 ? 0 : value);
        r.Field("reverseForward", reverseForward);
    }
};

/// @brief 投影の体積。Box は直方体、Perspective は錐台。
enum class ProjectorShape : int { Box = 0, Perspective = 1 };

/// @brief 材質を地形や物へ投影する。実体は DecalComponent へ変換して描く。
struct ProjectorComponent {
    bool enabled = true; ///< false なら投影しない。
    ProjectorShape shape = ProjectorShape::Box; ///< 投影の体積。
    /// @note render_path = "decal" の .mat はシェーダーごと DecalComponent へ渡る。
    /// @note それ以外の .mat は albedo / normal / emissive のテクスチャだけを抜き出して
    /// @note 組み込みデカール描画へ載せる (.mat を持たない既存の Projector 設定をそのまま描くため)。
    std::string materialPath; ///< 投影する .mat のパス。空なら組み込みデカール経路で描く。
    math::Vector4 color = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 乗算する RGBA。.mat 経路では alpha が opacity になる。
    float fieldOfView = 45.0f; ///< Perspective の画角 [度]。
    float nearClip = 0.01f; ///< 投影の手前端 [m]。
    float farClip = 10.0f; ///< 投影の奥端 [m]。
    int receiverLayerMask = -1; ///< 投影を受けるレイヤーのマスク。-1 は全レイヤー。
    std::string runtimeLoadedMaterialPath; ///< DecalComponent へ読み込み済みの .mat パス。materialPath との差で再読み込みを判断する。保存しない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Projector"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        int value = static_cast<int>(shape);
        static constexpr const char* SHAPES[] = { "Box", "Perspective" };
        r.Enum("shape", value, SHAPES);
        shape = static_cast<ProjectorShape>(value < 0 || value > 1 ? 0 : value);
        r.Field("materialPath", materialPath);
        r.Tooltip("Material to project (.mat). With render_path = \"decal\" the whole shader is used, and"
                  "otherwise only the albedo / normal / emissive textures are extracted");
        r.ColorField("color", color);
        r.FloatRange("fieldOfView", fieldOfView, 1.0f, 179.0f);
        r.Field("nearClip", nearClip);
        r.Field("farClip", farClip);
        r.Field("receiverLayerMask", receiverLayerMask);
    }
};

}
