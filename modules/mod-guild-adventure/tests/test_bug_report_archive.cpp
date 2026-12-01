/*
 * Standalone offline unit tests for BugReportArchive (ZIP writer, log slicer, redactor, pruner).
 * Compiled directly against deps/zlib without AzerothCore.
 */

#include "BugReportArchive.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace GuildAdventure::BugArchive;

namespace
{
    int gPassed = 0;
    int gFailed = 0;

    void Check(bool cond, char const* msg)
    {
        if (cond)
            ++gPassed;
        else
        {
            ++gFailed;
            std::cerr << "FAIL: " << msg << "\n";
        }
    }

    void WriteFile(fs::path const& p, std::string const& content)
    {
        fs::create_directories(p.parent_path());
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
}

int main(int argc, char** argv)
{
    fs::path const tmpRoot = (argc > 1 && argv[1][0])
        ? fs::path(argv[1])
        : (fs::temp_directory_path() / "ga_bug_archive_test");
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::create_directories(tmpRoot, ec);

    // 1. Timestamp parsing
    {
        auto ts = ParseLogTimestamp("2026-11-30 13:45:12 INFO activity: Wartank won");
        Check(ts.has_value(), "valid AC log timestamp parses");
        Check(ts && ts->year == 2026 && ts->month == 11 && ts->day == 30, "date fields match");
        Check(ts && ts->hour == 13 && ts->minute == 45 && ts->second == 12, "time fields match");
        Check(ts && ts->dateYmd == "2026-11-30", "dateYmd matches");
        Check(ts && ts->secOfDay == 13 * 3600 + 45 * 60 + 12, "secOfDay matches");
        Check(!ParseLogTimestamp("not a timestamp").has_value(), "garbage rejected");
        Check(!ParseLogTimestamp("2026-13-40 99:99:99 bad").has_value(), "out-of-range rejected");
    }

    // 2. Sanitize & Redact
    {
        Check(SanitizeFilenameToken("Bot / Pathing?!") == "Bot-Pathing", "filename token sanitized");
        Check(SanitizeFilenameToken("!!!") == "item", "empty fallback token");

        std::string const r1 = RedactSensitive("Loading C:\\Users\\Alice\\Documents\\wow.conf");
        Check(r1 == "Loading <USER_HOME>\\Documents\\wow.conf", "Windows user home redacted");
        std::string const r2 = RedactSensitive("Path /home/bob/server/logs/Server.log");
        Check(r2 == "Path <USER_HOME>/server/logs/Server.log", "Unix user home redacted");
        std::string const r3 = RedactSensitive("LoginDatabaseInfo = \"127.0.0.1;3306;acore;secretpass;auth\"\nNormal line");
        Check(r3.find("secretpass") == std::string::npos && r3.find("Normal line") != std::string::npos,
            "DatabaseInfo line redacted while keeping normal lines");
    }

    // 3. Time slot resolution
    {
        int s = 0, e = 0;
        ResolveTimeSlot("all", s, e);
        Check(s == 0 && e == 86400, "all slot");
        ResolveTimeSlot("morning", s, e);
        Check(s == 6 * 3600 && e == 12 * 3600, "morning slot");
        ResolveTimeSlot("afternoon", s, e);
        Check(s == 12 * 3600 && e == 18 * 3600, "afternoon slot");
        ResolveTimeSlot("14:30", s, e);
        Check(s == 14 * 3600 + 15 * 60 && e == 14 * 3600 + 45 * 60, "HH:MM +/- 15m slot");
    }

    // 4. Multi-file log discovery, date scan, recent-minutes slice, date-window slice
    {
        fs::path const logsDir = tmpRoot / "logs";
        std::time_t const now = std::time(nullptr);
        std::string const today = FormatLocalDate(now);
        std::string const oldLine = "2026-11-28 09:15:00 INFO old event on Nov 28\n"
                                    "2026-11-28 15:20:00 ERROR Wartank died on Nov 28 afternoon\n"
                                    "  stack continuation line\n"
                                    "2026-11-28 21:00:00 INFO late Nov 28 line\n";
        WriteFile(logsDir / "GuildAdventure.log.1", oldLine);

        std::string const curLog =
            FormatLocalDateTime(now - 3600) + " INFO one hour ago (excluded from 10m)\n" +
            FormatLocalDateTime(now - 300) + " INFO Wartank started quest (included)\n" +
            "  continuation line inside window\n" +
            FormatLocalDateTime(now - 30) + " ERROR C:\\Users\\SecretName\\path boom\n";
        WriteFile(logsDir / "GuildAdventure.log", curLog);

        auto files = FindLogFiles(logsDir, "GuildAdventure.log");
        Check(files.size() == 2, "finds primary + rotated log");

        auto dates = ScanAvailableLogDates(logsDir, 14);
        Check(dates.size() >= 2, "scans dates across rotated + current log");
        Check(dates.front() == today, "newest date first");

        auto recent = SliceRecentMinutes(logsDir, "GuildAdventure.log", now, 10, 65536, "Wartank");
        Check(recent.linesIncluded == 3, "recent 10m slice includes 2 timestamped + 1 continuation line");
        Check(recent.content.find("one hour ago") == std::string::npos, "excludes 1h old line");
        Check(recent.content.find("continuation line inside window") != std::string::npos, "keeps continuation line");
        Check(recent.content.find("SecretName") == std::string::npos && recent.content.find("<USER_HOME>") != std::string::npos,
            "redacts user path in sliced log");

        auto pastAfternoon = SliceDateWindow(logsDir, "GuildAdventure.log", "2026-11-28", 12 * 3600, 18 * 3600, 65536, "Wartank");
        Check(pastAfternoon.linesIncluded == 2, "past afternoon window keeps timestamped + continuation line");
        Check(pastAfternoon.content.find("09:15:00") == std::string::npos, "excludes morning");
        Check(pastAfternoon.content.find("21:00:00") == std::string::npos, "excludes evening");
        Check(pastAfternoon.content.find("stack continuation line") != std::string::npos, "keeps continuation line in date window");

        // Overflow priority retention test
        std::string hugeDay;
        for (int i = 0; i < 400; ++i)
            hugeDay += "2026-11-27 10:00:00 INFO filler noise line number " + std::to_string(i) + " padding padding padding\n";
        hugeDay += "2026-11-27 10:05:00 ERROR Wartank CRITICAL_MARKER_LINE\n";
        for (int i = 0; i < 100; ++i)
            hugeDay += "2026-11-27 10:10:00 INFO tail noise line " + std::to_string(i) + "\n";
        WriteFile(logsDir / "Server.log", hugeDay);

        auto trimmed = SliceDateWindow(logsDir, "Server.log", "2026-11-27", 0, 86400, 4096, "Wartank");
        Check(trimmed.truncated, "marks oversized slice as truncated");
        Check(trimmed.content.find("CRITICAL_MARKER_LINE") != std::string::npos, "preserves priority bot/error line when trimmed");
    }

    // 5. ZIP creation (small STORE + large DEFLATE)
    {
        fs::path const zipPath = tmpRoot / "GA-Bug-test.zip";
        ZipWriter zw;
        zw.AddFile("tiny.txt", "hello");
        std::string big(8000, 'A');
        big += "\nMiddle unique payload 12345\n";
        big.append(8000, 'B');
        zw.AddFile("SUMMARY.md", "# Bug Report\n\nSummary text.\n");
        zw.AddFile("logs/GuildAdventure.log", big);
        std::string err;
        bool const ok = zw.WriteToFile(zipPath, err);
        Check(ok, "ZipWriter::WriteToFile succeeds");
        Check(fs::exists(zipPath), "zip file created");
        auto const sz = fs::file_size(zipPath);
        Check(sz > 100 && sz < 2000, "DEFLATE compressed 16 KB text below 2 KB");
    }

    // 6. Report pruning
    {
        fs::path const repDir = tmpRoot / "bugreports";
        WriteFile(repDir / "GA-Bug-20261125-000001-a.zip", "1");
        WriteFile(repDir / "GA-Bug-20261126-000002-b.zip", "2");
        WriteFile(repDir / "GA-Bug-20261127-000003-c.zip", "3");
        WriteFile(repDir / "unrelated.zip", "keep");
        std::size_t const removed = PruneOldReports(repDir, 2);
        Check(removed == 1, "pruned oldest excess report");
        Check(fs::exists(repDir / "unrelated.zip"), "unrelated file untouched");
    }

    // 7. Recent auto-screenshot discovery, ZIP packing, and deletion on uncheck
    {
        fs::path const shotsDir = tmpRoot / "Screenshots";
        WriteFile(shotsDir / "unrelated.jpg", "not-a-wow-screenshot");
        WriteFile(shotsDir / "WoWScrnShot_120126_001500.jpg", "FAKE_JPEG_PAYLOAD_12345");
        std::time_t const now = std::time(nullptr);
        auto found = FindRecentScreenshot(shotsDir, now);
        Check(found.has_value() && found->filename() == "WoWScrnShot_120126_001500.jpg",
            "FindRecentScreenshot matches fresh WoWScrnShot file");
        std::string bytes;
        Check(found && ReadFileBytes(*found, 1024 * 1024, bytes) && bytes == "FAKE_JPEG_PAYLOAD_12345",
            "ReadFileBytes loads screenshot payload");
        // Verify far-away timestamp does not match or delete.
        Check(!FindRecentScreenshot(shotsDir, now - 3600).has_value(),
            "FindRecentScreenshot ignores screenshots outside time window");
        Check(!DeleteRecentScreenshot(shotsDir, now - 3600),
            "DeleteRecentScreenshot refuses to delete out-of-window screenshot");
        Check(DeleteRecentScreenshot(shotsDir, now),
            "DeleteRecentScreenshot removes matching fresh auto-screenshot");
        Check(!fs::exists(shotsDir / "WoWScrnShot_120126_001500.jpg"),
            "auto-screenshot deleted from disk");
        Check(fs::exists(shotsDir / "unrelated.jpg"),
            "unrelated image file untouched by DeleteRecentScreenshot");
    }

    std::cout << gPassed << " checks passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
