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

class Logger {
public:
    FBZZ_CORE_API static void Debug(const char* fmt, ...);
    FBZZ_CORE_API static void Info (const char* fmt, ...);
    FBZZ_CORE_API static void Warn (const char* fmt, ...);
    FBZZ_CORE_API static void Error(const char* fmt, ...);

    FBZZ_CORE_API static void DebugAt(const char* file, int line, const char* fmt, ...);
    FBZZ_CORE_API static void InfoAt (const char* file, int line, const char* fmt, ...);
    FBZZ_CORE_API static void WarnAt (const char* file, int line, const char* fmt, ...);
    FBZZ_CORE_API static void ErrorAt(const char* file, int line, const char* fmt, ...);

    FBZZ_CORE_API static void SetMinLevel(LogLevel level);

    FBZZ_CORE_API static void AddSink(ILogSink* sink);
    FBZZ_CORE_API static void RemoveSink(ILogSink* sink);

private:
    FBZZ_CORE_API static LogLevel s_minLevel; ///< 出力する最も低いログレベル。
    static std::vector<ILogSink*> s_sinks; ///< 登録順に通知する非所有の出力先。
    FBZZ_CORE_API static void Log(LogLevel level, const char* fmt, va_list args);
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
