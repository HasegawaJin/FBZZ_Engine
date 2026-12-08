/// @file    AssetReferenceScan.hpp
/// @brief   保存済み参照の根拠と調査範囲を保持する AssetBrowser 内部スナップショット。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::assetrefs {

struct ImportMetadata {
    std::string sourceDcc; ///< 元の DCC ツール名。不明なら空。
    std::string importer; ///< インポーター名。
    int64_t importerVersion = -1; ///< インポーターの版。不明なら -1。
    bool unreadable = false; ///< メタデータを読めなかったなら true。
};

struct Evidence {
    std::string field; ///< 参照を持つ項目名。
    std::string kind; ///< 参照の種別。
    uint32_t line = 0; ///< 参照が書かれた行 (1 始まり)。不明なら 0。
};

struct Owner {
    std::string path; ///< 参照元アセットのパス。
    std::string kind; ///< 参照元アセットの種別。
    ImportMetadata metadata; ///< 参照元のインポートメタデータ。
    std::vector<Evidence> evidence; ///< 参照している根拠の一覧。
};

struct Request {
    std::string projectRoot; ///< プロジェクトルートの絶対パス。
    std::string targetPath; ///< 参照元を探す対象アセットのパス。
    uint64_t searchRevision = 0; ///< 検索索引の版。
    uint64_t databaseRevision = 0; ///< アセットデータベースの版。
    std::vector<AssetSearchEntry> entries; ///< 走査対象の候補アセット。
};

struct ScanCoverage {
    size_t candidates = 0; ///< 走査対象になった候補数。
    size_t processed = 0; ///< 処理した候補数。
    size_t parsed = 0; ///< 解析できた候補数。
    size_t unsupported = 0; ///< 解析に対応していない候補数。
    size_t unreadable = 0; ///< 読めなかった候補数。
    size_t oversized = 0; ///< 大きすぎて飛ばした候補数。
    size_t malformed = 0; ///< 形式が不正だった候補数。
    size_t bytesRead = 0; ///< 読み込んだバイト数。
    bool limited = false; ///< 上限に達して走査を打ち切ったなら true。
    bool finished = false; ///< 走査が完了したなら true。
};

struct Report : ScanCoverage {
    std::string projectRoot; ///< プロジェクトルートの絶対パス。
    std::string targetPath; ///< 対象アセットのパス。
    ImportMetadata metadata; ///< 対象アセットのインポートメタデータ。
    uint64_t generation = 0; ///< レポートを更新するたびに進む世代。
    uint64_t searchRevision = 0; ///< 走査に使った検索索引の版。
    uint64_t databaseRevision = 0; ///< 走査に使ったアセットデータベースの版。
    std::vector<Owner> owners; ///< 対象を参照しているアセットの一覧。
    size_t unresolvedHints = 0; ///< 根拠の種別が Unresolved で始まる (参照先を解決できなかった) 件数。
};

/// @note UI が所有する一世代の調査。Begin だけが結果を捨て、完了後の Advance は I/O しない。
/// @note AssetSearch の候補を値で所有し、索引の再配置・ルート切替後に pointer を持ち越さない。
/// @see Docs/design/asset-reference-visibility.md
class Scan final {
public:
    /// @brief 走査を開始する。
    /// @param[in] request 走査の要求。
    void Begin(Request request);
    /// @note 1 呼出しにつき最大 maxFiles 件、各ファイルは最大 2 MiB。要求がある間だけ進める。
    void Advance(size_t maxFiles = 4);
    [[nodiscard]] const Report& Result() const { return m_report; }
    /// @note 内容変更は AssetSearch の世代に含まれないため、true でも保存内容の現在性は保証しない。
    [[nodiscard]] bool MatchesSnapshot(const std::string& projectRoot,
                                       uint64_t searchRevision, uint64_t databaseRevision) const;

private:
    Report m_report; ///< 走査の途中経過と結果。
    std::vector<AssetSearchEntry> m_candidates; ///< 走査対象の候補アセット。
    std::string m_targetBase; ///< 対象アセットの原本パスを正規化したキー (サブアセット指定は除く)。
    std::string m_targetSuffix; ///< 対象のサブアセットを指す接尾辞。空なら原本全体。
    std::string m_targetGuid; ///< 対象アセットの GUID。
    size_t m_evidenceCount = 0; ///< 集めた根拠の総数。
};

enum class GraphNodeState { RESOLVED, MISSING_GUID, MISSING_PATH, UNVERIFIED };

struct GraphNode {
    std::string guid; ///< ノードの GUID。
    std::string path; ///< ノードのアセットパス。
    std::string kind; ///< ノードの種別。
    GraphNodeState state = GraphNodeState::RESOLVED; ///< ノードの解決状態。
};

