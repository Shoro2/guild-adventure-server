/*
 * BugReportArchive implementation. See BugReportArchive.h.
 */

#include "BugReportArchive.h"
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace GuildAdventure::BugArchive
{
    namespace
    {
        bool LocalTimeSafe(std::time_t epoch, std::tm& out)
        {
#ifdef _WIN32
            return localtime_s(&out, &epoch) == 0;
#else
            return localtime_r(&epoch, &out) != nullptr;
#endif
        }

        bool ParseDigits(std::string_view sv, std::size_t pos, std::size_t len, int& out)
        {
            if (pos + len > sv.size())
                return false;
            int v = 0;
            for (std::size_t i = 0; i < len; ++i)
            {
                unsigned char const c = static_cast<unsigned char>(sv[pos + i]);
                if (c < '0' || c > '9')
                    return false;
                v = v * 10 + (c - '0');
            }
            out = v;
            return true;
        }

        std::string ToLowerAscii(std::string_view s)
        {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s)
                out.push_back(static_cast<char>(std::tolower(c)));
            return out;
        }

        bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle)
        {
            if (needle.empty() || needle.size() > haystack.size())
                return false;
            auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                [](char a, char b)
                {
                    return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                });
            return it != haystack.end();
        }

        bool IsHighPriorityLogLine(std::string_view line, std::string_view priorityToken)
        {
            if (!priorityToken.empty() && ContainsCaseInsensitive(line, priorityToken))
                return true;
            if (ContainsCaseInsensitive(line, "ERROR") || ContainsCaseInsensitive(line, "FATAL") ||
                ContainsCaseInsensitive(line, "WARN") || ContainsCaseInsensitive(line, "died") ||
                ContainsCaseInsensitive(line, "crash") || ContainsCaseInsensitive(line, "stuck") ||
                ContainsCaseInsensitive(line, "evad"))
                return true;
            return false;
        }

        void AppendU16(std::vector<uint8_t>& out, uint16_t v)
        {
            out.push_back(static_cast<uint8_t>(v & 0xFFu));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        }

        void AppendU32(std::vector<uint8_t>& out, uint32_t v)
        {
            out.push_back(static_cast<uint8_t>(v & 0xFFu));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
            out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
            out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        }

        void EpochToDosTime(std::time_t epoch, uint16_t& dosTime, uint16_t& dosDate)
        {
            if (epoch <= 0)
                epoch = std::time(nullptr);
            std::tm t{};
            if (!LocalTimeSafe(epoch, t))
            {
                dosTime = 0;
                dosDate = 0x21; // 1980-01-01
                return;
            }
            int const year = std::clamp(t.tm_year + 1900, 1980, 2107);
            dosTime = static_cast<uint16_t>(((t.tm_hour & 0x1F) << 11) | ((t.tm_min & 0x3F) << 5) | ((t.tm_sec / 2) & 0x1F));
            dosDate = static_cast<uint16_t>((((year - 1980) & 0x7F) << 9) | (((t.tm_mon + 1) & 0x0F) << 5) | (t.tm_mday & 0x1F));
        }

        bool RawDeflate(std::string_view input, std::vector<uint8_t>& out)
        {
            if (input.empty())
            {
                out.clear();
                return true;
            }
            z_stream zs{};
            if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
                return false;

            std::size_t const bound = static_cast<std::size_t>(deflateBound(&zs, static_cast<uLong>(input.size())));
            out.resize(bound + 64);

            zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
            zs.avail_in = static_cast<uInt>(input.size());
            zs.next_out = out.data();
            zs.avail_out = static_cast<uInt>(out.size());

            // Stream in chunks if input > 4 GB? Bug report files are always < 64 MB, safe in one pass.
            int const rc = deflate(&zs, Z_FINISH);
            std::size_t const totalOut = static_cast<std::size_t>(zs.total_out);
            deflateEnd(&zs);
            if (rc != Z_STREAM_END)
                return false;
            out.resize(totalOut);
            return true;
        }

        void StripTrailingCr(std::string& line)
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                line.pop_back();
        }

        bool MatchesLogStem(std::string const& fileNameLower, std::string const& stemLower, std::string const& extLower)
        {
            std::string const fullLower = stemLower + extLower;
            if (fileNameLower == fullLower)
                return true;
            // Rotated patterns: "GuildAdventure.log.1", "GuildAdventure_2026-11-29.log", "2026-11-29_GuildAdventure.log"
            if (fileNameLower.size() > fullLower.size() &&
                fileNameLower.compare(0, fullLower.size(), fullLower) == 0 &&
                (fileNameLower[fullLower.size()] == '.' || fileNameLower[fullLower.size()] == '_' || fileNameLower[fullLower.size()] == '-'))
                return true;
            if (!extLower.empty() && fileNameLower.size() > stemLower.size() + extLower.size() &&
                fileNameLower.compare(fileNameLower.size() - extLower.size(), extLower.size(), extLower) == 0)
            {
                std::string_view const body(fileNameLower.data(), fileNameLower.size() - extLower.size());
                if (body.compare(0, stemLower.size(), stemLower) == 0 &&
                    (body[stemLower.size()] == '_' || body[stemLower.size()] == '-' || body[stemLower.size()] == '.'))
                    return true;
                if (body.size() > stemLower.size() + 1 &&
                    body.compare(body.size() - stemLower.size(), stemLower.size(), stemLower) == 0)
                {
                    char const sep = body[body.size() - stemLower.size() - 1];
                    if (sep == '_' || sep == '-' || sep == '.')
                        return true;
                }
            }
            return false;
        }

        // Reads lines starting near the tail of `file` where timestamps are >= cutoffEpoch.
        std::streamoff FindTailStartOffset(std::ifstream& in, std::streamoff fileSize, std::time_t cutoffEpoch)
        {
            constexpr std::streamoff BlockSize = 256 * 1024;
            if (fileSize <= BlockSize)
                return 0;

            std::streamoff pos = fileSize;
            while (pos > 0)
            {
                std::streamoff const nextPos = std::max<std::streamoff>(0, pos - BlockSize);
                in.clear();
                in.seekg(nextPos);
                std::string line;
                if (nextPos > 0)
                    std::getline(in, line); // discard partial first line

                // Check the first few timestamped lines in this block.
                bool sawOlder = false;
                for (int i = 0; i < 16 && std::getline(in, line); ++i)
                {
                    StripTrailingCr(line);
                    if (auto ts = ParseLogTimestamp(line))
                    {
                        if (ts->epoch < cutoffEpoch)
                            sawOlder = true;
                        break;
                    }
                }
                if (sawOlder)
                    return nextPos;
                pos = nextPos;
            }
            return 0;
        }
    }

    std::optional<LogTimestamp> ParseLogTimestamp(std::string_view line)
    {
        if (line.size() < 19)
            return std::nullopt;
        if (line[4] != '-' || line[7] != '-' || (line[10] != ' ' && line[10] != 'T') || line[13] != ':' || line[16] != ':')
            return std::nullopt;

        LogTimestamp ts;
        if (!ParseDigits(line, 0, 4, ts.year) || !ParseDigits(line, 5, 2, ts.month) ||
            !ParseDigits(line, 8, 2, ts.day) || !ParseDigits(line, 11, 2, ts.hour) ||
            !ParseDigits(line, 14, 2, ts.minute) || !ParseDigits(line, 17, 2, ts.second))
            return std::nullopt;

        if (ts.year < 2000 || ts.year > 2100 || ts.month < 1 || ts.month > 12 ||
            ts.day < 1 || ts.day > 31 || ts.hour < 0 || ts.hour > 23 ||
            ts.minute < 0 || ts.minute > 59 || ts.second < 0 || ts.second > 60)
            return std::nullopt;

        std::tm t{};
        t.tm_year = ts.year - 1900;
        t.tm_mon = ts.month - 1;
        t.tm_mday = ts.day;
        t.tm_hour = ts.hour;
        t.tm_min = ts.minute;
        t.tm_sec = ts.second;
        t.tm_isdst = -1;
        ts.epoch = std::mktime(&t);
        ts.secOfDay = ts.hour * 3600 + ts.minute * 60 + ts.second;
        ts.dateYmd = std::string(line.substr(0, 10));
        return ts;
    }

    std::string FormatLocalDate(std::time_t epoch)
    {
        std::tm t{};
        if (!LocalTimeSafe(epoch, t))
            return "1970-01-01";
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
        return buf;
    }

    std::string FormatLocalDateTime(std::time_t epoch)
    {
        std::tm t{};
        if (!LocalTimeSafe(epoch, t))
            return "1970-01-01 00:00:00";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        return buf;
    }

    std::string FormatFileStamp(std::time_t epoch)
    {
        std::tm t{};
        if (!LocalTimeSafe(epoch, t))
            return "19700101-000000";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        return buf;
    }

    std::string SanitizeFilenameToken(std::string_view raw, std::size_t maxLen)
    {
        std::string out;
        out.reserve(std::min(raw.size(), maxLen));
        bool lastDash = false;
        for (unsigned char c : raw)
        {
            if (std::isalnum(c))
            {
                out.push_back(static_cast<char>(c));
                lastDash = false;
            }
            else if ((c == '-' || c == '_' || c == ' ' || c == '/') && !out.empty() && !lastDash)
            {
                out.push_back('-');
                lastDash = true;
            }
            if (out.size() >= maxLen)
                break;
        }
        while (!out.empty() && (out.back() == '-' || out.back() == '_'))
            out.pop_back();
        return out.empty() ? std::string("item") : out;
    }

    std::string RedactSensitive(std::string_view input)
    {
        std::string out;
        out.reserve(input.size());

        std::size_t i = 0;
        while (i < input.size())
        {
            // Match Windows user directory: "<Drive>:\Users\<name>\" or "<Drive>:/Users/<name>/"
            if (i + 9 < input.size() && std::isalpha(static_cast<unsigned char>(input[i])) && input[i + 1] == ':' &&
                (input[i + 2] == '\\' || input[i + 2] == '/'))
            {
                std::string_view const tail = input.substr(i + 3);
                if (tail.size() > 6 && ContainsCaseInsensitive(tail.substr(0, 5), "users") &&
                    (tail[5] == '\\' || tail[5] == '/'))
                {
                    std::size_t endUser = 6;
                    while (endUser < tail.size() && tail[endUser] != '\\' && tail[endUser] != '/' &&
                           tail[endUser] != ' ' && tail[endUser] != '"' && tail[endUser] != '\'' &&
                           tail[endUser] != '\r' && tail[endUser] != '\n')
                        ++endUser;
                    if (endUser > 6)
                    {
                        out.append("<USER_HOME>");
                        i += 3 + endUser;
                        continue;
                    }
                }
            }

            // Match Unix home directory: "/home/<name>/"
            if (i + 7 < input.size() && input.compare(i, 6, "/home/") == 0)
            {
                std::size_t endUser = i + 6;
                while (endUser < input.size() && input[endUser] != '/' && input[endUser] != ' ' &&
                       input[endUser] != '"' && input[endUser] != '\'' && input[endUser] != '\r' && input[endUser] != '\n')
                    ++endUser;
                if (endUser > i + 6)
                {
                    out.append("<USER_HOME>");
                    i = endUser;
                    continue;
                }
            }

            out.push_back(input[i]);
            ++i;
        }

        // Redact any accidental "DatabaseInfo = ..." or "password=..." tokens line by line.
        std::string cleaned;
        cleaned.reserve(out.size());
        std::size_t lineStart = 0;
        while (lineStart <= out.size())
        {
            std::size_t const nl = out.find('\n', lineStart);
            std::string_view const line = (nl == std::string::npos)
                ? std::string_view(out).substr(lineStart)
                : std::string_view(out).substr(lineStart, nl - lineStart);

            if (ContainsCaseInsensitive(line, "DatabaseInfo") && line.find(';') != std::string_view::npos)
                cleaned.append("[REDACTED DatabaseInfo]");
            else if (ContainsCaseInsensitive(line, "SOAP.Password") || ContainsCaseInsensitive(line, "RootPassword"))
                cleaned.append("[REDACTED Secret]");
            else
                cleaned.append(line);

            if (nl == std::string::npos)
                break;
            cleaned.push_back('\n');
            lineStart = nl + 1;
        }
        return cleaned;
    }

    std::vector<fs::path> FindLogFiles(fs::path const& logsDir, std::string_view baseFileName)
    {
        std::vector<std::pair<fs::file_time_type, fs::path>> found;
        std::error_code ec;
        if (logsDir.empty() || !fs::exists(logsDir, ec) || !fs::is_directory(logsDir, ec))
            return {};

        fs::path const basePath(baseFileName);
        std::string const stemLower = ToLowerAscii(basePath.stem().string());
        std::string const extLower = ToLowerAscii(basePath.extension().string());

        for (fs::directory_entry const& entry : fs::directory_iterator(logsDir, ec))
        {
            if (ec)
                break;
            if (!entry.is_regular_file(ec))
                continue;
            std::string const nameLower = ToLowerAscii(entry.path().filename().string());
            if (!MatchesLogStem(nameLower, stemLower, extLower))
                continue;
            auto mtime = entry.last_write_time(ec);
            if (ec)
                mtime = fs::file_time_type::min();
            found.emplace_back(mtime, entry.path());
        }

        std::sort(found.begin(), found.end(), [](auto const& a, auto const& b)
        {
            if (a.first != b.first)
                return a.first < b.first;
            return a.second.filename().string() < b.second.filename().string();
        });

        std::vector<fs::path> result;
        result.reserve(found.size());
        for (auto& [_, p] : found)
            result.push_back(std::move(p));
        return result;
    }

    std::vector<std::string> ScanAvailableLogDates(fs::path const& logsDir, std::size_t maxDays)
    {
        std::set<std::string, std::greater<>> dates;
        std::vector<fs::path> files = FindLogFiles(logsDir, "GuildAdventure.log");
        auto serverFiles = FindLogFiles(logsDir, "Server.log");
        files.insert(files.end(), serverFiles.begin(), serverFiles.end());

        for (fs::path const& file : files)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in)
                continue;
            in.seekg(0, std::ios::end);
            std::streamoff const size = in.tellg();
            if (size <= 0)
                continue;

            // Sample up to 16 evenly spaced offsets (plus start and tail) so even 50 MB logs scan in <5 ms.
            constexpr int Samples = 16;
            std::vector<std::streamoff> offsets;
            offsets.push_back(0);
            if (size > 4096)
            {
                for (int s = 1; s < Samples; ++s)
                    offsets.push_back((size * s) / Samples);
                offsets.push_back(std::max<std::streamoff>(0, size - 4096));
            }

            for (std::streamoff off : offsets)
            {
                in.clear();
                in.seekg(off);
                std::string line;
                if (off > 0)
                    std::getline(in, line); // partial line
                for (int k = 0; k < 20 && std::getline(in, line); ++k)
                {
                    StripTrailingCr(line);
                    if (auto ts = ParseLogTimestamp(line))
                        dates.insert(ts->dateYmd);
                }
            }
        }

        std::vector<std::string> out;
        for (std::string const& d : dates)
        {
            out.push_back(d);
            if (out.size() >= maxDays)
                break;
        }
        return out;
    }

    void ResolveTimeSlot(std::string_view slot, int& outStartSec, int& outEndSec)
    {
        outStartSec = 0;
        outEndSec = 86400;
        if (slot.empty() || slot == "all")
            return;
        if (slot == "night")
        {
            outStartSec = 0;
            outEndSec = 6 * 3600;
            return;
        }
        if (slot == "morning")
        {
            outStartSec = 6 * 3600;
            outEndSec = 12 * 3600;
            return;
        }
        if (slot == "afternoon")
        {
            outStartSec = 12 * 3600;
            outEndSec = 18 * 3600;
            return;
        }
        if (slot == "evening")
        {
            outStartSec = 18 * 3600;
            outEndSec = 86400;
            return;
        }
        // "HH:MM" -> +/- 15 minutes
        if (slot.size() == 5 && slot[2] == ':')
        {
            int hh = 0, mm = 0;
            if (ParseDigits(slot, 0, 2, hh) && ParseDigits(slot, 3, 2, mm) && hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59)
            {
                int const center = hh * 3600 + mm * 60;
                outStartSec = std::max(0, center - 15 * 60);
                outEndSec = std::min(86400, center + 15 * 60);
            }
        }
    }

    LogSliceResult SliceRecentMinutes(
        fs::path const& logsDir,
        std::string_view baseFileName,
        std::time_t nowEpoch,
        uint32_t recentMinutes,
        std::size_t maxBytes,
        std::string_view priorityToken)
    {
        LogSliceResult res;
        std::vector<fs::path> const files = FindLogFiles(logsDir, baseFileName);
        if (files.empty())
            return res;

        std::time_t const cutoff = nowEpoch - static_cast<std::time_t>(recentMinutes) * 60;
        std::vector<std::string> collected;
        std::size_t totalBytes = 0;

        for (fs::path const& file : files)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in)
                continue;
            in.seekg(0, std::ios::end);
            std::streamoff const fileSize = in.tellg();
            if (fileSize <= 0)
                continue;

            std::streamoff const startOff = FindTailStartOffset(in, fileSize, cutoff);
            in.clear();
            in.seekg(startOff);
            std::string line;
            if (startOff > 0)
                std::getline(in, line); // partial line

            bool inWindow = false;
            bool fileUsed = false;
            while (std::getline(in, line))
            {
                StripTrailingCr(line);
                if (auto ts = ParseLogTimestamp(line))
                    inWindow = (ts->epoch >= cutoff && ts->epoch <= nowEpoch + 120);
                if (!inWindow)
                    continue;
                fileUsed = true;
                std::string redacted = RedactSensitive(line);
                totalBytes += redacted.size() + 1;
                collected.push_back(std::move(redacted));
            }
            if (fileUsed)
                res.sourceFiles.push_back(file.filename().string());
        }

        // Fit within maxBytes: keep priority lines + newest tail lines.
        if (totalBytes <= maxBytes)
        {
            res.content.reserve(totalBytes);
            for (std::string const& l : collected)
            {
                res.content.append(l);
                res.content.push_back('\n');
            }
            res.linesIncluded = collected.size();
            return res;
        }

        res.truncated = true;
        std::size_t const tailBudget = (maxBytes * 2) / 3;
        std::size_t const prioBudget = maxBytes - tailBudget;

        std::size_t tailBytes = 0;
        std::size_t tailStart = collected.size();
        while (tailStart > 0 && tailBytes + collected[tailStart - 1].size() + 1 <= tailBudget)
        {
            --tailStart;
            tailBytes += collected[tailStart].size() + 1;
        }

        std::string headPrio;
        std::size_t prioCount = 0;
        for (std::size_t i = 0; i < tailStart; ++i)
        {
            if (IsHighPriorityLogLine(collected[i], priorityToken) &&
                headPrio.size() + collected[i].size() + 1 <= prioBudget)
            {
                headPrio.append(collected[i]);
                headPrio.push_back('\n');
                ++prioCount;
            }
            else
                ++res.linesDropped;
        }

        res.content.reserve(maxBytes + 128);
        if (!headPrio.empty())
            res.content.append(headPrio);
        res.content.append("[... " + std::to_string(res.linesDropped) + " earlier lines omitted to stay within size budget ...]\n");
        for (std::size_t i = tailStart; i < collected.size(); ++i)
        {
            res.content.append(collected[i]);
            res.content.push_back('\n');
        }
        res.linesIncluded = prioCount + (collected.size() - tailStart);
        return res;
    }

    LogSliceResult SliceDateWindow(
        fs::path const& logsDir,
        std::string_view baseFileName,
        std::string_view dateYmd,
        int startSecOfDay,
        int endSecOfDay,
        std::size_t maxBytes,
        std::string_view priorityToken)
    {
        LogSliceResult res;
        if (dateYmd.size() != 10)
            return res;

        std::vector<fs::path> const files = FindLogFiles(logsDir, baseFileName);
        if (files.empty())
            return res;

        // Collect matching lines; if raw matching volume exceeds maxBytes, switch to high-priority + rolling tail.
        std::vector<std::string> kept;
        std::vector<std::string> tailRing;
        std::size_t keptBytes = 0;
        std::size_t tailBytes = 0;
        std::size_t const tailBudget = maxBytes / 3;
        std::size_t const prioBudget = maxBytes - tailBudget;
        bool overflowed = false;

        for (fs::path const& file : files)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in)
                continue;

            bool inWindow = false;
            bool fileUsed = false;
            std::string line;
            while (std::getline(in, line))
            {
                StripTrailingCr(line);
                if (auto ts = ParseLogTimestamp(line))
                {
                    inWindow = (ts->dateYmd == dateYmd && ts->secOfDay >= startSecOfDay && ts->secOfDay <= endSecOfDay);
                    // Optimization: if file has strictly passed dateYmd, stop scanning this file.
                    if (ts->dateYmd > dateYmd)
                        break;
                }
                if (!inWindow)
                    continue;

                fileUsed = true;
                std::string redacted = RedactSensitive(line);
                std::size_t const lineLen = redacted.size() + 1;

                if (!overflowed)
                {
                    if (keptBytes + lineLen <= maxBytes)
                    {
                        keptBytes += lineLen;
                        kept.push_back(std::move(redacted));
                    }
                    else
                    {
                        // Transition to priority + rolling tail mode.
                        overflowed = true;
                        res.truncated = true;
                        std::vector<std::string> filtered;
                        std::size_t filteredBytes = 0;
                        for (std::string& prev : kept)
                        {
                            if (IsHighPriorityLogLine(prev, priorityToken) && filteredBytes + prev.size() + 1 <= prioBudget)
                            {
                                filteredBytes += prev.size() + 1;
                                filtered.push_back(std::move(prev));
                            }
                            else
                                ++res.linesDropped;
                        }
                        kept.swap(filtered);
                        keptBytes = filteredBytes;

                        if (IsHighPriorityLogLine(redacted, priorityToken) && keptBytes + lineLen <= prioBudget)
                        {
                            keptBytes += lineLen;
                            kept.push_back(redacted);
                        }
                        else
                            ++res.linesDropped;
                        tailBytes += lineLen;
                        tailRing.push_back(std::move(redacted));
                    }
                }
                else
                {
                    if (IsHighPriorityLogLine(redacted, priorityToken) && keptBytes + lineLen <= prioBudget)
                    {
                        keptBytes += lineLen;
                        kept.push_back(redacted);
                    }
                    else
                        ++res.linesDropped;

                    tailBytes += lineLen;
                    tailRing.push_back(std::move(redacted));
                    while (tailBytes > tailBudget && tailRing.size() > 1)
                    {
                        tailBytes -= tailRing.front().size() + 1;
                        tailRing.erase(tailRing.begin());
                    }
                }
            }
            if (fileUsed)
                res.sourceFiles.push_back(file.filename().string());
        }

        res.content.reserve(std::min(maxBytes + 256, keptBytes + tailBytes + 256));
        for (std::string const& l : kept)
        {
            res.content.append(l);
            res.content.push_back('\n');
        }
        res.linesIncluded = kept.size();
        if (overflowed && !tailRing.empty())
        {
            res.content.append("[... " + std::to_string(res.linesDropped) + " non-priority lines omitted; final tail follows ...]\n");
            for (std::string const& l : tailRing)
            {
                res.content.append(l);
                res.content.push_back('\n');
            }
            res.linesIncluded += tailRing.size();
        }
        return res;
    }

    void ZipWriter::AddFile(std::string const& archivePath, std::string_view data, std::time_t modTime)
    {
        Entry e;
        e.name = archivePath;
        std::replace(e.name.begin(), e.name.end(), '\\', '/');
        EpochToDosTime(modTime, e.dosTime, e.dosDate);
        e.uncompressedSize = static_cast<uint32_t>(data.size());

        uLong crc = ::crc32(0L, Z_NULL, 0);
        if (!data.empty())
            crc = ::crc32(crc, reinterpret_cast<Bytef const*>(data.data()), static_cast<uInt>(data.size()));
        e.crc32 = static_cast<uint32_t>(crc);

        std::vector<uint8_t> deflated;
        if (data.size() >= 64 && RawDeflate(data, deflated) && deflated.size() < data.size())
        {
            e.method = 8; // DEFLATE
            e.payload = std::move(deflated);
        }
        else
        {
            e.method = 0; // STORE
            e.payload.assign(data.begin(), data.end());
        }
        _entries.push_back(std::move(e));
    }

    std::vector<uint8_t> ZipWriter::BuildBytes() const
    {
        std::vector<uint8_t> out;
        std::vector<uint32_t> offsets;
        offsets.reserve(_entries.size());

        // 1. Local file headers + payloads
        for (Entry const& e : _entries)
        {
            offsets.push_back(static_cast<uint32_t>(out.size()));
            AppendU32(out, 0x04034B50u); // Local file header signature
            AppendU16(out, 20);          // Version needed to extract (2.0)
            AppendU16(out, 0x0800u);     // General purpose bit flag: UTF-8 filename
            AppendU16(out, e.method);
            AppendU16(out, e.dosTime);
            AppendU16(out, e.dosDate);
            AppendU32(out, e.crc32);
            AppendU32(out, static_cast<uint32_t>(e.payload.size()));
            AppendU32(out, e.uncompressedSize);
            AppendU16(out, static_cast<uint16_t>(e.name.size()));
            AppendU16(out, 0);           // Extra field length
            out.insert(out.end(), e.name.begin(), e.name.end());
            out.insert(out.end(), e.payload.begin(), e.payload.end());
        }

        // 2. Central directory
        uint32_t const cdOffset = static_cast<uint32_t>(out.size());
        for (std::size_t i = 0; i < _entries.size(); ++i)
        {
            Entry const& e = _entries[i];
            AppendU32(out, 0x02014B50u); // Central directory file header signature
            AppendU16(out, 20);          // Version made by
            AppendU16(out, 20);          // Version needed
            AppendU16(out, 0x0800u);     // UTF-8 filename
            AppendU16(out, e.method);
            AppendU16(out, e.dosTime);
            AppendU16(out, e.dosDate);
            AppendU32(out, e.crc32);
            AppendU32(out, static_cast<uint32_t>(e.payload.size()));
            AppendU32(out, e.uncompressedSize);
            AppendU16(out, static_cast<uint16_t>(e.name.size()));
            AppendU16(out, 0);           // Extra length
            AppendU16(out, 0);           // Comment length
            AppendU16(out, 0);           // Disk number start
            AppendU16(out, 0);           // Internal file attributes
            AppendU32(out, 0);           // External file attributes
            AppendU32(out, offsets[i]);
            out.insert(out.end(), e.name.begin(), e.name.end());
        }
        uint32_t const cdSize = static_cast<uint32_t>(out.size()) - cdOffset;

        // 3. End of central directory record
        AppendU32(out, 0x06054B50u);
        AppendU16(out, 0);
        AppendU16(out, 0);
        AppendU16(out, static_cast<uint16_t>(_entries.size()));
        AppendU16(out, static_cast<uint16_t>(_entries.size()));
        AppendU32(out, cdSize);
        AppendU32(out, cdOffset);
        AppendU16(out, 0);
        return out;
    }

    bool ZipWriter::WriteToFile(fs::path const& targetPath, std::string& outError) const
    {
        std::error_code ec;
        if (targetPath.has_parent_path())
        {
            fs::create_directories(targetPath.parent_path(), ec);
            if (ec)
            {
                outError = "Could not create report directory: " + ec.message();
                return false;
            }
        }

        std::vector<uint8_t> const bytes = BuildBytes();
        fs::path tmpPath = targetPath;
        tmpPath += ".tmp";

        {
            std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
            if (!out)
            {
                outError = "Could not open temporary file for writing.";
                return false;
            }
            out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            out.flush();
            if (!out)
            {
                outError = "Failed while writing zip archive.";
                return false;
            }
        }

        fs::rename(tmpPath, targetPath, ec);
        if (ec)
        {
            // Fallback on Windows if destination exists
            fs::remove(targetPath, ec);
            ec.clear();
            fs::rename(tmpPath, targetPath, ec);
            if (ec)
            {
                fs::remove(tmpPath, ec);
                outError = "Could not finalize report file: " + ec.message();
                return false;
            }
        }
        return true;
    }

    std::size_t PruneOldReports(fs::path const& reportsDir, std::size_t maxFiles)
    {
        if (maxFiles == 0)
            return 0;
        std::error_code ec;
        if (!fs::exists(reportsDir, ec) || !fs::is_directory(reportsDir, ec))
            return 0;

        std::vector<std::pair<fs::file_time_type, fs::path>> zips;
        for (fs::directory_entry const& entry : fs::directory_iterator(reportsDir, ec))
        {
            if (ec)
                break;
            if (!entry.is_regular_file(ec))
                continue;
            std::string const name = entry.path().filename().string();
            if (name.rfind("GA-Bug-", 0) == 0 && entry.path().extension() == ".zip")
            {
                auto mt = entry.last_write_time(ec);
                zips.emplace_back(ec ? fs::file_time_type::min() : mt, entry.path());
            }
        }
        if (zips.size() <= maxFiles)
            return 0;

        // Sort newest first, remove everything past maxFiles.
        std::sort(zips.begin(), zips.end(), [](auto const& a, auto const& b)
        {
            if (a.first != b.first)
                return a.first > b.first;
            return a.second.filename().string() > b.second.filename().string();
        });

        std::size_t removed = 0;
        for (std::size_t i = maxFiles; i < zips.size(); ++i)
        {
            std::error_code rmEc;
            if (fs::remove(zips[i].second, rmEc))
                ++removed;
        }
        return removed;
    }

    namespace
    {
        std::time_t FileTimeToEpoch(fs::file_time_type ft)
        {
            auto const sysNow = std::chrono::system_clock::now();
            auto const fileNow = fs::file_time_type::clock::now();
            auto const sysTime = std::chrono::time_point_cast<std::chrono::system_clock::duration>(ft - fileNow + sysNow);
            return std::chrono::system_clock::to_time_t(sysTime);
        }

        bool IsWowScreenshotFile(fs::path const& p)
        {
            std::string const name = ToLowerAscii(p.filename().string());
            if (name.rfind("wowscrnshot_", 0) != 0)
                return false;
            std::string const ext = ToLowerAscii(p.extension().string());
            return ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".png";
        }
    }

    std::optional<fs::path> FindRecentScreenshot(
        fs::path const& screenshotsDir, std::time_t takenAtEpoch, int maxBeforeSec, int maxAfterSec)
    {
        if (screenshotsDir.empty() || takenAtEpoch <= 0)
            return std::nullopt;
        std::error_code ec;
        if (!fs::exists(screenshotsDir, ec) || !fs::is_directory(screenshotsDir, ec))
            return std::nullopt;

        constexpr uintmax_t MaxShotBytes = 25u * 1024u * 1024u;
        std::optional<fs::path> best;
        long long bestDelta = (std::numeric_limits<long long>::max)();
        std::time_t bestEpoch = 0;

        for (fs::directory_entry const& entry : fs::directory_iterator(screenshotsDir, ec))
        {
            if (ec)
                break;
            if (!entry.is_regular_file(ec) || !IsWowScreenshotFile(entry.path()))
                continue;
            uintmax_t const sz = entry.file_size(ec);
            if (ec || sz == 0 || sz > MaxShotBytes)
                continue;
            auto const ft = entry.last_write_time(ec);
            if (ec)
                continue;
            std::time_t const mt = FileTimeToEpoch(ft);
            long long const diff = static_cast<long long>(mt) - static_cast<long long>(takenAtEpoch);
            if (diff < -static_cast<long long>(maxBeforeSec) || diff > static_cast<long long>(maxAfterSec))
                continue;
            long long const absDiff = diff < 0 ? -diff : diff;
            if (!best || absDiff < bestDelta || (absDiff == bestDelta && mt > bestEpoch))
            {
                best = entry.path();
                bestDelta = absDiff;
                bestEpoch = mt;
            }
        }
        return best;
    }

    bool ReadFileBytes(fs::path const& filePath, std::size_t maxBytes, std::string& outBytes)
    {
        outBytes.clear();
        std::error_code ec;
        auto const sz = fs::file_size(filePath, ec);
        if (ec || sz == 0 || sz > maxBytes)
            return false;
        std::ifstream in(filePath, std::ios::binary);
        if (!in)
            return false;
        outBytes.resize(static_cast<std::size_t>(sz));
        in.read(outBytes.data(), static_cast<std::streamsize>(sz));
        if (!in)
        {
            outBytes.clear();
            return false;
        }
        return true;
    }

    bool DeleteRecentScreenshot(
        fs::path const& screenshotsDir, std::time_t takenAtEpoch, int maxBeforeSec, int maxAfterSec)
    {
        auto const found = FindRecentScreenshot(screenshotsDir, takenAtEpoch, maxBeforeSec, maxAfterSec);
        if (!found)
            return false;
        std::error_code ec;
        return fs::remove(*found, ec) && !ec;
    }
}
