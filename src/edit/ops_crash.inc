    // --- record shapes the game breaks on (crash_rules.h) and enumerations -----------------------------------
    // Included inside Editor::Impl (ops.cpp).

    // The rules the change makes the record break that it did not break before: refused (the rule's code, linked_subrecord
    // or bad_value), unless force, which writes it with a warning. A record that broke a rule already is not blamed for it
    // again: only a rule that now holds more often than before counts. `addedAt`: the index of the subrecord an add-sub
    // put in (SIZE_MAX: not an add). A leader added alone, its followers to come, is a warning, not a refusal: only the
    // leader itself may leave its group unfinished (an add that splits a pair, or leaves another leader bare, is
    // refused), and the save refuses the record while the group stays unfinished (CrashProblems).
    // `leaveWide`: the list's length against its count (R-SHARED-002) is not judged here: the op puts the entry in its place afterwards (an
    // LVLO added at the end of a sorted list), and the record as it ends is judged by the checks after the op.
    bool CrashGuard(const std::string& rt, const std::vector<SubView>& before, const std::vector<SubView>& after, bool force,
                    const std::string& formText, size_t addedAt, bool leaveWide = false) {
        const std::vector<CrashIssue> now = CrashIssues(rt, after);
        if (now.empty()) return true;
        std::map<std::string, size_t> had, seen;
        for (const CrashIssue& i : CrashIssues(rt, before)) ++had[i.rule];
        for (const CrashIssue& i : now) {
            if (leaveWide && i.hard) continue;
            if (++seen[i.rule] <= had[i.rule]) continue;
            const std::string text = formText + ": " + i.what + " (" + i.rule + ")";
            if (addedAt != SIZE_MAX && i.incomplete && i.at == addedAt) {
                Warn(text + "; add the rest of the item next (saving is refused until it is whole)");
            } else if (force && !i.hard) {
                Warn(text + " (written: force" + (std::strcmp(i.code, "linked_subrecord") == 0 ? "; saving is still refused until the group is whole" : i.never ? "; saving is still refused" : "") + ")");
            } else {
                if (i.hard) return Fail(i.code, OverflowText(formText, i));
                const bool follower = std::strcmp(i.code, "linked_subrecord") == 0;
                return Fail(i.code, text + (follower ? "; a leader and its followers go and come together (remove-sub of the leader takes its followers along; add the leader before its follower), or force" : "; force writes it anyway"));
            }
        }
        return true;
    }

    // A value the game indexes with, whose range is narrower than the catalog's type (or has no enumeration): the values
    // the game accepts. The game resets some of these to a default (WEAP animation type, the sound level), others index
    // with them unchecked.
    struct GameValueRange {
        const char* rt;
        const char* sig;
        const char* leaf;
        int64_t lo, hi;
    };
    static const GameValueRange* GameRangeOf(const std::string& rt, const std::string& sig, const std::string& leaf) {
        static const GameValueRange kRanges[] = {
            {"MGEF", "DATA", "archetype", 0, 46},
            {"WEAP", "DNAM", "animation_type", 0, 9},
            {"WEAP", "VNAM", "detection_sound_level", 0, 4},
            {"PROJ", "VNAM", "", 0, 4},
        };
        for (const GameValueRange& r : kRanges)
            if (rt == r.rt && sig == r.sig && leaf == r.leaf) return &r;
        return nullptr;
    }

    // Enumerations whose catalog list is not complete: Bethesda's plugins hold values outside it (checked over all 80:
    // a scroll's cast type 3 in 108 of 110 scrolls, an AVIF CNAM that is text in 90 of 152). A number outside the list is
    // written with a warning there.
    static bool EnumIsOpen(const std::string& rt, const std::string& sig, const std::string& leaf) {
        static const char* const kOpen[] = {"SCRL.SPIT.cast_type", "AVIF.CNAM.skill_category"};
        const std::string key = rt + "." + sig + (leaf.empty() ? "" : "." + leaf);
        for (const char* k : kOpen)
            if (key == k) return true;
        return false;
    }

    // set / add-sub with a value: a number outside the values an enumeration lists (or outside the range the game takes
    // there) is refused as bad_value, naming the allowed values; force writes it with a warning. `input` is the value as
    // the leaf reads it (a label is already its number). Asking for the value the field holds is decided before this.
    bool CheckEnumValue(const LeafSpec& spec, const std::string& rt, const std::string& sig, const std::string& leaf, const Value& input,
                        const std::string& fieldText, bool force) {
        if (input.kind() == Value::Kind::Map || input.kind() == Value::Kind::List) return true;
        if (input.IsString() && input.AsString().rfind("raw:", 0) == 0) return true;
        int64_t n;
        if (!input.ToInt(&n)) return true;  // not a number: the encoder says why
        std::string allowed;
        bool ok = true;
        if (const GameValueRange* r = GameRangeOf(rt, sig, leaf)) {
            ok = n >= r->lo && n <= r->hi;
            allowed = std::to_string(r->lo) + " to " + std::to_string(r->hi);
        } else if (spec.kind == "enum" && !spec.options.empty()) {
            ok = false;
            for (const LeafOption& o : spec.options) {
                ok = ok || o.value == n;
                allowed += (allowed.empty() ? "" : ", ") + std::to_string(o.value) + " " + o.label;
            }
            for (const auto& a : spec.aliases) ok = ok || a.second == n;
        }
        if (ok) return true;
        const std::string why = fieldText + ": " + std::to_string(n) + " is not one of the values the field takes (" + allowed + ")";
        if (EnumIsOpen(rt, sig, leaf)) {
            Warn(why + "; written, since Bethesda's plugins hold other values here too");
            return true;
        }
        if (!force) return Fail("bad_value", why + "; force writes it anyway");
        Warn(why + " (written: force)");
        return true;
    }
