/// @file    Logger.hpp
/// @brief   ファイル名と行番号を含むログ出力。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note マクロ経由で呼ぶと呼び出し位置を LogEntry に残せる。
/// @note ログ出力先は非所有参照として扱い、Logger は所有しない。
#pragma once
#include <Core/Api.hpp>
#include <Core/Util/EnumTable.hpp>
#include <cstdarg>
#include <cstring>
#include <vector>

namespace fbzz::core {

/// @brief DEBUG < INFO < WARNING < LOG_ERROR の順で重要度が上がる。
/// @note SetMinLevel(INFO) がデフォルト。DEBUG はエディタの Console で個別に有効化する。
enum class LogLevel { DEBUG = 0, INFO = 1, WARNING = 2, LOG_ERROR = 3 };

/// @brief LogLevel の名前表。保存名は Editor Bus の JSON に使う小文字、表示名は Console パネルの見出し。
/// @note 保存名・表示名の唯一の定義。手書きの変換関数を足さず、この表から引く。
/// @note クラッシュログ末尾の固定幅プレフィックス ("[WARN]  " など) は書式の都合が別なので CrashLogTail が持つ。
inline constexpr util::EnumTable<LogLevel, 4> LOG_LEVEL_TABLE{{{
    {LogLevel::DEBUG,     "debug",   "DEBUG"},
    {LogLevel::INFO,      "info",    "INFO"},
    {LogLevel::WARNING,   "warning", "WARNING"},
    {LogLevel::LOG_ERROR, "error",   "ERROR"},
}}};

class ILogSink;

/// @brief ログを重要度で絞り、コンソール・デバッガー・登録済みの出力先へ配信する静的窓口。
/// @note 出力は内部の再帰ミューテックスで直列化する。出力先は非所有ポインターで、寿命は登録側が管理する。
class Logger {
public:
    /// @brief DEBUG レベルで printf 形式のログを出す。
    /// @param[in] fmt printf 形式の書式文字列。nullptr なら空の本文になる。
    /// @note 最小レベル未満のログは捨てる。
    FBZZ_CORE_API static void Debug(const char* fmt, ...);
    /// @brief INFO レベルで printf 形式のログを出す。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void Info (const char* fmt, ...);
    /// @brief WARNING レベルで printf 形式のログを出す。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void Warn (const char* fmt, ...);
    /// @brief LOG_ERROR レベルで printf 形式のログを出す。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void Error(const char* fmt, ...);

    /// @brief 本文の先頭に `[ファイル名:行番号]` を付けて DEBUG レベルのログを出す。
    /// @param[in] file 呼び出し元のファイル名。nullptr なら "unknown"。
    /// @param[in] line 呼び出し元の行番号。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void DebugAt(const char* file, int line, const char* fmt, ...);
    /// @brief 本文の先頭に `[ファイル名:行番号]` を付けて INFO レベルのログを出す。
    /// @param[in] file 呼び出し元のファイル名。nullptr なら "unknown"。
    /// @param[in] line 呼び出し元の行番号。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void InfoAt (const char* file, int line, const char* fmt, ...);
    /// @brief 本文の先頭に `[ファイル名:行番号]` を付けて WARNING レベルのログを出す。
    /// @param[in] file 呼び出し元のファイル名。nullptr なら "unknown"。
    /// @param[in] line 呼び出し元の行番号。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void WarnAt (const char* file, int line, const char* fmt, ...);
    /// @brief 本文の先頭に `[ファイル名:行番号]` を付けて LOG_ERROR レベルのログを出す。
    /// @param[in] file 呼び出し元のファイル名。nullptr なら "unknown"。
    /// @param[in] line 呼び出し元の行番号。
    /// @param[in] fmt printf 形式の書式文字列。
    FBZZ_CORE_API static void ErrorAt(const char* file, int line, const char* fmt, ...);

    /// @brief 出力する最も低いレベルを設定する。
    /// @param[in] level このレベル以上のログだけを出す。
    FBZZ_CORE_API static void SetMinLevel(LogLevel level);

    /// @brief ログの配信先を登録する。登録順に通知する。
    /// @param[in] sink 配信先。所有権は移らず、解除するまで有効であること。nullptr は無視する。
    FBZZ_CORE_API static void AddSink(ILogSink* sink);
    /// @brief 登録済みの配信先を外す。未登録なら何もしない。
    /// @param[in] sink 外す配信先。
    FBZZ_CORE_API static void RemoveSink(ILogSink* sink);

private:
    FBZZ_CORE_API static LogLevel s_minLevel; ///< 出力する最も低いログレベル。
    static std::vector<ILogSink*> s_sinks; ///< 登録順に通知する非所有の出力先。
    /// @brief 書式化・コンソール出力・配信先への通知を行う共通の実装。
    /// @param[in] level ログの重要度。最小レベル未満なら何もしない。
    /// @param[in] fmt printf 形式の書式文字列。
    /// @param[in] args fmt に対応する可変引数。
    FBZZ_CORE_API static void Log(LogLevel level, const char* fmt, va_list args);
    /// @brief 書式の前に `[file:line]` を付けて Log へ渡す。DebugAt など At 系の共通部。
    /// @param[in] level ログの重要度。
    /// @param[in] file 呼び出し元のファイル名。nullptr なら unknown。
    /// @param[in] line 呼び出し元の行番号。
    /// @param[in] fmt printf 形式の書式文字列。
    /// @param[in] args fmt に対応する可変引数。
    static void LogAt(LogLevel level, const char* file, int line, const char* fmt, va_list args);
};

} // namespace fbzz::core

#define FBZZ_FILENAME (strrchr(__FILE__, '\\') ? strrchr(__FILE__, '\\') + 1 : __FILE__)

/// @note FBZZ_LOG_DEBUG は Release で無効 (パフォーマンスに敏感な詳細ログ)。INFO/WARN/ERROR は Debug・Release 共通で有効。リリースビルドでも重要なイベント・警告・エラーは確認できるようにし、DEBUG だけを開発専用とする。
#ifdef NDEBUG
    #define FBZZ_LOG_DEBUG(...) ((void)0)
#else
    #define FBZZ_LOG_DEBUG(...) ::fbzz::core::Logger::DebugAt(FBZZ_FILENAME, __LINE__, __VA_ARGS__)
#endif

#define FBZZ_LOG_INFO(...)  ::fbzz::core::Logger::InfoAt (FBZZ_FILENAME, __LINE__, __VA_ARGS__)
#define FBZZ_LOG_WARN(...)  ::fbzz::core::Logger::WarnAt (FBZZ_FILENAME, __LINE__, __VA_ARGS__)
#define FBZZ_LOG_ERROR(...) ::fbzz::core::Logger::ErrorAt(FBZZ_FILENAME, __LINE__, __VA_ARGS__)
