/// @file    AssetReferenceScan.hpp
/// @brief   保存済みファイルから参照元を探し、根拠と調べた範囲を持つスナップショット。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include "StoredReferences.hpp"
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <cstddef>
#include <cstdint>
#include <future>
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
    size_t maxFileBytes = MAX_STORED_FILE_BYTES; ///< 1 ファイルとして読む大きさの上限 [byte]。超えたファイルは飛ばして数える。
    bool includeText = false; ///< スクリプトとデータファイルに書かれた文字列も調べるなら true。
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

/// @brief 候補のファイルを別スレッドで順に読み、読み終えた分を順番どおりに渡す。
/// @note 数十 MB の地形も候補になるので、読み込みと解析で画面の描画を止めない。一度に走る読み込みは 1 つだけ。
class StoredFileReader final {
public:
    /// @brief 読むファイルを決める。前の一覧の読み込みが残っていれば、その結果は捨てる。
    /// @param[in] paths 読むファイルの絶対パス。渡す順番はこの並びになる。
    /// @param[in] maxFileBytes 1 ファイルとして読む大きさの上限 [byte]。
    void Begin(std::vector<std::string> paths, size_t maxFileBytes);
    /// @brief 次の maxFiles 件を読み始め、読み終えていれば受け取る。
    /// @param[in] maxFiles 1 回にまとめて読む件数の上限。
    /// @return 読み終えた分。まだ読んでいる間と、全て渡した後は空。
    [[nodiscard]] std::vector<StoredFile> Take(size_t maxFiles);
    /// @brief 今の読み込みが終わるまで待つ。読んでいなければすぐ戻る。
    void Wait() const;

private:
    std::vector<std::string> m_paths; ///< 読むファイルの絶対パス。
    std::future<std::vector<StoredFile>> m_batch; ///< 読んでいる分の受け取り口。読んでいなければ無効。
    size_t m_next = 0; ///< 次に読み始めるファイルの添字。
    size_t m_maxFileBytes = MAX_STORED_FILE_BYTES; ///< 1 ファイルとして読む大きさの上限 [byte]。
};

/// @note UI が所有する一世代の調査。Begin だけが結果を捨て、完了後の Advance は I/O しない。
/// @note AssetSearch の候補を値で所有し、索引の再配置・ルート切替後に pointer を持ち越さない。
/// @see Docs/design/asset-reference-visibility.md
class Scan final {
public:
    /// @brief 走査を開始する。
    /// @param[in] request 走査の要求。
    void Begin(Request request);
    /// @brief 読み終えた分を調べ、次の maxFiles 件を読み始める。要求がある間だけ進める。
    /// @param[in] maxFiles 1 回にまとめて読む件数の上限。
    /// @note ファイルは別スレッドで読む。読み終えていなければ、何も進めずに戻る。
    void Advance(size_t maxFiles = 4);
    /// @brief 最後まで調べ終わるのを待つ。画面を描く間には呼ばない。
    void Finish();
    [[nodiscard]] const Report& Result() const { return m_report; }
    /// @note 内容変更は AssetSearch の世代に含まれないため、true でも保存内容の現在性は保証しない。
    [[nodiscard]] bool MatchesSnapshot(const std::string& projectRoot,
                                       uint64_t searchRevision, uint64_t databaseRevision) const;

private:
    /// @brief ファイル 1 つに書かれた文字列を対象と照合し、対象を指していれば参照元に加える。
    /// @param[in] entry 調べるファイル。
    /// @param[in] file entry から取り出した文字列。
    void Collect(const AssetSearchEntry& entry, const StoredFile& file);
    /// @brief 文字列が対象を指すなら、その根拠の種別を返す。指さなければ nullptr。
    /// @param[in] value 保存されていた文字列。
    [[nodiscard]] const char* Match(const std::string& value) const;

    Report m_report; ///< 走査の途中経過と結果。
    std::vector<AssetSearchEntry> m_candidates; ///< 走査対象の候補アセット。
    StoredFileReader m_reader; ///< 候補を m_candidates の順に読む。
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

/// @note 保存済みファイルと GUID 索引の一回の調査。完了時に循環を含む両方向の到達範囲を確定する。
class GraphScan final {
public:
    /// @brief 走査を開始する。
    /// @param[in] request 走査の要求。
    /// @param[in] maxDepth 辿る深さの上限。
    void Begin(GraphRequest request, size_t maxDepth);
    /// @brief 読み終えた分をグラフへ加え、次の maxFiles 件を読み始める。
    /// @param[in] maxFiles 1 回にまとめて読む件数の上限。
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
    /// @brief ファイル 1 つに書かれた参照を、辺としてグラフへ加える。
    /// @param[in] path ファイルの正規化済みの絶対パス。
    /// @param[in] file path から取り出した文字列。
    void Collect(const std::string& path, const StoredFile& file);
    /// @brief 文字列が指すノードを探し、無ければ登録して、辺の行き先に入れる。
    /// @param[in] value 保存されていた文字列。
    /// @param[in,out] edge 行き先と参照の種別を書き込む辺。
    /// @return 参照の形をしていなければ false。edge は使わない。
    [[nodiscard]] bool ConnectTarget(const std::string& value, GraphEdge& edge);
    /// @brief 走査を完了させ、結果を確定する。
    void Complete();

    GraphReport m_report; ///< 走査の途中経過と結果。
    std::vector<AssetSearchEntry> m_candidates; ///< 走査対象の候補アセット。
    StoredFileReader m_reader; ///< 候補を m_candidates の順に読む。
    std::unordered_map<std::string, size_t> m_guidNodes; ///< GUID からノード添字を引く表。
    std::unordered_map<std::string, size_t> m_pathNodes; ///< パスからノード添字を引く表。
    std::string m_projectDirectory; ///< プロジェクトのルートディレクトリ。
    std::string m_assetsDirectory; ///< Assets ディレクトリ。
    std::string m_bakedDirectory; ///< Library/Baked ディレクトリ。
};

} // namespace fbzz::editor::assetrefs
