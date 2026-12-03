/*
 * OctiBotMatchSpec.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTIBOT_MATCH_SPEC_HXX
#define OCTIBOT_MATCH_SPEC_HXX

#include <cstdint>
#include <string>
#include "OctiBotAgent.hxx"
#include "OctiBotRunner.hxx"

namespace octi {

struct MatchClockSpec {
    bool present = false;          // true iff a valid clock token or "untimed" was parsed
    bool timed = false;
    std::int64_t initialMs = 0;    // > 0 when timed
    std::int64_t incrementMs = 0;  // >= 0
};

struct MatchSpecParseResult {
    bool ok = true;
    std::string error;             // non-empty iff ok == false; human-readable, <= 160 chars
    bool hasVariant = false;
    OctiVariantSpec variant;       // populated only from a canonical variant code token
    MatchClockSpec clock;
};

// Pure, allocation-bounded scan of whitespace/comma separated tokens.
MatchSpecParseResult parseMatchSpecText(const std::string &text);

// Applies only fields present in spec; never clears fields already set on ov.
void applyMatchSpecToOverride(const MatchSpecParseResult &spec, BotMatchOverride &ov);

// "10m+0s", "5m+3s", "90s+2s", "500ms+0ms", or "untimed".
std::string formatClockLabel(bool timed, std::int64_t initialMs, std::int64_t incrementMs);

} // namespace octi

#endif /* OCTIBOT_MATCH_SPEC_HXX */

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
