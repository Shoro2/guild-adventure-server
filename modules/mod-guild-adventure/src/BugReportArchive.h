/*
 * BugReportArchive: self-contained ZIP archive writer (zlib DEFLATE), AzerothCore log slicer
 * (recent N minutes or specific YYYY-MM-DD date/window across primary + rotated files),
 * path/credential redactor, and old-report pruner.
 *
 * Zero AzerothCore dependencies so it compiles and tests standalone with tests/test_bug_report_archive.cpp.
 */

#ifndef MOD_GUILD_ADVENTURE_BUG_REPORT_ARCHIVE_H
#define MOD_GUILD_ADVENTURE_BUG_REPORT_ARCHIVE_H

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace GuildAdventure::BugArchive
{
    struct LogTimestamp
    {
        int year = 0;
        int month = 0;
        int day = 0;
        int hour = 0;
        int minute = 0;
        int second = 0;
        std::time_t epoch = 0;
        int secOfDay = 0;
        std::string dateYmd; // "YYYY-MM-DD"
    };

    // Parses a leading "YYYY-MM-DD HH:MM:SS" timestamp (as written by AzerothCore file appenders).
    [[nodiscard]] std::optional<LogTimestamp> ParseLogTimestamp(std::string_view line);

    // Formats local time as "YYYY-MM-DD" or "YYYY-MM-DD HH:MM:SS" or "YYYYMMDD-HHMMSS".
    [[nodiscard]] std::string FormatLocalDate(std::time_t epoch);
    [[nodiscard]] std::string FormatLocalDateTime(std::time_t epoch);
    [[nodiscard]] std::string FormatFileStamp(std::time_t epoch);

    // Keeps only [A-Za-z0-9_-], collapsed and capped at maxLen (for safe cross-platform filenames).
    [[nodiscard]] std::string SanitizeFilenameToken(std::string_view raw, std::size_t maxLen = 24);

    // Masks OS user home paths and accidental DB/password strings before writing into shareable archives.
    [[nodiscard]] std::string RedactSensitive(std::string_view input);

    // Finds primary + rotated files matching a base log name (e.g. "GuildAdventure.log") in logsDir,
    // ordered oldest-to-newest by last write time.
    [[nodiscard]] std::vector<std::filesystem::path> FindLogFiles(
        std::filesystem::path const& logsDir, std::string_view baseFileName);

    // Scans available YYYY-MM-DD dates present across the guild/server log files, newest first (up to maxDays).
    [[nodiscard]] std::vector<std::string> ScanAvailableLogDates(
        std::filesystem::path const& logsDir, std::size_t maxDays = 14);

    struct LogSliceResult
    {
        std::string content;
        std::size_t linesIncluded = 0;
        std::size_t linesDropped = 0;
        bool truncated = false;
        std::vector<std::string> sourceFiles;
    };

    // Extracts lines from the last `recentMinutes` relative to `nowEpoch` across matching log files.
    [[nodiscard]] LogSliceResult SliceRecentMinutes(
        std::filesystem::path const& logsDir,
        std::string_view baseFileName,
        std::time_t nowEpoch,
        uint32_t recentMinutes,
        std::size_t maxBytes,
        std::string_view priorityToken = {});

    // Extracts lines matching `dateYmd` ("YYYY-MM-DD") within [startSecOfDay, endSecOfDay] (0..86400).
    // When output exceeds maxBytes, prioritizes lines mentioning `priorityToken` or errors/warnings.
    [[nodiscard]] LogSliceResult SliceDateWindow(
        std::filesystem::path const& logsDir,
        std::string_view baseFileName,
        std::string_view dateYmd,
        int startSecOfDay,
        int endSecOfDay,
        std::size_t maxBytes,
        std::string_view priorityToken = {});

    // Resolves time-slot token ("all", "morning", "afternoon", "evening", "night", or "HH:MM") into [startSec, endSec].
    void ResolveTimeSlot(std::string_view slot, int& outStartSec, int& outEndSec);

    // Minimal PKZIP 2.0 archive writer using raw DEFLATE via zlib (falls back to STORE for incompressible data).
    class ZipWriter
    {
    public:
        void AddFile(std::string const& archivePath, std::string_view data, std::time_t modTime = 0);
        [[nodiscard]] bool WriteToFile(std::filesystem::path const& targetPath, std::string& outError) const;
        [[nodiscard]] std::vector<uint8_t> BuildBytes() const;
        [[nodiscard]] std::size_t EntryCount() const { return _entries.size(); }

    private:
        struct Entry
        {
            std::string name;
            uint16_t method = 0;
            uint16_t dosTime = 0;
            uint16_t dosDate = 0;
            uint32_t crc32 = 0;
            uint32_t uncompressedSize = 0;
            std::vector<uint8_t> payload;
        };

        std::vector<Entry> _entries;
    };

    // Keeps at most `maxFiles` newest "GA-Bug-*.zip" files in reportsDir (0 = keep all). Returns deleted count.
    std::size_t PruneOldReports(std::filesystem::path const& reportsDir, std::size_t maxFiles);

    // Finds the WoW auto-screenshot ("WoWScrnShot_*.jpg/.jpeg/.tga/.png") in screenshotsDir whose last-write
    // timestamp lies closest to `takenAtEpoch` within [takenAtEpoch - maxBeforeSec, takenAtEpoch + maxAfterSec].
    [[nodiscard]] std::optional<std::filesystem::path> FindRecentScreenshot(
        std::filesystem::path const& screenshotsDir, std::time_t takenAtEpoch,
        int maxBeforeSec = 10, int maxAfterSec = 25);

    // Reads a binary file (up to `maxBytes`) into `outBytes`. Returns false on error or oversized file.
    [[nodiscard]] bool ReadFileBytes(std::filesystem::path const& filePath, std::size_t maxBytes, std::string& outBytes);

    // Deletes the matching auto-screenshot near `takenAtEpoch` (never touches unrelated files). Returns true if removed.
    bool DeleteRecentScreenshot(std::filesystem::path const& screenshotsDir, std::time_t takenAtEpoch,
        int maxBeforeSec = 10, int maxAfterSec = 25);
}

#endif
