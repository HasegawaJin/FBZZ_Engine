/// @file    Localization.cpp
/// @brief   エディター UI の表示言語の実体。
/// @author  Hasegawa Jin
/// @date    2026-09-08
#include <Editor/UI/Localization.hpp>

#include <iterator>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::editor::loc {

namespace {

/// 訳 1 つ。text は表示用、label は "訳###原文"。
/// @note 2 本持つ: ラベルは毎フレーム何百回も引かれるため、呼ばれるたびに "訳" + "###" + "原文" を組み立てると切り替えただけでエディターが重くなる。訳の数だけ一度作って持てば済む。
struct Entry {
    std::string text; ///< 表示用の訳。
    std::string label; ///< ImGui の ID 付きラベル。形式は「訳###原文」。
};

/// 鍵は原文へのポインタではなく中身。呼び出し側の "Save" と辞書の "Save" は
/// 別のリテラルでありうる (翻訳単位が違えば別アドレス)。
using Table = std::unordered_map<std::string_view, Entry>;

/// 既定は日本語。設定ファイルが無い初回起動でも日本語で開く。
Language                 s_language = Language::Japanese;
Table                    s_table;
std::vector<std::string> s_missing;
/// s_missing に入れた原文。取り消し履歴の操作名のように実行中に作られる文字列も引くので、件数が増えても遅くならない探し方にする。
std::unordered_set<std::string> s_missingIndex;
/// ラベルのうち、画面に出ない "##..." が付いたもの。辞書は見える部分だけで引くので、組み立てた結果をここへ残す。
std::unordered_map<std::string, std::string> s_suffixedLabels;
/// 辞書を組んだか。SetLanguage を一度も呼ばずに描き始める経路
/// (プロジェクトを開く前のメニュー) でも訳が出るようにする。
bool                     s_built = false;

/// 原文と訳の対。辞書はここ 1 箇所で、原文がそのまま鍵になる。
struct Pair {
    const char* english; ///< 原文 (英語)。
    const char* translated; ///< 訳文。
};

constexpr Pair kJapanese[] = {
#include "Localization_ja.inl"
};

void BuildTable(Language language)
{
    s_table.clear();
    s_suffixedLabels.clear();
    s_missing.clear();
    s_missingIndex.clear();
    s_built = true;
    if (language == Language::English) {
        return;
    }

    s_table.reserve(std::size(kJapanese));
    for (const Pair& pair : kJapanese) {
        Entry entry;

        // 訳が空文字は «英語のままにすると決めた» 印。原文をそのまま返し未訳リストにも出さない。
        // 辞書に載せる: 載せないと «まだ訳していない» と区別が付かず、未訳リストがコンポーネント名で埋まって作業リストとして使えなくなる。
        if (pair.translated == nullptr || pair.translated[0] == '\0') {
            entry.text  = pair.english;
            entry.label = pair.english;
            s_table.emplace(std::string_view(pair.english), std::move(entry));
            continue;
        }

        entry.text  = pair.translated;
        // 原文 を足すと ImGui の ID は原文のときと同じになる (1.92.6 以降)。
        // 訳を当てても保存済みのドッキング配置や開閉状態が失われない。
        entry.label = entry.text + "###" + pair.english;
        s_table.emplace(std::string_view(pair.english), std::move(entry));
    }
}

/// 既に日本語 (非 ASCII) を含む文字列か。
/// @note GreenWare の Group 見出し / 表示名には最初から日本語で書かれたものがあり、それを «未訳» として記録すると作業リストに «訳し終わっているもの» が並ぶ。
bool AlreadyLocalized(const char* text)
{
    for (const char* p = text; *p != '\0'; ++p)
        if (static_cast<unsigned char>(*p) >= 0x80) {
            return true;
        }
    return false;
}

/// 訳が無かった原文を控える。1 パネルずつ訳を足していくための作業リスト。
void RecordMissing(const char* english)
{
    // 空の文字列と、画面に出ない «##...» だけのラベルには、訳すものが無い。
    const bool invisible = english[0] == '\0' || (english[0] == '#' && english[1] == '#');
    if (invisible || AlreadyLocalized(english)) {
        return;
    }
    // 毎フレーム引かれるので、既に控えたものは足さない。
    if (!s_missingIndex.emplace(english).second) {
        return;
    }
    s_missing.emplace_back(english);
}

/// @brief 見える部分が同じで "##..." だけが違うラベルを、見える部分の訳から作る。
/// @param[in] english 原文。"##" を含まなければ何もしない。
/// @return "訳###原文"。見える部分の訳が無ければ nullptr。
/// @note 同じ "Reset" でも置き場所ごとに "Reset##curve" のような名前が付く。その数だけ辞書へ同じ訳を書かずに済ませる。
const char* FindSuffixedLabel(const char* english)
{
    const std::string_view source(english);
    const size_t suffix = source.find("##");
    if (suffix == std::string_view::npos || suffix == 0) {
        return nullptr;
    }
    if (const auto known = s_suffixedLabels.find(english); known != s_suffixedLabels.end()) {
        return known->second.c_str();
    }
    const auto visible = s_table.find(source.substr(0, suffix));
    if (visible == s_table.end()) {
        return nullptr;
    }
    // 英語のままと決めた文字列は、原文のラベルをそのまま使う。
    const bool translated = visible->second.text != visible->first;
    std::string label = translated ? visible->second.text + "###" + english : std::string(english);
    return s_suffixedLabels.emplace(english, std::move(label)).first->second.c_str();
}

} // namespace

const char* Id(Language language)
{
    return language == Language::Japanese ? "ja" : "en";
}

const char* DisplayName(Language language)
{
    return language == Language::Japanese ? "日本語" : "English";
}

Language FromId(std::string_view id)
{
    return id == "ja" ? Language::Japanese : Language::English;
}

void SetLanguage(Language language)
{
    s_language = language;
    BuildTable(language);
}

Language GetLanguage()
{
    return s_language;
}

const char* Text(const char* english)
{
    if (english == nullptr) {
        return "";
    }
    if (!s_built) {
        BuildTable(s_language);
    }
    if (s_language == Language::English) {
        return english;
    }

    const auto it = s_table.find(std::string_view(english));
    if (it == s_table.end()) {
        RecordMissing(english);
        return english;
    }
    return it->second.text.c_str();
}

const char* Find(const char* english)
{
    if (!s_built) {
        BuildTable(s_language);
    }
    if (!english || s_language == Language::English) {
        return nullptr;
    }
    const auto it = s_table.find(std::string_view(english));
    const bool translated = it != s_table.end() && it->second.text != it->first;
    return translated ? it->second.text.c_str() : nullptr;
}

const char* RuntimeText(const char* text)
{
    const char* translated = Find(text);
    return translated ? translated : text;
}

const char* Label(const char* english)
{
    if (english == nullptr) {
        return "";
    }
    if (!s_built) {
        BuildTable(s_language);
    }
    if (s_language == Language::English) {
        return english;
    }

    const auto it = s_table.find(std::string_view(english));
    if (it == s_table.end()) {
        if (const char* suffixed = FindSuffixedLabel(english)) {
            return suffixed;
        }
        RecordMissing(english);
        // 訳が無いときは原文をそのまま返す。ID は原文から作られるので、
        // ここで ### を足しても足さなくても同じ ID になる。
        return english;
    }
    return it->second.label.c_str();
}

int TranslationCount()
{
    return static_cast<int>(s_table.size());
}

const std::vector<std::string>& MissingKeys()
{
    return s_missing;
}

} // namespace fbzz::editor::loc