struct GraphEdge {
    size_t source = 0; ///< 参照元ノードの添字。
    size_t target = 0; ///< 参照先ノードの添字。
    std::string field; ///< 参照を持つ項目名。
    std::string kind; ///< 参照の種別。
    std::string suffix; ///< 参照に付いた接尾辞。
    std::string hint; ///< 参照先を探した手がかり。
    uint32_t line = 0; ///< 参照が書かれた行 (1 始まり)。不明なら 0。
};

struct GraphHop {
    size_t edge = 0; ///< 辿った辺の添字。
    size_t distance = 0; ///< 起点からの距離 (辺の数)。
};

struct GraphDirection {
    std::vector<GraphHop> hops; ///< 辿った辺の一覧。
    size_t relatedCount = 0; ///< 関連するノードの数。
    size_t brokenCount = 0; ///< 参照先が壊れているノードの数。
    size_t unverifiedCount = 0; ///< 未検証のノードの数。
    bool depthLimited = false; ///< 深さの上限で打ち切ったなら true。
};

struct GraphRequest {
    std::string projectRoot; ///< プロジェクトルートの絶対パス。
    std::string guid; ///< 起点アセットの GUID。
    uint64_t searchRevision = 0; ///< 検索索引の版。
    uint64_t databaseRevision = 0; ///< アセットデータベースの版。
    std::vector<AssetSearchEntry> entries; ///< 走査対象の候補アセット。
};

struct GraphReport : ScanCoverage {
    std::string projectRoot; ///< プロジェクトルートの絶対パス。
    uint64_t searchRevision = 0; ///< 走査に使った検索索引の版。
    uint64_t databaseRevision = 0; ///< 走査に使ったアセットデータベースの版。
    size_t root = 0; ///< 起点ノードの添字。
    size_t maxDepth = 0; ///< 辿る深さの上限。
    std::vector<GraphNode> nodes; ///< グラフのノード。
    std::vector<GraphEdge> edges; ///< グラフの辺。
    GraphDirection incoming; ///< 起点を参照している側の探索結果。
    GraphDirection outgoing; ///< 起点が参照している側の探索結果。
};

/// @return 正規化した 32 桁の GUID。不正な入力なら空。
[[nodiscard]] std::string NormalizeGraphGuid(std::string_view input);

/// @note 保存済み TOML と GUID 索引の一回の調査。完了時に循環を含む両方向の到達範囲を確定する。
class GraphScan final {
public:
    /// @brief 走査を開始する。
    /// @param[in] request 走査の要求。
    /// @param[in] maxDepth 辿る深さの上限。
    void Begin(GraphRequest request, size_t maxDepth);
    /// @brief 走査を進める。
    /// @param[in] maxFiles 1 回の呼び出しで処理するファイル数の上限。
    void Advance(size_t maxFiles);
    [[nodiscard]] const GraphReport& Result() const { return m_report; }

private:
    /// @brief 登録済みの GUID ノードの添字を返す。状態は変えない。無ければ nullopt。
    [[nodiscard]] std::optional<size_t> FindGuidNode(const std::string& guid) const;
    /// @brief 登録済みのパスノードの添字を返す。状態は変えない。無ければ nullopt。
    [[nodiscard]] std::optional<size_t> FindPathNode(const std::string& path) const;
    /// @brief GUID のノードを登録して添字を返す。
    /// @pre FindGuidNode(guid) が nullopt であること。
    size_t AddGuidNode(const std::string& guid);
    /// @brief パスのノードを登録して添字を返す。パスが解決した先に GUID ノードがあれば、それを使う。
    /// @pre FindPathNode(path) が nullopt であること。
    size_t AddPathNode(const std::string& path);
    /// @brief ノードを追加する。
    /// @param[in] node 追加するノード。
    /// @return 追加したノードの添字。
    size_t AddNode(GraphNode node);
    /// @brief 走査を完了させ、結果を確定する。
    void Complete();

    GraphReport m_report; ///< 走査の途中経過と結果。
    std::vector<AssetSearchEntry> m_candidates; ///< 走査対象の候補アセット。
    std::unordered_map<std::string, size_t> m_guidNodes; ///< GUID からノード添字を引く表。
    std::unordered_map<std::string, size_t> m_pathNodes; ///< パスからノード添字を引く表。
    std::string m_projectDirectory; ///< プロジェクトのルートディレクトリ。
    std::string m_assetsDirectory; ///< Assets ディレクトリ。
    std::string m_bakedDirectory; ///< Library/Baked ディレクトリ。
};

} // namespace fbzz::editor::assetrefs
