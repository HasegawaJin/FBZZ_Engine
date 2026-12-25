/// @file    MaterialAsset.hpp
/// @brief   .mat マテリアルアセットのランタイム表現と TOML 入出力 API。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#pragma once
#include <Engine/Api.hpp>
#include <Core/Util/EnumTable.hpp>
#include <Engine/Asset/VFX/Particles/ParticleMaterialSettings.hpp>
#include <Engine/Asset/Material/MaterialAuthoringState.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Graphics/RHI/Commands/RenderLayer.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Materials/SolidDielectricSettings.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::asset {

/// @note fzmat の render_path フィールドが取れる値。
/// @note "auto"     → 通常の材質。Forward / Deferred はプロジェクト設定に従う
/// @note "particle" → ParticleEmitter 専用。ParticlePass が albedo テクスチャと blendMode を参照する
/// @note "trail"    → TrailComponent / MeshTrailComponent 専用。albedo テクスチャを参照する
/// @note "ui"       → UIImage 専用。b0 が UIConstants になるため他用途の .mat は宣言で弾く
/// @note "decal"    → DecalComponent 専用。頂点入力を持たないため他用途の .mat は宣言で弾く
/// @note Forward/Deferred はここへ持たない。描画経路は RenderSettings::pipeline がプロジェクト
/// @note 全体で決める責務で、Material ごとに上書きするとライティング/GBuffer の前提が混在する。
enum class RenderPath { Auto, Particle, Trail, UI, Decal, PostProcess };

/// @brief RenderPath の名前表。保存名は .mat の render_path に書く小文字、読み込みでは旧来の大文字始まりの綴りも受け付ける。
/// @note 保存名・読み込み別名の唯一の定義。手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<RenderPath, 6, 6> RENDER_PATH_TABLE{
    {{
        {RenderPath::Auto,        "auto"},
        {RenderPath::Particle,    "particle"},
        {RenderPath::Trail,       "trail"},
        {RenderPath::UI,          "ui"},
        {RenderPath::Decal,       "decal"},
        {RenderPath::PostProcess, "post_process"},
    }},
    util::EnumNameCase::Sensitive,
    {{
        {"Auto",        RenderPath::Auto},
        {"Particle",    RenderPath::Particle},
        {"Trail",       RenderPath::Trail},
        {"UI",          RenderPath::UI},
        {"Decal",       RenderPath::Decal},
        {"PostProcess", RenderPath::PostProcess},
    }}};

/// @note fzmat の mesh_type フィールドが取れる値。
/// @note Surface シェーダー判定をパス文字列検索から fzmat 宣言へ移し、任意フォルダの
/// @note カスタムシェーダーでも SkinnedMeshRenderer への誤アサイン警告が機能するようにする。
/// @note "surface" → static mesh 専用 (Skinned に割り当てると警告 + SkinnedPBR へ置換)。
/// @note "skinned" → rigged mesh 専用。
/// @note "any"     → 両方可 (カスタムシェーダーのデフォルト)。
enum class MeshType { Any, Surface, Skinned };

/// @note 深度テスト比較関数
enum class DepthTest { Always, Never, Less, LessEqual, Equal, Greater, GreaterEqual, NotEqual };

/// @brief DepthTest の名前表。保存名は .mat の depth_test に書く綴り (表示名も同じ)。
inline constexpr util::EnumTable<DepthTest, 8> DEPTH_TEST_TABLE{{{
    {DepthTest::Always,       "Always"},
    {DepthTest::Never,        "Never"},
    {DepthTest::Less,         "Less"},
    {DepthTest::LessEqual,    "LessEqual"},
    {DepthTest::Equal,        "Equal"},
    {DepthTest::Greater,      "Greater"},
    {DepthTest::GreaterEqual, "GreaterEqual"},
    {DepthTest::NotEqual,     "NotEqual"},
}}};

/// @brief .mat の内容を保持する共有マテリアルデータ。
/// @note GameObject ごとの MaterialComponent に見た目の値を複製せず、同一ファイルを参照する
/// @note 全オブジェクトへ編集結果を即時反映する。
struct MaterialAssetAuthoring {
    std::string shaderPath; ///< この材質で読み込むシェーダーへのアセット参照。
    renderer::BlendMode blendMode = renderer::BlendMode::OPAQUE_BLEND; ///< 描画結果を既存のターゲット色へ合成するブレンド方式。
    bool doubleSided  = false; ///< 背面カリングを外して両側の面を描画するか。
    bool depthWrite   = true; ///< 深度テストを通った画素の深度をバッファへ書くか。
    DepthTest depthTest = DepthTest::LessEqual; ///< 画素の深度とバッファの深度の比較方式。
    /// @brief 深度バイアス (定数項 / 傾き項)。正で手前へ寄せ、同一平面に重なった面の Z-fighting を片側勝ちにする。
    /// @see renderer::PipelineStateDesc::depthBias
    int32_t depthBias      = 0; ///< 面に加える固定の深度補正。深度の量子化単位に基づく。
    float   depthBiasSlope = 0.0f; ///< 深度の傾きに比例して加えるバイアスの倍率。
    int32_t renderQueue = renderer::RenderQueue::GEOMETRY; ///< 同じ描画経路内でこの材質の提出順を決める番号。
    RenderPath renderPath = RenderPath::Auto; ///< この材質を提出する描画経路。
    MeshType   meshType   = MeshType::Any; ///< この材質が要求する静的・スキンドなどのメッシュ入力型。

