/*
 * OctiBotMatchSpec.cxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#include "OctiBotMatchSpec.hxx"

#include <cstddef>

namespace octi {

namespace {

constexpr std::size_t kMaxMatchSpecInputBytes = 4096;
constexpr std::size_t kMaxMatchSpecErrorBytes = 160;

inline bool isTokenDelimiter(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\v' || c == '\f' || c == ',';
}

inline bool isLeadingWrapperChar(char c)
{
    return c == '(' || c == '[' || c == '"' || c == '\'';
}

inline bool isTrailingWrapperOrPunctChar(char c)
{
    return c == ')' || c == ']' || c == '"' || c == '\'' ||
           c == '.' || c == ';' || c == ':' || c == '!' || c == '?';
}

inline bool isAsciiDigit(char c)
{
    return c >= '0' && c <= '9';
}

inline bool isAsciiLowerAlnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

std::string sanitizeTokenSnippet(const std::string &tok)
{
    std::string out;
    const std::size_t limit = (tok.size() < 32) ? tok.size() : 32;
    out.reserve(limit + 3);
    for (std::size_t i = 0; i < limit; ++i) {
        const unsigned char uc = static_cast<unsigned char>(tok[i]);
        if (uc >= 32 && uc < 127) {
            out.push_back(tok[i]);
        } else {
            out.push_back('?');
        }
    }
    if (tok.size() > limit) {
        out += "...";
    }
    return out;
}

MatchSpecParseResult makeParseError(const std::string &msg)
{
    MatchSpecParseResult res;
    res.ok = false;
    if (msg.size() <= kMaxMatchSpecErrorBytes) {
        res.error = msg;
    } else {
        res.error = msg.substr(0, kMaxMatchSpecErrorBytes);
    }
    return res;
}

bool isBareRoomIdToken(const std::string &low)
{
    if (low.size() <= 2 || low[0] != 'g' || low[1] != '-') {
        return false;
    }
    bool hasAlnum = false;
    for (std::size_t i = 2; i < low.size(); ++i) {
        const char c = low[i];
        if (isAsciiLowerAlnum(c)) {
            hasAlnum = true;
        } else if (c != '-') {
            return false;
        }
    }
    return hasAlnum;
}

bool tryParseValidTimedClock(const std::string &low, int &minutesOut, int &secondsOut)
{
    const std::size_t plusPos = low.find('+');
    if (plusPos == std::string::npos) {
        return false;
    }

    std::size_t leftDigitsEnd = plusPos;
    bool leftHasM = false;
    if (leftDigitsEnd > 0 && low[leftDigitsEnd - 1] == 'm') {
        leftHasM = true;
        --leftDigitsEnd;
    }

    const std::size_t rightDigitsStart = plusPos + 1;
    std::size_t rightDigitsEnd = low.size();
    bool rightHasS = false;
    if (rightDigitsEnd > rightDigitsStart && low[rightDigitsEnd - 1] == 's') {
        rightHasS = true;
        --rightDigitsEnd;
    }

    // <M>+<S>s (e.g. 10+0s) is intentionally rejected; only <M>m+<S>s, <M>m+<S>, or <M>+<S> are valid.
    if (rightHasS && !leftHasM) {
        return false;
    }

    const std::size_t leftLen = leftDigitsEnd;
    if (leftLen < 1 || leftLen > 4 || rightDigitsEnd <= rightDigitsStart) {
        return false;
    }
    const std::size_t rightLen = rightDigitsEnd - rightDigitsStart;
    if (rightLen < 1 || rightLen > 4) {
        return false;
    }

    int m = 0;
    for (std::size_t i = 0; i < leftDigitsEnd; ++i) {
        if (!isAsciiDigit(low[i])) {
            return false;
        }
        m = m * 10 + static_cast<int>(low[i] - '0');
    }

    int s = 0;
    for (std::size_t i = rightDigitsStart; i < rightDigitsEnd; ++i) {
        if (!isAsciiDigit(low[i])) {
            return false;
        }
        s = s * 10 + static_cast<int>(low[i] - '0');
    }

    if (m < 1 || m > 1440 || s < 0 || s > 3600) {
        return false;
    }

    minutesOut = m;
    secondsOut = s;
    return true;
}

bool isBareOrSignedDurationWithUnit(const std::string &low)
{
    std::size_t idx = 0;
    if (idx < low.size() && low[idx] == '-') {
        ++idx;
    }
    const std::size_t digitsStart = idx;
    while (idx < low.size() && isAsciiDigit(low[idx])) {
        ++idx;
    }
    if (idx == digitsStart || idx == low.size()) {
        return false;
    }

    const std::string unit = low.substr(idx);
    return unit == "m" || unit == "min" || unit == "mins" ||
           unit == "minute" || unit == "minutes" ||
           unit == "s" || unit == "sec" || unit == "secs" ||
           unit == "second" || unit == "seconds" ||
           unit == "h" || unit == "hr" || unit == "hrs" ||
           unit == "hour" || unit == "hours" ||
           unit == "ms";
}

} // namespace

MatchSpecParseResult parseMatchSpecText(const std::string &text)
{
    if (text.size() > kMaxMatchSpecInputBytes) {
        return makeParseError("message too long to parse match settings");
    }

    MatchSpecParseResult res;
    bool sawTimedWord = false;

    std::size_t pos = 0;
    const std::size_t n = text.size();
    while (pos < n) {
        while (pos < n && isTokenDelimiter(text[pos])) {
            ++pos;
        }
        if (pos >= n) {
            break;
        }

        const std::size_t tokStart = pos;
        while (pos < n && !isTokenDelimiter(text[pos])) {
            ++pos;
        }
        const std::size_t tokEnd = pos;

        std::size_t b = tokStart;
        std::size_t e = tokEnd;
        bool stripped = true;
        while (stripped && b < e) {
            stripped = false;
            if (b < e && isLeadingWrapperChar(text[b])) {
                ++b;
                stripped = true;
            }
            if (b < e && isTrailingWrapperOrPunctChar(text[e - 1])) {
                --e;
                stripped = true;
            }
        }

        if (b >= e) {
            continue;
        }

        if (text[b] == '@' || text[b] == '#') {
            continue;
        }

        std::string low;
        low.reserve(e - b);
        for (std::size_t i = b; i < e; ++i) {
            const char c = text[i];
            if (c >= 'A' && c <= 'Z') {
                low.push_back(static_cast<char>(c - 'A' + 'a'));
            } else {
                low.push_back(c);
            }
        }

        if (isBareRoomIdToken(low)) {
            continue;
        }

        OctiGameMode pm = GAME_MODE_2;
        int pb = 3;
        bool psp = false;
        bool ped = false;
        if (parseOctiVariantCode(low, pm, pb, psp, ped)) {
            const OctiVariantSpec cand = OctiVariantSpec::fromCode(low);
            if (res.hasVariant &&
                (cand.mode != res.variant.mode ||
                 cand.bases != res.variant.bases ||
                 cand.superProngs != res.variant.superProngs ||
                 cand.edgeless != res.variant.edgeless)) {
                return makeParseError("conflicting variants");
            }
            res.hasVariant = true;
            res.variant = cand;
            continue;
        }

        if (low == "untimed") {
            if (res.clock.present) {
                return makeParseError("conflicting clock settings");
            }
            res.clock.present = true;
            res.clock.timed = false;
            res.clock.initialMs = 0;
            res.clock.incrementMs = 0;
            continue;
        }

        int m = 0;
        int s = 0;
        if (tryParseValidTimedClock(low, m, s)) {
            if (res.clock.present) {
                return makeParseError("conflicting clock settings");
            }
            res.clock.present = true;
            res.clock.timed = true;
            res.clock.initialMs = static_cast<std::int64_t>(m) * 60000LL;
            res.clock.incrementMs = static_cast<std::int64_t>(s) * 1000LL;
            continue;
        }

        if (low.find('+') != std::string::npos) {
            const std::string rawTok = text.substr(b, e - b);
            return makeParseError(
                "invalid clock '" + sanitizeTokenSnippet(rawTok) +
                "'; expected <1..1440>m+<0..3600>s or untimed (use e.g. 10m+0s)");
        }

        if (isBareOrSignedDurationWithUnit(low)) {
            const std::string rawTok = text.substr(b, e - b);
            return makeParseError(
                "invalid clock '" + sanitizeTokenSnippet(rawTok) +
                "'; bare duration requires increment (use e.g. 10m+0s)");
        }

        if (low == "minute" || low == "minutes" || low == "seconds" || low == "increment") {
            return makeParseError("unsupported clock phrasing; use e.g. 10m+0s or untimed");
        }

        if (low == "timed") {
            sawTimedWord = true;
            continue;
        }
    }

    if (sawTimedWord) {
        if (res.clock.present && !res.clock.timed) {
            return makeParseError("conflicting clock settings");
        }
        if (!res.clock.present) {
            return makeParseError("missing clock after 'timed' (use e.g. 10m+0s)");
        }
    }

    return res;
}

void applyMatchSpecToOverride(const MatchSpecParseResult &spec, BotMatchOverride &ov)
{
    if (spec.hasVariant) {
        ov.hostMode = spec.variant.mode;
        ov.hostBases = (spec.variant.mode == "OFK") ? 1 : spec.variant.bases;
        ov.hasHostSuperProngs = true;
        ov.hostSuperProngs = (spec.variant.mode == "OFK") ? false : spec.variant.superProngs;
        ov.hasHostEdgeless = true;
        ov.hostEdgeless = (spec.variant.mode == "OFK") ? false : spec.variant.edgeless;
    }

    if (spec.clock.present) {
        ov.hasHostTimeControl = true;
        ov.hostTimeControlEnabled = spec.clock.timed;
        if (spec.clock.timed) {
            ov.hasHostInitialMs = true;
            ov.hostInitialMs = spec.clock.initialMs;
            ov.hasHostIncrementMs = true;
            ov.hostIncrementMs = spec.clock.incrementMs;
        } else {
            ov.hasHostInitialMs = false;
            ov.hostInitialMs = 0;
            ov.hasHostIncrementMs = false;
            ov.hostIncrementMs = 0;
        }
    }
}

std::string formatClockLabel(bool timed, std::int64_t initialMs, std::int64_t incrementMs)
{
    if (!timed) {
        return "untimed";
    }

    const std::int64_t safeInitMs = (initialMs > 0) ? initialMs : 0;
    const std::int64_t safeIncMs = (incrementMs > 0) ? incrementMs : 0;

    if (safeInitMs == 0 || (safeInitMs % 1000) != 0 || (safeIncMs % 1000) != 0) {
        return std::to_string(safeInitMs) + "ms+" + std::to_string(safeIncMs) + "ms";
    }

    const std::int64_t initSec = safeInitMs / 1000;
    const std::int64_t incSec = safeIncMs / 1000;
    if (initSec >= 60 && (initSec % 60) == 0) {
        return std::to_string(initSec / 60) + "m+" + std::to_string(incSec) + "s";
    }
    return std::to_string(initSec) + "s+" + std::to_string(incSec) + "s";
}

} // namespace octi

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
