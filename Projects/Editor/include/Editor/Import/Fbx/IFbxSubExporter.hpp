/// @file    IFbxSubExporter.hpp
/// @brief   FBX インポートパイプラインの部品インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// FbxImportTool::BuildPipeline() が IFbxSubExporter のリストを構築し、
/// 各 Export() を順に呼ぶ。サブエクスポーターはそれぞれ独立した責務を持つ。
#pragma once
#include <Core/Util/EnumTable.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <string>
#include <vector>

struct aiScene;

namespace fbzz::editor {

/// DirectX 法線マップ: G を反転しない / OpenGL 法線マップ: G を反転する
enum class NormalMapConvention { DirectX, OpenGL };

/// FBX の作成元 DCC。Auto は FBX メタデータから判定し、Maya は FBX SDK 系として扱う。
/// @note Blender はルートノードに座標系変換を焼き込みやすいため、手動指定で補正を固定できるようにする。
enum class FbxSourceDcc { Auto, Maya, Blender };

/// @brief FbxSourceDcc の名前表。保存名は .fbx.meta の source_dcc に書く綴り、表示名は Asset Browser の見出し。
/// @note 保存名・表示名の唯一の定義。手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<FbxSourceDcc, 3> FBX_SOURCE_DCC_TABLE{{{
    {FbxSourceDcc::Auto,    "Auto"},
    {FbxSourceDcc::Maya,    "Maya",    "Maya / FBX SDK"},
    {FbxSourceDcc::Blender, "Blender"},
}}};

/// FBX の上方向。Auto は既存の Assimp / DCC 判定を維持し、ZUp は Y-up のエンジンへ変換する。
enum class FbxUpAxis { Auto, YUp, ZUp };

/// FBX 内のクリップ 1 本ぶんのインポート設定 (Unity の Model Import Settings > Animation 相当)。
/// @note モデル単位の設定では「Idle と Run だけループさせたい」を表現できないためクリップ単位にした。.anim は FBX からの生成物で再インポートのたびに上書きされるため、設定は原本の横 (.fbx.meta) に置く。ここに置くのは NormalMapConvention / FbxSourceDcc と同じく FbxImportContext から参照する必要があり、FbxImportTool.hpp を include すると循環するため。
struct AnimationClipImportSettings {
    std::string name;          ///< FBX 内のクリップ名 (FbxScanResult::animNames と一致)
    bool        loop = false;  ///< Unity の "Loop Time"
    double      startFrame = 0.0;  ///< 取り込み開始フレーム。0 未満は 0 に丸める。
    double      endFrame = -1.0;   ///< 取り込み終了フレーム。負数はクリップ末尾。
    std::string outputName;        ///< 出力名。空欄は FBX 内の元名を使う。
};

struct FbxImportContext {
    const aiScene* scene       = nullptr; ///< アニメーション用 (ボーン階層あり)
    const aiScene* meshScene   = nullptr; ///< 静的メッシュ用 (PreTransformVertices 済み)
    std::string    fbxPath;
    std::string    fbxDir;
    std::string    baseName;   ///< FBX ファイルのステム名
    std::string    outputDir;  ///< stem/ サブフォルダへの絶対パス
    std::string    manifestDir;///< import 生成物のルートフォルダ (stem/stem.fzasset をここに置く)
    float          unitScale             = 0.01f;
    bool           hasSkin              = false;
    /// テクスチャ生成オプション (FbxImportOptions から伝播)
    NormalMapConvention       normalMapConvention    = NormalMapConvention::DirectX;
    bool                      generateTexDescriptors = true;
    asset::TextureCompression defaultCompression     = asset::TextureCompression::Auto;
    /// DCC 由来のルート焼き込み補正 (Blender の "Apply Transform" 相当をインポート時に実行)。
    /// @note Blender 製 FBX は RootNode 直下に -90°X 回転と均一スケール 100 が焼かれていることが多い。scale 100 だけがエンジンの前提 (m / scale1 の骨階層) を破るため FbxImportTool が除去し、除去内容をここへ記録する。AnimSubExporter は axisFixNodes と同名のトラックへ同じ補正を適用して整合させる。
    /// @note 回転は除去しない。頂点・ボーンの生データは Blender の Z-up のままで Y-up への変換をこの -90°X が担っており、除去すると Y-up ランタイムで 90° 倒れる。
    std::vector<std::string> axisFixNodes;          ///< 正規化した RootNode 直下ノード名
    float axisFixScale = 1.0f;                      ///< 除去した均一スケール s (unitScale へ移動済み)

    /// @note 軸補正 R をルート直下ノードから剥がして入れ子の二重掛けを消す案を 2 通り試したが、offset・アニメキー・ルートモーションの整合が崩れて revert した。二重掛けは scene::AttachToSocket() が実測で吸収し、インポート層は「回転は残す」挙動を維持する。

    /// スキンメッシュ頂点へ焼き込むバインド回転 R (x,y,z,w)。Blender の -90°X。
    /// @note エンジンは「ボーン行列 = identity のときが正しい静止姿勢」を前提にする (AssetBrowser のサムネイル・AnimatorComponent 無し SkinnedMeshRenderer・クリップ未解決時のフォールバックが identity を入れる)。Blender 製 FBX は頂点が Z-up 生データのままで root ノードの回転が Y-up 化を担うためこの前提が崩れ 90° 倒れる。
    /// @note インポート時に頂点へ R を焼き offsetMatrix を R⁻¹ で補正する: アニメ時 globalBone·(offset·R⁻¹)·(R·v) = globalBone·offset·v (不変)、identity 時 R·v = Y-up (バインドポーズ)。
    float bindBakeRotation[4] = { 0.f, 0.f, 0.f, 1.f };
    bool  applyStaticNodeTransforms = false;        ///< 静的 Blender FBX は補正後ノード transform を頂点へ焼く

    /// ルートモーションを取り出すノード名の明示指定 (空 = 自動判定)。
    /// @note リグによっては専用ノードも候補名も持たないため、名前を指定できないとエクスポーターが知っている固定名のリグしかルートモーションを扱えない制約が残る。インポート設定から上書きできるようにする。
    std::string rootMotionNodeName;

    /// 選択的インポート (空 = 全選択)
    std::vector<std::string> selectedMeshNames;
    std::vector<std::string> selectedAnimNames;
    /// クリップ単位のインポート設定 (Loop Time など)。
    /// 未登録のクリップは既定値として扱う。
    std::vector<AnimationClipImportSettings> clipSettings;
    /// パイプライン内で共有する出力情報
    std::string outputModelPath; ///< ModelSubExporter が書き込む .fzasset パス
};

class IFbxSubExporter {
public:
    virtual ~IFbxSubExporter() = default;

    /// このサブエクスポーターの処理を実行する。
    /// 失敗時は false を返す。FbxImportTool はパイプラインを中断してロールバックする。
    [[nodiscard]] virtual bool Export(FbxImportContext& ctx) = 0;

    /// デバッグ用の名前
    virtual const char* Name() const = 0;
};

} // namespace fbzz::editor
