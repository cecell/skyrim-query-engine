#include "check_tiers.h"

namespace skqe {
namespace checks {

bool ParseTierFilter(const std::string& text, TierSet* out, std::string* error) {
    auto bad = [&](const std::string& why) {
        if (error) *error = "--tier " + text + ": " + why + " (give tiers 1-4: 3, 1,2,4 or 2-4)";
        return false;
    };
    auto tier = [](char c) { return c >= '0' + kLowestTier && c <= '0' + kHighestTier ? c - '0' : 0; };
    TierSet set = 0;
    size_t at = 0;
    for (;;) {
        const size_t comma = text.find(',', at);
        const std::string part = text.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (part.size() == 1 && tier(part[0])) {
            set |= TierBit(tier(part[0]));
        } else if (part.size() == 3 && part[1] == '-' && tier(part[0]) && tier(part[2])) {
            if (tier(part[0]) > tier(part[2])) return bad("the range " + part + " is backwards");
            for (int t = tier(part[0]); t <= tier(part[2]); ++t) set |= TierBit(t);
        } else {
            return bad(part.empty() ? std::string("an empty part") : "'" + part + "' is not a tier or a range");
        }
        if (comma == std::string::npos) break;
        at = comma + 1;
    }
    *out = set;
    return true;
}

const char* TierName(int tier) {
    switch (tier) {
        case 1: return "benign";
        case 2: return "warning";
        case 3: return "serious";
        case 4: return "critical";
    }
    return "?";
}

std::string TierSetText(TierSet set) {
    std::string out;
    for (int t = kLowestTier; t <= kHighestTier; ++t) {
        if (!HasTier(set, t)) continue;
        int last = t;
        while (last < kHighestTier && HasTier(set, last + 1)) ++last;
        if (!out.empty()) out += ',';
        out += std::to_string(t);
        if (last > t) out += (last == t + 1 ? "," : "-") + std::to_string(last);
        t = last;
    }
    return out;
}

}  // namespace checks
}  // namespace skqe
