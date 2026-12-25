/// @file    AssetAudit.hpp
/// @brief   使っていない素材・同じ中身のファイル・大きいテクスチャ・LOD の無いモデルをまとめて調べる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
///
/// @note 読むのは保存済みのファイルだけで、何も書き換えない。画面・操作・テストは、どれも RunAssetAudit を通す。
/// @see Docs/design/asset-audit.md
#pragma once
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace fbzz::editor::assetaudit {

inline constexpr std::uint64_t BYTES_PER_MIB = 1024 * 1024; ///< 1 MiB のバイト数。
/// @brief 大きいテクスチャとみなす GPU メモリの既定値 [MiB]。ミップ込みの RGBA8 は、2048x2048 で約 21 MiB、4096x4096 で約 85 MiB。
inline constexpr int DEFAULT_TEXTURE_LIMIT_MIB = 32;
/// @brief LOD を付けた方がよいとみなす三角形数の既定値。
inline constexpr int DEFAULT_TRIANGLE_LIMIT = 5000;

/// @brief 検査の今の段階。
enum class AuditStage : std::uint8_t {
    LISTING,    ///< Assets のファイルを並べている。
    REFERENCES, ///< 保存されている参照を読んでいる。
    DUPLICATES, ///< 同じ大きさのファイルの中身を比べている。
    TEXTURES,   ///< テクスチャの大きさを調べている。
    MODELS,     ///< LOD の無いモデルの三角形を数えている。
};

/// @brief 検査の進み具合。検査しているスレッドが書き、画面のスレッドが読む。
struct AuditProgress {
    std::atomic<AuditStage> stage{AuditStage::LISTING}; ///< 今の段階。
    std::atomic<std::uint32_t> done{0}; ///< 今の段階で調べ終えたファイル数。
    std::atomic<std::uint32_t> total{0}; ///< 今の段階で調べるファイル数。数える前は 0。

    /// @brief 次の段階へ進む。
    /// @param[in] next 次の段階。
    /// @param[in] count その段階で調べるファイル数。
    void Begin(AuditStage next, std::size_t count);
    /// @brief ファイル 1 つを調べ終えたことを記録する。
    void Step();
};

/// @brief シーンにもスクリプトにもたどり着けない素材 1 つ。
struct UnusedAsset {
    std::string path; ///< プロジェクトルートからのパス。
    asset::AssetKind kind = asset::AssetKind::Unknown; ///< 種別。
    std::uint64_t bytes = 0; ///< 大きさ [byte]。
    std::string referrer; ///< この素材を参照している、同じく使われていないファイルの 1 つ。どこからも参照されていなければ空。
};

/// @brief 同じ中身のファイルの 1 つ。
struct DuplicateFile {
    std::string path; ///< プロジェクトルートからのパス。
    bool used = false; ///< シーンかスクリプトからたどれるなら true。
};

/// @brief 中身が 1 バイトも違わないファイルの組。
struct DuplicateGroup {
    std::uint64_t bytes = 0; ///< ファイル 1 つの大きさ [byte]。
    std::vector<DuplicateFile> files; ///< 同じ中身のファイル。パスの順で、2 つ以上ある。

    /// @brief 1 つだけ残した場合に減る量 [byte]。
    [[nodiscard]] std::uint64_t WastedBytes() const { return files.empty() ? 0 : bytes * (files.size() - 1); }
};

/// @brief テクスチャ 1 枚が GPU で使う量。
struct TextureCost {
    std::string path; ///< プロジェクトルートからのパス。
    std::uint32_t width = 0; ///< GPU に載せる幅 [px]。取り込み設定の Max Size に収めた後の大きさ。
    std::uint32_t height = 0; ///< GPU に載せる高さ [px]。
    std::string format; ///< GPU 上の画素形式の表示名。
    std::uint64_t gpuBytes = 0; ///< 今の取り込み設定で、全てのミップを載せたときの量 [byte]。
    std::uint64_t compressedBytes = 0; ///< BC7 圧縮を選んだときの量 [byte]。選んでも変わらない画像では 0。
    bool used = false; ///< シーンかスクリプトからたどれるなら true。
};

/// @brief LOD を持たずに置かれているモデル 1 つ。
struct ModelWithoutLod {
    std::string path; ///< モデルのファイル。プロジェクトルートからのパス。
    std::uint64_t triangles = 0; ///< 置かれている 1 体ぶんの三角形数。
    std::uint64_t placements = 0; ///< 全てのシーンと配置データに置かれている数。どこにも無ければ、プレハブの中にある数。
    std::uint64_t placedTriangles = 0; ///< 置かれている全てを合わせた三角形数。
    std::vector<std::string> owners; ///< 置いているシーン・プレハブ・配置データ。パスの順。
};

/// @brief 検査がどこまで読めたか。読めなかったファイルの先にある参照は、結果に入らない。
struct AuditCoverage {
    std::size_t files = 0; ///< Assets にあるファイル数。.meta は数えない。
    std::size_t references = 0; ///< 参照を読めたファイル数。
    std::vector<std::string> unreadable; ///< 参照を持つ形式なのに読めなかったファイル。プロジェクトルートからのパス。
    std::vector<std::string> unknownTextures; ///< 大きさを調べられなかった画像。
    std::vector<std::string> unmeasuredModels; ///< 取り込んだデータが無く、三角形を数えられなかったモデル。
};

/// @brief 検査の結果。どの一覧も、減らせる量の多い順に並ぶ。
struct AuditReport {
    std::string projectRoot; ///< 調べたプロジェクトのルート。
    bool cancelled = false; ///< 途中で止めたなら true。一覧は使わない。
    AuditCoverage coverage; ///< 調べた範囲。
    std::vector<UnusedAsset> unused; ///< 使っていない素材。
    std::vector<DuplicateGroup> duplicates; ///< 同じ中身のファイル。
    std::vector<TextureCost> textures; ///< 配布するテクスチャ全て。大きすぎるかの線引きは、表示する側が決める。
    std::vector<ModelWithoutLod> models; ///< LOD の無いモデル全て。三角形が多すぎるかの線引きは、表示する側が決める。

    /// @brief 使っていない素材の合計 [byte]。
    [[nodiscard]] std::uint64_t UnusedBytes() const;
    /// @brief 重複を 1 つずつにまとめた場合に減る合計 [byte]。
    [[nodiscard]] std::uint64_t WastedBytes() const;
    /// @brief GPU で limitBytes 以上を使うテクスチャの数。textures は多い順なので、先頭からこの数だけが当てはまる。
    [[nodiscard]] std::size_t CountTexturesAtLeast(std::uint64_t limitBytes) const;
    /// @brief 1 体の三角形が triangles 以上のモデルを、models の順に返す。
    /// @note 返すポインターは、このレポートより長く持たない。
    [[nodiscard]] std::vector<const ModelWithoutLod*> ModelsAtLeast(std::uint64_t triangles) const;
};

/// @brief プロジェクトの Assets を検査する。
/// @param[in] projectRoot プロジェクトルートの絶対パス。
/// @param[in,out] progress 進み具合の書き込み先。
/// @param[in] stop 停止要求。受けると、読みかけのファイルを終えたところで戻る。
/// @pre asset::AssetDatabase が projectRoot で初期化されていること。GUID の参照は、その索引で実際のファイルに結び付ける。
/// @note 数十秒かかることがあるので、画面からはワーカーで呼ぶ。どのスレッドからでも呼べる。
[[nodiscard]] AuditReport RunAssetAudit(const std::string& projectRoot, AuditProgress& progress, const std::stop_token& stop = {});

} // namespace fbzz::editor::assetaudit
