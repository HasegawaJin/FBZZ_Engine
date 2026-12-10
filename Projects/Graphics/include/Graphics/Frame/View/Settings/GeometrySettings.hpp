/// @file    GeometrySettings.hpp
/// @brief   ジオメトリの描き方 (描画方式・インスタンス化・非同期コンピュート) の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstdint>
#include <iterator>
#include <tuple>

namespace fbzz::renderer {

/// @note Experimental geometry paths retain the existing draw path on unsupported devices or inputs.
/// @see Docs/design/gpu-driven-geometry.md
enum class GeometryDrawMode : uint8_t {
    CPU = 0,
    GPU_INDIRECT = 1,
    MESH_SHADER = 2,
    GPU_INSTANCE_INDIRECT = 3,
};

/// @note 比較用のビュー設定。対応するラスタ描画でのみ使用する。
enum class RasterGeometryMode : uint8_t {
    TRIANGLE_LIST,
    TRIANGLE_STRIP,
    INDEXED_FIBER_LIST,
};

/// @brief GeometryDrawMode の保存名。添字が列挙値の整数表現。ファイルに書く綴りなので変えない。
inline constexpr const char* const GEOMETRY_DRAW_MODE_NAMES[] = {"cpu", "indirect", "mesh", "instances"};

/// @brief ジオメトリをどの方式で GPU へ渡すかの設定。
struct GeometrySettings {
    /// @note ビュー単位で描画方式を比較するための切り替え。水面のトポロジー分割とカスタムシェーダーのフォールバックは方式によらず保つ。
    GeometryDrawMode drawMode = GeometryDrawMode::CPU;
    RasterGeometryMode rasterMode = RasterGeometryMode::TRIANGLE_LIST;  ///< ラスタライズに渡すジオメトリの組み方。
    /// @note 同じメッシュ・同じマテリアルの連続する描画を 1 回の Instanced Draw へ束ねる。
    /// @note 切れるようにしておくのは、束ねても絵が変わらないことと、減ったドロー数が
    /// @note       本当に束ねによるものだということを同じシーンで確かめられるようにするため。
    /// @see Docs/design/gpu-instancing.md
    bool gpuInstancing = true;
    /// @note 大量配置レンダラーの GPU カリングを切り替える診断用の比較スイッチ。オーサリング用コンポーネントはバックエンドの選択を公開しない。
    bool bulkInstanceGpuCulling = true;
    /// @note 画面空間 Compute (今は AO) を非同期コンピュートキューへ出し、描画と重ねる。
    /// @note 既定 false。絵が 1 ピクセルも変わらないことと、速くなることを測ってから入れる。
    /// @note 機械がコンピュートキューを持たない場合は true でも描画キューのまま動く (絵は同じ)。
    /// @see Docs/design/async-compute.md
    bool asyncCompute = false;
};

/// @brief GeometrySettings の項目一覧。並びがアセット (.fzdata) の `[render]` 節の geometryMode 以降の項目の並びになる。
/// @note rasterMode と bulkInstanceGpuCulling は比較用の診断スイッチで、アセットも ProjectSettings も保存しない。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。付いていない項目はそこへ保存しない。
inline constexpr auto GEOMETRY_SETTINGS_FIELDS = std::tuple{
    AssetField("geometryMode", &GeometrySettings::drawMode)
        .Named(GEOMETRY_DRAW_MODE_NAMES, std::size(GEOMETRY_DRAW_MODE_NAMES)).InProject("geometryMode"),
    RuntimeField("rasterMode", &GeometrySettings::rasterMode),
    AssetField("gpuInstancing", &GeometrySettings::gpuInstancing),
    RuntimeField("bulkInstanceGpuCulling", &GeometrySettings::bulkInstanceGpuCulling),
    AssetField("asyncCompute", &GeometrySettings::asyncCompute),
};
static_assert(IsCompleteSettingFieldList<GeometrySettings>(GEOMETRY_SETTINGS_FIELDS),
    "GeometrySettings にメンバーを足したら GEOMETRY_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief GeometrySettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<GeometrySettings> = GEOMETRY_SETTINGS_FIELDS;

} // namespace fbzz::renderer
