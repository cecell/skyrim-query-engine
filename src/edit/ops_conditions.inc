    // --- conditions (CTDA, CIS1 / CIS2) ----------------------------------------------
    // Included inside Editor::Impl (ops.cpp).

    struct ConditionParamRow {
        int func;
        const char* p1;
        const char* p2;
        bool text1, text2;
    };

    // The record types a function's FormID parameter names (empty: any record), and whether it is text (CIS1 / CIS2).
    static const ConditionParamRow* ConditionRow(uint16_t func) {
        static const ConditionParamRow kRows[] = {
#include "edit/ctda_param_types.inc"
        };
        for (const auto& r : kRows)
            if (r.func == func) return &r;
        return nullptr;
    }

    static std::vector<std::string> SplitTypes(const char* list) {
        std::vector<std::string> out;
        std::istringstream in(list ? list : "");
        for (std::string t; in >> t;) out.push_back(t);
        return out;
    }

    static const std::vector<std::string>& PlacedTypes() {
        static const std::vector<std::string> k = {"REFR", "ACHR", "PGRE", "PMIS", "PARW", "PBEA", "PFLA", "PCON", "PBAR", "PHZD"};
        return k;
    }

    // The record types a FormID value of a CTDA may name: param1 / param2 by the function, the run-on reference a
    // placed reference, a global comparison value a GLOB. Null: not known (the form is only checked to exist).
    static const std::vector<std::string>* ConditionLeafTypes(const uint8_t* c, size_t size, const std::string& leaf,
                                                              std::vector<std::string>* storage) {
        if (size < 32) return nullptr;
        if (leaf == "reference") return &PlacedTypes();
        if (leaf == "comp_value") {
            *storage = {"GLOB"};
            return storage;
        }
        if (leaf != "param1" && leaf != "param2") return nullptr;
        const ConditionParamRow* row = ConditionRow(static_cast<uint16_t>(c[8] | c[9] << 8));
        if (!row) return nullptr;
        *storage = SplitTypes(leaf == "param1" ? row->p1 : row->p2);
        return storage->empty() ? nullptr : storage;
    }

    // A FormID given for a condition: Owner.esm:XXXXXX, eight hex digits, a number, or "" for NULL. Checked: index,
    // light / low ID rules, and existence and type where known (a master's form without --data: written with a warning).
    bool ConditionForm(const Value& v, const std::vector<std::string>* allowed, const std::string& name, bool force, uint32_t* out) {
        std::string text = v.IsString() ? v.AsString() : JsonOf(v);
        if (v.IsString()) {
            if (v.AsString().empty()) {
                *out = 0;
            } else if (!ResolveForm(v.AsString(), out)) {
                return false;
            }
        } else {
            int64_t n;
            if (!v.ToInt(&n) || n < 0 || n > 0xFFFFFFFFLL) return Fail("bad_value", name + ": expected a FormID (Owner.esm:XXXXXX)");
            *out = static_cast<uint32_t>(n);
        }
        if (*out == 0) {
            Warn(name + ": NULL, the condition names no form here");
            return true;
        }
        if (*out >> 24 > SelfIndex()) {
            if (!force) return Fail("index_past_masters", text + ": its index is past the master list; give the owner's name, or force");
            Warn(text + ": index past the master list, written as given (force)");
            return true;
        }
        if (!CheckReference(*out)) return false;
        return CheckFormExists(*out, allowed, name, text);
    }

    static uint32_t U32At(const uint8_t* p, size_t at) { return U32(p + at); }

    // set CTDA[n].type_flags / CTDA[n].run_on: values later bytes depend on. A change of the Use Global bit changes what
    // the comparison value holds (a float or a GLOB): the new one comes with it ("comp_value" in the op), a zero one
    // stays zero, any other is refused (force does not pass it; comp_value 0 writes the zero). A run on away from Reference clears the reference; to it, it
    // needs "reference" in the op. To quest alias / package data / event data it needs the index as "param3"; away
    // from those, parameter 3 goes back to -1. Other type bits that change how the parameters read (0x02, 0x08) need
    // force, as before.
    bool SetConditionKey(const Value& op, const std::string& formText, const std::string& fieldText, const Path& path, const Node& node,
                         const std::string& rt, OwnedBody& b, size_t target, const std::string& key, const Value& val, bool force) {
        if (b.subs[target].size < 32) return Fail("not_decodable", fieldText + ": the condition is shorter than 32 bytes; use raw");
        Bytes c(b.subs[target].data, b.subs[target].data + b.subs[target].size);
        const Bytes before = c;
        int64_t n = 0;
        {
            // The input is read by its kind's one syntax, as every other value is (an enum takes its labels, an
            // integer takes text, true / false is for a bool only).
            auto trace = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
            const TraceLeaf* leaf = nullptr;
            for (const TraceLeaf& l : trace[target].leaves)
                if (l.path == key) leaf = &l;
            if (!leaf || !leaf->pattern) {
                // A condition that does not decode: the number as before (a whole number, not true / false).
                if (!val.ToInt(&n) || val.kind() == Value::Kind::Float || val.kind() == Value::Kind::Bool) return Fail("bad_value", fieldText + ": expected a number");
            } else {
                const LeafSpec spec = SpecFor(rt, b.subs, target, *leaf, path);
                Value input;
                std::string why;
                if (!ParseLeafInput(spec, val, b.subs[target].data + leaf->offset, leaf->size, &input, &why)) {
                    return Fail("bad_value", fieldText + ": " + why);
                }
                if (!input.ToInt(&n)) return Fail("bad_value", fieldText + ": expected a number");
            }
        }
        const std::string base = fieldText.substr(0, fieldText.rfind('.'));
        if (key == "type_flags") {
            if (n < 0 || n > 255) return Fail("bad_value", fieldText + ": a byte, 0 to 255");
            uint8_t old = c[0], now = static_cast<uint8_t>(n);
            if ((now >> 5) > 5) {
                if (!force) return Fail("bad_value", fieldText + ": operator " + std::to_string(now >> 5) + " is none of the six (0 to 5); force to write it");
                Warn(fieldText + ": operator " + std::to_string(now >> 5) + " is none of the six (force)");
            }
            if ((old ^ now) & 0x0A) {
                if (!force) return Fail("layout_dependency", fieldText + ": bits 0x02 / 0x08 change how the parameters read; use raw on the whole subrecord, or force");
                Warn(fieldText + ": bits 0x02 / 0x08 change how the parameters read (force)");
            }
            const Value* cv = op.Find("comp_value");
            if ((old ^ now) & 0x04) {
                bool global = (now & 0x04) != 0;
                uint32_t bits = 0;
                if (cv) {
                    if (global) {
                        std::vector<std::string> glob = {"GLOB"};
                        if (!ConditionForm(*cv, &glob, base + ".comp_value", force, &bits)) return false;
                    } else {
                        if (!IsNum(*cv)) return Fail("bad_value", base + ".comp_value: a number once Use Global is off");
                        float f = static_cast<float>(Num(*cv));
                        std::memcpy(&bits, &f, 4);
                    }
                } else if (U32At(c.data(), 4) != 0 || global) {
                    // A float can't become a global, nor a global a float, and a value is never zeroed on the side:
                    // force does not pass this. comp_value 0 (or "" for a global) in the op writes the zero knowingly.
                    return Fail("needs_value", fieldText + ": Use Global " + (global ? "on" : "off") +
                                                   " changes what the comparison value holds; give comp_value in the same op (" +
                                                   (global ? "a GLOB, or 0 / \"\" for none" : "a number, 0 for zero") +
                                                   "); force does not zero it");
                }
                PutU32(c.data() + 4, bits);
            } else if (cv) {
                return Fail("bad_op", "comp_value goes with a change of the Use Global bit only; set " + base + ".comp_value on its own");
            }
            c[0] = now;
        } else {  // run_on
            if (n < 0 || n > 0xFFFFFFFFLL) return Fail("bad_value", fieldText + ": out of range");
            uint32_t old = U32At(c.data(), 20), now = static_cast<uint32_t>(n);
            if (now > 7) {
                if (!force) return Fail("bad_value", fieldText + ": run on " + std::to_string(now) + " is none of the eight (0 to 7); force to write it");
                Warn(fieldText + ": run on " + std::to_string(now) + " is none of the eight (force)");
            }
            // Run on Reference (2) names the reference at offset 24. Quest alias (5), package data (6) and event data
            // (7) name their alias ID / data input / event member in parameter 3 (offset 28), with the reference 0:
            // every such condition of the 80 Bethesda plugins has it that way (QUST 283 + 279, PACK 93 + 246, INFO,
            // SCEN, SMBN, SMQN). Any other run on has no reference and parameter 3 back at -1.
            const Value* rv = op.Find("reference");
            const Value* pv = op.Find("param3");
            auto indexed = [](uint32_t r) { return r == 5 || r == 6 || r == 7; };
            uint32_t ref = U32At(c.data(), 24), p3 = U32At(c.data(), 28);
            if (now != old) {
                if (now == 2) {
                    if (pv) return Fail("bad_op", fieldText + ": run on Reference takes \"reference\", not param3");
                    if (!rv) return Fail("needs_value", fieldText + ": run on Reference needs the reference in the same op (\"reference\")");
                    if (!ConditionForm(*rv, &PlacedTypes(), base + ".reference", force, &ref)) return false;
                } else if (indexed(now)) {
                    if (rv) {
                        return Fail("bad_op", fieldText + ": run on " + std::to_string(now) +
                                                  " holds its index in parameter 3: give it as \"param3\" (the reference stays 0)");
                    }
                    int64_t idx;
                    if (!pv || !pv->ToInt(&idx) || pv->kind() == Value::Kind::Float || idx < INT32_MIN || idx > 0xFFFFFFFFLL) {
                        return Fail("needs_value", fieldText + ": run on " + std::to_string(now) +
                                                       " needs its index (alias ID, package data input or event member) as \"param3\" in the same op");
                    }
                    if (ref) {
                        Warn(base + ".reference: cleared (it belonged to run on " + std::to_string(old) + ")");
                        Rippled(formText, base + ".reference", "cleared: it belonged to run on " + std::to_string(old));
                    }
                    ref = 0;
                    p3 = static_cast<uint32_t>(idx);
                } else if (now <= 7) {
                    if (rv || pv) return Fail("bad_op", fieldText + ": run on " + std::to_string(now) + " has no reference and no index");
                    if (ref) {
                        Warn(base + ".reference: cleared (it belonged to run on " + std::to_string(old) + ")");
                        Rippled(formText, base + ".reference", "cleared: it belonged to run on " + std::to_string(old));
                    }
                    ref = 0;
                }
                if (indexed(old) && !indexed(now)) {
                    if (p3 != 0xFFFFFFFF) {
                        Warn(base + ".param3: back to -1 (it held index " + std::to_string(static_cast<int32_t>(p3)) + " of run on " + std::to_string(old) + ")");
                        Rippled(formText, base + ".param3", "back to -1: it held the index of run on " + std::to_string(old));
                    }
                    p3 = 0xFFFFFFFF;
                }
            } else if (rv || pv) {
                return Fail("bad_op", std::string(rv ? "reference" : "param3") + " goes with a change of run on; set " + base + (rv ? ".reference" : ".param3") + " on its own");
            }
            PutU32(c.data() + 20, now);
            PutU32(c.data() + 24, ref);
            PutU32(c.data() + 28, p3);
        }
        if (c == before) {
            Changed(formText, "unchanged", fieldText, JsonOf(val), JsonOf(val));
            return true;
        }
        std::vector<SubView> oldSubs = b.subs;
        b.Replace(target, c);
        auto beforeTrace = TraceSubs(rt, node.formVersion(), e.localized_, oldSubs, cat);
        auto afterTrace = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
        if (!afterTrace[target].decoded) return Fail("readback", fieldText + ": the condition no longer decodes");
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (i != target && beforeTrace[i].json != afterTrace[i].json) {
                if (!force) return Fail("layout_dependency", SigText(b.subs[i].sig) + " would decode differently; force to accept");
                Warn(SigText(b.subs[i].sig) + " now decodes differently");
            }
        }
        PutRecord(path, WithBody(node, b));
        Changed(formText, "set", fieldText, JsonText(HexOf(before.data(), before.size())), JsonText(HexOf(c.data(), c.size())));
        return true;
    }

    // Text for VMAD names and strings: UTF-8 in, Windows-1252 out; refused when a character has no code there.
    bool ToCp1252(const std::string& utf8, const std::string& what, std::string* out) {
        if (std::all_of(utf8.begin(), utf8.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; })) {
            *out = utf8;
            return true;
        }
        int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (wn <= 0) return Fail("bad_value", what + ": not UTF-8 text");
        std::wstring w(static_cast<size_t>(wn), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), wn);
        BOOL usedDefault = FALSE;
        int n = WideCharToMultiByte(1252, WC_NO_BEST_FIT_CHARS, w.data(), wn, nullptr, 0, nullptr, &usedDefault);
        if (n <= 0 || usedDefault) return Fail("bad_value", what + ": a character has no Windows-1252 code (the game reads this text as Windows-1252)");
        out->assign(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(1252, WC_NO_BEST_FIT_CHARS, w.data(), wn, out->data(), n, nullptr, &usedDefault);
        return true;
    }

    // Text for CIS1 / CIS2: UTF-8, as it is (what the editor writes); refused when it is not UTF-8 or holds a NUL.
    bool ToCondText(const std::string& utf8, const std::string& what, std::string* out) {
        if (utf8.find('\0') != std::string::npos) return Fail("bad_value", what + ": a NUL character would end the text there");
        if (!IsValidUtf8(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size())) return Fail("bad_value", what + ": not UTF-8 text");
        *out = utf8;
        return true;
    }

    // Every check of a whole condition: the operator, run on, and each FormID it holds (typed by function, run on and
    // the Use Global bit).
    bool CheckCondition(const std::string& rt, const Node& node, const Bytes& c, bool force, const std::string& name) {
        if ((c[0] >> 5) > 5) {
            if (!force) return Fail("bad_value", name + ": operator " + std::to_string(c[0] >> 5) + " is none of the six; force");
            Warn(name + ": operator none of the six (force)");
        }
        uint32_t runOn = U32At(c.data(), 20);
        if (runOn > 7) {
            if (!force) return Fail("bad_value", name + ": run on " + std::to_string(runOn) + " is none of the eight; force");
            Warn(name + ": run on none of the eight (force)");
        }
        OwnedBody one;
        one.Insert(0, MakeSig("CTDA"), c);
        auto tr = TraceSubs(rt, node.formVersion(), e.localized_, one.subs, cat);
        if (!tr[0].decoded) return Fail("bad_value", name + ": the catalog does not read these bytes as a condition");
        for (const TraceLeaf& l : tr[0].leaves) {
            if (!l.pattern || !LeafIsFormId(*l.pattern)) continue;
            uint32_t v = U32At(c.data(), l.offset);
            std::vector<std::string> storage;
            const std::vector<std::string>* allowed = ConditionLeafTypes(c.data(), c.size(), l.path, &storage);
            uint32_t got;
            if (!ConditionForm(Value::Int(v), allowed, name + "." + l.path, force, &got)) return false;
        }
        if (runOn != 2 && runOn <= 7 && U32At(c.data(), 24)) {
            if (!force) return Fail("bad_value", name + ": a reference with run on " + std::to_string(runOn) + " (only Reference, 2, holds one); force");
            Warn(name + ": a reference with run on " + std::to_string(runOn) + " (force)");
        }
        return true;
    }

    // The 32 bytes of a condition from {"type_flags","comp_value","func_idx","param1","param2","run_on","reference",
    // "param3"}. FormIDs as Owner.esm:XXXXXX; comp_value a number, or a GLOB with the Use Global bit.
    bool ConditionBytes(const Value& v, Bytes* out) {
        static const std::set<std::string> kKeys = {"type_flags", "comp_value", "func_idx", "param1", "param2", "run_on", "reference", "param3"};
        for (const auto& m : v.Members())
            if (!kKeys.count(m.first)) return Fail("bad_op", "condition: no value named " + m.first);
        for (const char* k : {"type_flags", "func_idx", "comp_value"})
            if (!v.Find(k)) return Fail("bad_op", std::string("condition: give ") + k);
        Bytes c(32, 0);
        int64_t n;
        if (!v.Find("type_flags")->ToInt(&n) || n < 0 || n > 255) return Fail("bad_value", "condition.type_flags: a byte");
        c[0] = static_cast<uint8_t>(n);
        if (!v.Find("func_idx")->ToInt(&n) || n < 0 || n > 0xFFFF) return Fail("bad_value", "condition.func_idx: 0 to 65535");
        c[8] = static_cast<uint8_t>(n);
        c[9] = static_cast<uint8_t>(n >> 8);
        auto put = [&](const char* key, size_t at, bool formFirst) -> bool {
            const Value* x = v.Find(key);
            if (!x) return true;
            if (x->IsString() && formFirst) {
                uint32_t id;
                if (x->AsString().empty()) {
                    id = 0;
                } else if (!ResolveForm(x->AsString(), &id)) {
                    return false;
                }
                PutU32(c.data() + at, id);
                return true;
            }
            if (x->kind() == Value::Kind::Float) return Fail("bad_value", std::string("condition.") + key + ": a whole number");
            if (!x->ToInt(&n) || n < INT32_MIN || n > 0xFFFFFFFFLL) return Fail("bad_value", std::string("condition.") + key + ": out of range");
            PutU32(c.data() + at, static_cast<uint32_t>(n));
            return true;
        };
        const Value& cv = *v.Find("comp_value");
        if (c[0] & 0x04) {
            if (!put("comp_value", 4, true)) return false;
        } else {
            if (!IsNum(cv)) return Fail("bad_value", "condition.comp_value: a number (or a GLOB with the Use Global bit, 0x04)");
            float f = static_cast<float>(Num(cv));
            uint32_t bits;
            std::memcpy(&bits, &f, 4);
            PutU32(c.data() + 4, bits);
        }
        PutU32(c.data() + 28, 0xFFFFFFFF);  // parameter 3: -1, as the Creation Kit writes a new condition
        if (!put("param1", 12, true) || !put("param2", 16, true) || !put("run_on", 20, false) || !put("reference", 24, true) ||
            !put("param3", 28, false)) {
            return false;
        }
        // Quest alias / package data / event data: the index is parameter 3, the reference 0 (as in every Bethesda
        // condition with those run-on values).
        uint32_t runOn = U32(c.data() + 20);
        if (runOn >= 5 && runOn <= 7) {
            if (v.Find("reference")) return Fail("bad_op", "condition: run on " + std::to_string(runOn) + " holds its index in param3, not reference");
            if (!v.Find("param3")) return Fail("needs_value", "condition: run on " + std::to_string(runOn) + " needs its index (alias ID, package data input or event member) as param3");
        }
        *out = std::move(c);
        return true;
    }

    // A run of conditions: [first, end) of subrecords that are CTDA, CIS1 or CIS2, and its CTDA positions.
    struct ConditionRun {
        size_t first = 0, end = 0;
        std::vector<size_t> items;
    };
    static ConditionRun RunAround(const std::vector<SubView>& subs, size_t first) {
        ConditionRun r;
        r.first = first;
        size_t j = first;
        while (j < subs.size() && IsConditionSig(subs[j].sig)) {
            if (SigIs(subs[j].sig, "CTDA")) r.items.push_back(j);
            ++j;
        }
        r.end = j;
        return r;
    }

    // The list of conditions an op names: "list": {"after":SIG[,"occurrence":n]} (the conditions right after the n-th
    // SIG), {"before":SIG[,"occurrence":n]} (right before it), {"condition":n} (the list holding the n-th CTDA). No list:
    // the record's only list, or where the Creation Kit's order puts the first condition of a record without one.
    bool ConditionListOf(const std::string& rt, const OwnedBody& b, const Value& op, ConditionRun* run, std::string* where) {
        const Value* list = op.Find("list");
        if (list && list->kind() == Value::Kind::Map) {
            int64_t occ = 0;
            if (const Value* o = list->Find("occurrence"); o && (!o->ToInt(&occ) || occ < 0)) return Fail("bad_op", "list.occurrence: 0 or more");
            Sig anchor;
            if (const Value* c = list->Find("condition")) {
                int64_t n;
                if (!c->ToInt(&n) || n < 0) return Fail("bad_op", "list.condition: 0 or more");
                size_t seen = 0;
                for (size_t i = 0; i < b.subs.size(); ++i) {
                    if (!SigIs(b.subs[i].sig, "CTDA") || seen++ != static_cast<size_t>(n)) continue;
                    size_t first = i;
                    while (first > 0 && IsConditionSig(b.subs[first - 1].sig)) --first;
                    *run = RunAround(b.subs, first);
                    *where = "the list of CTDA[" + std::to_string(n) + "]";
                    return true;
                }
                return Fail("not_found", "no CTDA[" + std::to_string(n) + "]");
            }
            bool after = SigFrom(list->Find("after"), &anchor);
            if (!after && !SigFrom(list->Find("before"), &anchor)) return Fail("bad_op", "list: give after, before or condition");
            size_t seen = 0;
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (b.subs[i].sig != anchor || seen++ != static_cast<size_t>(occ)) continue;
                if (after) {
                    // X's own followers that come before its conditions (SPEL EFID: EFIT) stay with X: the list
                    // starts after them, never between X and them. Past an objective target (QSTA) the conditions
                    // are the target's: refused, name the QSTA.
                    size_t j = i + 1;
                    const int ctdaRank = MemberRank(rt, anchor, MakeSig("CTDA"));
                    while (j < b.subs.size() && !IsConditionSig(b.subs[j].sig) && ctdaRank >= 0) {
                        int r = MemberRank(rt, anchor, b.subs[j].sig);
                        if (r < 0 || r > ctdaRank) break;
                        if (SigIs(b.subs[j].sig, "QSTA")) {
                            return Fail("ambiguous_position", "the conditions after " + SigText(anchor) + "[" + std::to_string(occ) +
                                                                  "] are its targets' (QSTA): give list {\"after\":\"QSTA\"} with its occurrence");
                        }
                        ++j;
                    }
                    *run = RunAround(b.subs, j);
                } else {
                    size_t first = i;
                    while (first > 0 && IsConditionSig(b.subs[first - 1].sig)) --first;
                    *run = RunAround(b.subs, first);
                }
                *where = std::string("the conditions ") + (after ? "after " : "before ") + SigText(anchor) + "[" + std::to_string(occ) + "]";
                return true;
            }
            return Fail("not_found", "no " + SigText(anchor) + "[" + std::to_string(occ) + "] in this " + rt);
        }
        if (list) return Fail("bad_op", "list: an object");
        std::vector<ConditionRun> runs;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!IsConditionSig(b.subs[i].sig)) continue;
            runs.push_back(RunAround(b.subs, i));
            i = runs.back().end - 1;
        }
        if (runs.size() == 1) {
            *run = runs[0];
            *where = "the record's conditions";
            return true;
        }
        if (runs.size() > 1) {
            return Fail("ambiguous_position", rt + " has " + std::to_string(runs.size()) +
                                                  " lists of conditions: give list ({\"after\":SIG}, {\"before\":SIG} or {\"condition\":n})");
        }
        size_t at = 0;
        std::string why;
        if (!SlotByOrder(rt, b, MakeSig("CTDA"), &at, &why)) {
            return Fail(why.rfind("ambiguous", 0) == 0 ? "ambiguous_position" : "no_order",
                        why.substr(why.find(':') + 2) + " (add-condition: give list)");
        }
        run->first = run->end = at;
        *where = "the record's conditions (none yet)";
        return true;
    }

    bool OpAddCondition(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        bool force = BoolOr(op, "force", false);
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        if (!cat.Find(rt, "CTDA")) return Fail("bad_op", rt + " has no conditions");
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        Bytes c;
        if (const Value* raw = op.Find("raw")) {
            Value tmp = Value::Map();
            tmp.Set("raw", *raw);
            if (!SubBytesFrom(rt, MakeSig("CTDA"), tmp, &c)) return false;
            if (c.size() != 32) return Fail("bad_value", "raw: a condition is 32 bytes");
        } else if (const Value* v = op.Find("condition"); v && v->kind() == Value::Kind::Map) {
            if (!ConditionBytes(*v, &c)) return false;
        } else {
            return Fail("bad_op", "add-condition needs condition (named values) or raw (32 bytes)");
        }
        if (!CheckCondition(rt, node, c, force, "condition")) return false;
        uint16_t func = static_cast<uint16_t>(c[8] | c[9] << 8);
        const ConditionParamRow* row = ConditionRow(func);
        std::vector<std::pair<Sig, Bytes>> parts = {{MakeSig("CTDA"), c}};
        for (int k = 0; k < 2; ++k) {
            const char* key = k ? "cis2" : "cis1";
            const Value* t = op.Find(key);
            bool text = row && (k ? row->text2 : row->text1);
            if (!t) {
                if (text) Warn(std::string("condition: function ") + std::to_string(func) + " takes parameter " + std::to_string(k + 1) + " as text, and no " + key + " was given");
                continue;
            }
            if (!t->IsString()) return Fail("bad_value", std::string(key) + ": text");
            if (!text) {
                if (!force) return Fail("bad_op", std::string(key) + ": function " + std::to_string(func) + " takes no text as parameter " + std::to_string(k + 1) + "; force");
                Warn(std::string(key) + ": function " + std::to_string(func) + " takes no text there (force)");
            }
            std::string s;
            if (!ToCondText(t->AsString(), key, &s)) return false;
            Bytes z(s.begin(), s.end());
            z.push_back(0);
            parts.push_back({MakeSig(k ? "CIS2" : "CIS1"), z});
        }
        ConditionRun run;
        std::string where;
        if (!ConditionListOf(rt, b, op, &run, &where)) return false;
        size_t count = run.items.size(), index = count;
        if (const Value* ix = op.Find("index")) {
            int64_t i;
            if (!ix->ToInt(&i) || i < 0 || static_cast<size_t>(i) > count) {
                return Fail("not_found", "index: " + where + " hold " + std::to_string(count) + " (0 to " + std::to_string(count) + ")");
            }
            index = static_cast<size_t>(i);
        }
        size_t at = index < count ? run.items[index] : run.end;
        std::vector<SubView> oldSubs = b.subs;
        for (size_t k = 0; k < parts.size(); ++k) b.Insert(at + k, parts[k].first, parts[k].second);
        if (!CheckNeighbours(rt, node, oldSubs, b, force)) return false;
        SyncConditionCounts(rt, b);
        PutRecord(path, WithBody(node, b));
        Changed(formText, "add-condition", where + " [" + std::to_string(index) + "]", "", JsonText(HexOf(c.data(), c.size())));
        return true;
    }

    // move-condition: a condition (CTDA[n] with its CIS1 / CIS2) to another place in its own list: "to" an index, or
    // "up" / "down".
    bool OpMoveCondition(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        int64_t n;
        const Value* cv = op.Find("condition");
        if (!cv || !cv->ToInt(&n) || n < 0) return Fail("bad_op", "move-condition needs condition (the n of CTDA[n])");
        Value listOp = Value::Map();
        Value list = Value::Map();
        list.Set("condition", Value::Int(n));
        listOp.Set("list", list);
        ConditionRun run;
        std::string where;
        if (!ConditionListOf(rt, b, listOp, &run, &where)) return false;
        size_t me = SIZE_MAX, seen = 0;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (SigIs(b.subs[i].sig, "CTDA") && seen++ == static_cast<size_t>(n)) me = i;
        size_t from = static_cast<size_t>(std::find(run.items.begin(), run.items.end(), me) - run.items.begin());
        size_t count = run.items.size(), to;
        const Value* tv = op.Find("to");
        int64_t t;
        if (tv && tv->IsString() && (tv->AsString() == "up" || tv->AsString() == "down")) {
            bool up = tv->AsString() == "up";
            if (up ? from == 0 : from + 1 >= count) return Fail("not_found", "CTDA[" + std::to_string(n) + "] is already " + (up ? "first" : "last") + " in " + where);
            to = up ? from - 1 : from + 1;
        } else if (tv && tv->ToInt(&t) && t >= 0 && static_cast<size_t>(t) < count) {
            to = static_cast<size_t>(t);
        } else {
            return Fail("bad_op", "to: \"up\", \"down\" or an index 0 to " + std::to_string(count - 1) + " in " + where);
        }
        if (to == from) {
            Changed(formText, "unchanged", "CTDA[" + std::to_string(n) + "]");
            return true;
        }
        // Items as runs of subrecords, then reordered.
        std::vector<std::vector<SubView>> items;
        for (size_t k = 0; k < count; ++k) {
            size_t end = k + 1 < count ? run.items[k + 1] : run.end;
            items.emplace_back(b.subs.begin() + static_cast<std::ptrdiff_t>(run.items[k]), b.subs.begin() + static_cast<std::ptrdiff_t>(end));
        }
        if (run.items.empty() || run.items[0] != run.first) return Fail("bad_op", where + " starts with a CIS1 / CIS2 without its CTDA");
        // The OR flag (0x01) joins a condition to the next one: a move next to or away from one changes the logic
        // (as the Creation Kit's up / down buttons do). Said, not prevented.
        auto orAt = [&](size_t k) { return k < items.size() && items[k][0].size >= 1 && (items[k][0].data[0] & 0x01) != 0; };
        bool orNear = orAt(from) || (from > 0 && orAt(from - 1));
        auto moved = items[from];
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(from));
        items.insert(items.begin() + static_cast<std::ptrdiff_t>(to), moved);
        orNear = orNear || orAt(to) || (to > 0 && orAt(to - 1));
        if (orNear) Warn("CTDA[" + std::to_string(n) + "]: an OR flag is at the moved condition or its old or new neighbour: which conditions are ORed together changes");
        std::vector<SubView> subs(b.subs.begin(), b.subs.begin() + static_cast<std::ptrdiff_t>(run.first));
        for (const auto& it : items) subs.insert(subs.end(), it.begin(), it.end());
        subs.insert(subs.end(), b.subs.begin() + static_cast<std::ptrdiff_t>(run.end), b.subs.end());
        b.subs = std::move(subs);
        PutRecord(path, WithBody(node, b));
        Changed(formText, "move-condition", where, std::to_string(from), std::to_string(to));
        return true;
    }