    std::unordered_map<std::string, std::string> textures; ///< slot 名 → assets/ 相対パス（元画像 .png/.dds 等を直参照。インポート設定は隣の .meta が担う）

    /// @note シェーダー変数名 → float 要素列。float / float2 / float3 / float4 を同じ形式で保存する。
    /// @note 保存時に ShaderDescriptor のバイトオフセットへ依存させず、ロード後に現在のシェーダーへ名前で束縛する。
    std::unordered_map<std::string, std::vector<float>> params; ///< シェーダー変数の名前から浮動小数点パラメーターの成分列を引く。
    std::unordered_map<std::string, std::vector<int64_t>> integerParams; ///< int/uint/bool は float を経由せず保持する。同名キーは params と排他的に書き込む。

    std::vector<std::string> keywords; ///< シェーダーコンパイル時 define 一覧（例: "USE_NORMAL_MAP", "USE_AO"）

    /// @note [particle] テーブル。render_path = "particle" のときだけ意味を持つ。
    /// @note パーティクルの見た目 (ブレンド以外) の正本。詳細と «なぜ [params] ではないか» は
    /// @note ParticleMaterialSettings.hpp を参照。
    ParticleMaterialSettings particle; ///< パーティクル描画時に使うフリップブックと照明などの設定。
    renderer::SolidDielectricSettings dielectric; ///< [dielectric] は alpha 被覆と独立。未記載の旧材質は光透過を持たない。
    [[nodiscard]] FBZZ_ENGINE_API bool operator==(const MaterialAssetAuthoring& other) const;
};

/// @brief 共有材質の編集値を不変のスナップショットとして公開する。
/// @note 非公開の状態レイアウトが変わったためネイティブの利用側は再ビルドが必要。マネージド Material サービスのシグネチャは同じ。
struct MaterialAsset {
public:
    using AuthoringState = detail::MaterialAuthoringState<MaterialAssetAuthoring>;
    using AuthoringSnapshot = AuthoringState::Snapshot;
    using AuthoringSnapshotPtr = AuthoringState::SnapshotPtr;
    using AuthoringEdit = AuthoringState::Edit;
    MaterialAsset() = default;
    explicit MaterialAsset(const MaterialAssetAuthoring& values) : m_authoring(values) {}
    MaterialAsset(const MaterialAsset&) = default;
    MaterialAsset& operator=(const MaterialAsset&) = default;
    MaterialAsset(MaterialAsset&&) noexcept = default;
    MaterialAsset& operator=(MaterialAsset&&) noexcept = default;

    [[nodiscard]] AuthoringSnapshotPtr ReadAuthoring() const { return m_authoring.Read(); }
    /// @pre Authoring() と同じく、編集・再読込・コールバックをまたいで使わない。
    [[nodiscard]] const AuthoringSnapshotPtr& BorrowAuthoring() const { return m_authoring.Borrow(); }
    /// @pre 編集・再読込・コールバックをまたいで参照する場合は ReadAuthoring() の戻り値を保持する。
    [[nodiscard]] const MaterialAssetAuthoring& Authoring() const
    {
        const auto* snapshot = m_authoring.View();
        static const MaterialAssetAuthoring empty;
        return snapshot ? snapshot->Data() : empty;
    }
    [[nodiscard]] AuthoringEdit BeginAuthoringEdit() { return m_authoring.BeginEdit(); }
    /// @note 読込と取り消しに使う明示的な全値置換。下書きはコピーされ、下書きへの参照から公開値を変更できない。
    void ReplaceAuthoring(const MaterialAssetAuthoring& values) { m_authoring.Replace(values); }

private:
    detail::MaterialAuthoringCommitResult CommitAuthoringEdit(AuthoringEdit& edit)
    {
        return m_authoring.Commit(edit);
    }
    AuthoringState m_authoring; ///< 公開済みの材質制作値と版管理を所有する状態。
    friend AuthoringEdit;
};

/// @note コールバックやネイティブ側の待機前に編集値の所有権を確保する。アセットが存在しないか退役済みなら空のスナップショットを返す。
[[nodiscard]] FBZZ_ENGINE_API MaterialAsset::AuthoringSnapshotPtr ReadMaterialAuthoring(AssetHandle<MaterialAsset> handle);

/// @note TOML から .mat を読み込む。破損・未存在時は false を返し、例外は使わない。
[[nodiscard]] FBZZ_ENGINE_API bool LoadMaterialAssetFromFile(std::string_view path, MaterialAsset& outAsset);
/// @note 下書きの読み込みは失敗時に対象を変更せず、従来と同じ TOML の正規化を行う。
[[nodiscard]] FBZZ_ENGINE_API bool LoadMaterialAssetFromFile(std::string_view path, MaterialAssetAuthoring& outAsset);

/// @note .mat を TOML へ保存する。Editor からの Save とテンプレート生成で共有する。
[[nodiscard]] FBZZ_ENGINE_API bool SaveMaterialAssetToFile(std::string_view path, const MaterialAsset& asset);
/// @note 生成器やエディターの所有する下書きは、ストアへ公開せず既存の TOML 表現を使う。
[[nodiscard]] FBZZ_ENGINE_API bool SaveMaterialAssetToFile(std::string_view path, const MaterialAssetAuthoring& asset);

} // namespace fbzz::asset
