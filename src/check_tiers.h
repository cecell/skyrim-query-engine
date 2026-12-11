// The four tiers a check reports on, and the --tier filter. Used by skqe-w check-assets (and meant for check).
#pragma once

#include <string>

namespace skqe {
namespace checks {

// 1 benign: worth knowing, nothing is lost. 2 warning: wrong or odd data the game copes with. 3 serious: not a proven
// crash, but not good. 4 critical: might crash, will crash, or corrupts the game or the save.
constexpr int kLowestTier = 1, kHighestTier = 4;

// A set of tiers: bit n is tier n.
using TierSet = unsigned;
constexpr TierSet TierBit(int tier) { return 1u << tier; }
constexpr TierSet kDefaultTiers = TierBit(2) | TierBit(3) | TierBit(4);
inline bool HasTier(TierSet set, int tier) { return (set & TierBit(tier)) != 0; }

// "3" (one), "1,2,4" (a list), "2-4" (a range), mixed ("1,3-4"). False with *error on anything else: an empty part, a
// tier outside 1-4, a range written backwards. *out is unchanged then.
bool ParseTierFilter(const std::string& text, TierSet* out, std::string* error);

// "benign", "warning", "serious", "critical"; "?" for another number.
const char* TierName(int tier);
// The set written the way --tier takes it: "3", "2,3", "2-4", "1,3,4".
std::string TierSetText(TierSet set);

}  // namespace checks
}  // namespace skqe
