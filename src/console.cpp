// See console.h.
#include "console.h"

#include "platform/platform.h"
// The terminal: the Windows console API (colour, width, key-by-key input) or a POSIX terminal (isatty, TIOCGWINSZ,
// line input). This file is the one place outside src/platform with system calls: they are the terminal UI itself.
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <iterator>

namespace skqe::console {

Style& style() {
    static Style s;
    return s;
}

namespace {
const char* C(const char* code) { return style().color ? code : ""; }
int ConsoleWidth() {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) return info.srWindow.Right - info.srWindow.Left + 1;
#else
    winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col;
#endif
    return style().width;
}
}  // namespace

const char* Reset() { return C("\x1b[0m"); }
const char* Bold() { return C("\x1b[1m"); }
const char* Dim() { return C("\x1b[2m"); }
const char* Accent() { return C("\x1b[38;5;173m"); }
const char* Blue() { return C("\x1b[38;5;110m"); }
const char* Green() { return C("\x1b[38;5;108m"); }
const char* Red() { return C("\x1b[38;5;167m"); }
const char* Grey() { return C("\x1b[38;5;245m"); }

void Out(const std::string& s) { fwrite(s.data(), 1, s.size(), stdout); }

void Setup() {
    Style& g = style();
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);
        if (SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) g.color = true;
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(h, &info)) g.width = std::max(60, info.srWindow.Right - info.srWindow.Left + 1);
    } else {
        platform::SetBinaryStdout();
        g.width = 200;
    }
#else
    const char* term = getenv("TERM");
    if (isatty(STDOUT_FILENO) && term && std::string(term) != "dumb") {
        g.color = true;
        winsize ws{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) g.width = std::max(60, static_cast<int>(ws.ws_col));
    } else {
        g.width = 200;
    }
#endif
}

std::string U8(const std::wstring& w) {
    return platform::ToUtf8(w);
}
std::wstring W(const std::string& s) {
    return platform::FromUtf8(s);
}

size_t Cols(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}
std::string Fit(const std::string& s, size_t w) {
    if (Cols(s) <= w) return s;
    std::string out;
    size_t n = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) != 0x80) {
            if (n + 1 >= w) break;
            ++n;
        }
        out += s[i];
    }
    return out + (style().unicode ? "\xE2\x80\xA6" : "~");
}
std::string Pad(const std::string& s, size_t w, bool right) {
    std::string f = Fit(s, w);
    std::string sp(w - std::min(w, Cols(f)), ' ');
    return right ? sp + f : f + sp;
}
std::string Rep(const char* unit, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; ++i) s += unit;
    return s;
}
std::string Grouped(int64_t n) {
    std::string d = std::to_string(n < 0 ? -n : n), out;
    for (size_t i = 0; i < d.size(); ++i) {
        if (i && (d.size() - i) % 3 == 0) out += ',';
        out += d[i];
    }
    return (n < 0 ? "-" : "") + out;
}

Box Lines() {
    if (style().unicode)
        return {"\xE2\x95\xAD", "\xE2\x95\xAE", "\xE2\x95\xB0", "\xE2\x95\xAF", "\xE2\x94\x80", "\xE2\x94\x82",
                "\xE2\x94\xAC", "\xE2\x94\xB4", "\xE2\x94\x9C", "\xE2\x94\xA4", "\xE2\x94\xBC"};
    return {"+", "+", "+", "+", "-", "|", "+", "+", "+", "+", "+"};
}

void PrintGrid(const Grid& t, int indent) {
    const size_t nc = t.columns.size();
    if (!nc) return;
    std::vector<std::vector<std::string>> cells;
    for (const auto& r : t.rows) {
        std::vector<std::string> row;
        for (size_t c = 0; c < nc; ++c) row.push_back(c < r.size() ? r[c] : "");
        cells.push_back(row);
    }
    std::vector<size_t> w(nc);
    for (size_t c = 0; c < nc; ++c) {
        w[c] = Cols(t.columns[c]);
        for (const auto& r : cells) w[c] = std::max(w[c], Cols(r[c]));
        w[c] = std::max<size_t>(w[c], 1);
    }
    // shrink the widest columns until it fits
    size_t avail = static_cast<size_t>(std::max(40, style().width - indent - 1));
    auto total = [&] {
        size_t s = 1;
        for (auto x : w) s += x + 3;
        return s;
    };
    while (total() > avail) {
        size_t big = 0;
        for (size_t c = 1; c < nc; ++c)
            if (w[c] > w[big]) big = c;
        if (w[big] <= 8) break;
        --w[big];
    }
    Box b = Lines();
    std::string pad(indent, ' ');
    auto rule = [&](const char* l, const char* m, const char* r) {
        std::string s = pad + Grey() + l;
        for (size_t c = 0; c < nc; ++c) s += Rep(b.h, w[c] + 2) + (c + 1 < nc ? m : r);
        return s + Reset() + "\n";
    };
    std::string out = rule(b.tl, b.tj, b.tr);
    out += pad + Grey() + b.v + Reset();
    for (size_t c = 0; c < nc; ++c) out += std::string(" ") + Bold() + Pad(t.columns[c], w[c], false) + Reset() + " " + Grey() + b.v + Reset();
    out += "\n" + rule(b.lj, b.x, b.rj);
    for (const auto& r : cells) {
        out += pad + Grey() + b.v + Reset();
        for (size_t c = 0; c < nc; ++c) {
            bool right = c < t.right.size() && t.right[c];
            out += " " + Pad(r[c], w[c], right) + " " + Grey() + b.v + Reset();
        }
        out += "\n";
    }
    out += rule(b.bl, b.bj, b.br);
    Out(out);
}

void PrintPane(const std::vector<std::pair<std::string, std::string>>& rows, const std::string& title) {
    size_t kw = 0;
    for (const auto& r : rows) kw = std::max(kw, Cols(r.first));
    kw = std::min<size_t>(kw, 32);
    size_t vw = static_cast<size_t>(std::max(20, style().width - static_cast<int>(kw) - 9));
    Box b = Lines();
    std::string out = "  " + std::string(Grey()) + b.tl + Rep(b.h, 1) + Reset() + " " + Bold() + title + Reset() + " " + Grey() +
                      Rep(b.h, std::max<size_t>(1, kw + vw + 3 - std::min(kw + vw + 3, Cols(title) + 3))) + b.tr + Reset() + "\n";
    for (const auto& r : rows) {
        const std::string& v = r.second;
        std::vector<std::string> lines;
        size_t s = 0;
        while (true) {
            size_t e = v.find('\n', s);
            lines.push_back(v.substr(s, e == std::string::npos ? std::string::npos : e - s));
            if (e == std::string::npos) break;
            s = e + 1;
        }
        for (size_t i = 0; i < lines.size(); ++i)
            out += "  " + std::string(Grey()) + b.v + Reset() + " " +
                   (i ? std::string(kw, ' ') : std::string(Blue()) + Pad(r.first, kw, false) + Reset()) + "  " + Pad(lines[i], vw, false) +
                   " " + Grey() + b.v + Reset() + "\n";
    }
    out += "  " + std::string(Grey()) + b.bl + Rep(b.h, kw + vw + 4) + b.br + Reset() + "\n";
    Out(out);
}

std::string ReadLine(bool* eof) {
#ifdef _WIN32
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (!GetConsoleMode(in, &mode)) {
#else
    {
#endif
        std::string line;
        int c;
        while ((c = getchar()) != EOF && c != '\n') line += static_cast<char>(c);
        *eof = c == EOF && line.empty();
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
    }
#ifdef _WIN32
    std::wstring buf(4096, L'\0');
    DWORD n = 0;
    if (!ReadConsoleW(in, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) || n == 0) {
        *eof = true;
        return "";
    }
    buf.resize(n);
    while (!buf.empty() && (buf.back() == L'\n' || buf.back() == L'\r')) buf.pop_back();
    if (buf.size() == 1 && buf[0] == 26) *eof = true;  // Ctrl+Z
    return U8(buf);
#endif
}

// ---------------------------------------------------------------- InputBox

#ifdef _WIN32
std::string InputBox::Read(bool* eof) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD oldMode = 0;
    if (!style().color || !GetConsoleMode(in, &oldMode)) {
        Out("> ");
        fflush(stdout);
        return ReadLine(eof);
    }
    SetConsoleMode(in, (oldMode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)) | ENABLE_WINDOW_INPUT);
    buf_.clear();
    draft_.clear();
    cur_ = 0;
    hi_ = hist_->size();
    drawnRows_ = 0;
    cursorRow_ = 0;
    Render();
    INPUT_RECORD recs[256];
    bool done = false;
    while (!done) {
        DWORD n = 0;
        if (!ReadConsoleInputW(in, recs, 256, &n) || n == 0) {
            *eof = true;
            break;
        }
        for (DWORD i = 0; i < n && !done; ++i) {
            const INPUT_RECORD& r = recs[i];
            if (r.EventType == WINDOW_BUFFER_SIZE_EVENT) continue;  // Render reads the width
            if (r.EventType != KEY_EVENT || !r.Event.KeyEvent.bKeyDown) continue;
            const KEY_EVENT_RECORD& k = r.Event.KeyEvent;
            const bool ctrl = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
            const wchar_t ch = k.uChar.UnicodeChar;
            for (WORD rep = 0; rep < std::max<WORD>(1, k.wRepeatCount) && !done; ++rep) {
                switch (k.wVirtualKeyCode) {
                    case VK_RETURN: {
                        // more keys already waiting: a pasted line break, not Enter
                        DWORD pending = 0;
                        GetNumberOfConsoleInputEvents(in, &pending);
                        if (i + 1 < n || pending > 0) Insert(L' ');
                        else done = true;
                        break;
                    }
                    case VK_BACK:
                        if (cur_ > 0) {
                            size_t from = ctrl ? WordLeft(cur_) : cur_ - 1;
                            buf_.erase(from, cur_ - from);
                            cur_ = from;
                        }
                        break;
                    case VK_DELETE:
                        if (cur_ < buf_.size()) buf_.erase(cur_, ctrl ? WordRight(cur_) - cur_ : 1);
                        break;
                    case VK_LEFT: cur_ = ctrl ? WordLeft(cur_) : (cur_ ? cur_ - 1 : 0); break;
                    case VK_RIGHT: cur_ = ctrl ? WordRight(cur_) : std::min(buf_.size(), cur_ + 1); break;
                    case VK_HOME: cur_ = 0; break;
                    case VK_END: cur_ = buf_.size(); break;
                    case VK_UP: Up(); break;
                    case VK_DOWN: Down(); break;
                    case VK_ESCAPE:
                        buf_.clear();
                        cur_ = 0;
                        hi_ = hist_->size();
                        break;
                    default:
                        if (ch == 3) {  // Ctrl+C
                            if (buf_.empty()) *eof = done = true;
                            buf_.clear();
                            cur_ = 0;
                        } else if ((ch == 4 || ch == 26) && buf_.empty()) {  // Ctrl+D / Ctrl+Z
                            *eof = done = true;
                        } else if (ch == 1) {
                            cur_ = 0;  // Ctrl+A
                        } else if (ch == 5) {
                            cur_ = buf_.size();  // Ctrl+E
                        } else if (ch == 21) {  // Ctrl+U
                            buf_.erase(0, cur_);
                            cur_ = 0;
                        } else if (ch == 11) {  // Ctrl+K
                            buf_.erase(cur_);
                        } else if (ch == L'\t') {
                            Insert(L' ');
                        } else if (ch >= 32 && (!ctrl || (k.dwControlKeyState & RIGHT_ALT_PRESSED))) {  // AltGr reports Ctrl too
                            Insert(ch);
                        }
                }
            }
        }
        if (!done) Render();
    }
    // leave the box drawn with the line in it, cursor below it
    cur_ = buf_.size();
    Render();
    Out("\x1b[" + std::to_string(std::max(1, drawnRows_ - 1 - cursorRow_)) + "B\r\n");
    fflush(stdout);
    SetConsoleMode(in, oldMode);
    std::string line = U8(buf_);
    if (!line.empty() && (hist_->empty() || hist_->back() != buf_)) hist_->push_back(buf_);
    return line;
}
#else
// Elsewhere: the terminal's own line editing (no history keys).
std::string InputBox::Read(bool* eof) {
    Out("> ");
    fflush(stdout);
    std::string line = ReadLine(eof);
    const std::wstring w = W(line);
    if (!line.empty() && (hist_->empty() || hist_->back() != w)) hist_->push_back(w);
    return line;
}
#endif

void InputBox::Insert(wchar_t c) {
    buf_.insert(buf_.begin() + static_cast<std::ptrdiff_t>(cur_), c);
    ++cur_;
}
size_t InputBox::WordLeft(size_t p) const {
    while (p > 0 && buf_[p - 1] == L' ') --p;
    while (p > 0 && buf_[p - 1] != L' ') --p;
    return p;
}
size_t InputBox::WordRight(size_t p) const {
    while (p < buf_.size() && buf_[p] != L' ') ++p;
    while (p < buf_.size() && buf_[p] == L' ') ++p;
    return p;
}
size_t InputBox::TextWidth() const { return static_cast<size_t>(std::max(20, ConsoleWidth() - 7)); }
// where each wrapped line starts (breaking after a space when one is in reach)
std::vector<size_t> InputBox::Starts(size_t cw) const {
    std::vector<size_t> s = {0};
    size_t pos = 0;
    while (buf_.size() - pos > cw) {
        size_t brk = pos + cw;
        for (size_t j = pos + cw; j > pos + cw / 2; --j)
            if (buf_[j - 1] == L' ') {
                brk = j;
                break;
            }
        s.push_back(brk);
        pos = brk;
    }
    return s;
}
void InputBox::Where(const std::vector<size_t>& s, size_t cw, size_t* line, size_t* col) const {
    size_t l = 0;
    while (l + 1 < s.size() && s[l + 1] <= cur_) ++l;
    size_t c = cur_ - s[l];
    if (c >= cw) {  // after a full last line: the start of a new one
        ++l;
        c = 0;
    }
    *line = l;
    *col = c;
}
void InputBox::Up() {
    size_t cw = TextWidth(), line, col;
    auto s = Starts(cw);
    Where(s, cw, &line, &col);
    if (line > 0) {
        size_t prevLen = s[line] - s[line - 1];
        cur_ = s[line - 1] + std::min(col, prevLen ? prevLen - 1 : 0);
        return;
    }
    if (hi_ == 0) return;
    if (hi_ == hist_->size()) draft_ = buf_;
    --hi_;
    buf_ = (*hist_)[hi_];
    cur_ = buf_.size();
}
void InputBox::Down() {
    size_t cw = TextWidth(), line, col;
    auto s = Starts(cw);
    Where(s, cw, &line, &col);
    if (line + 1 < s.size()) {
        size_t end = line + 2 < s.size() ? s[line + 2] : buf_.size();
        cur_ = std::min(s[line + 1] + col, end);
        return;
    }
    if (hi_ >= hist_->size()) return;
    ++hi_;
    buf_ = hi_ == hist_->size() ? draft_ : (*hist_)[hi_];
    cur_ = buf_.size();
}
void InputBox::Render() {
    const size_t cw = TextWidth();
    auto s = Starts(cw);
    size_t line, col;
    Where(s, cw, &line, &col);
    size_t lines = std::max(s.size(), line + 1);
    Box b = Lines();
    std::string out;
    if (drawnRows_ > 0) {
        if (cursorRow_ > 0) out += "\x1b[" + std::to_string(cursorRow_) + "A";
        out += "\r\x1b[J";
    }
    out += std::string(Grey()) + b.tl + Rep(b.h, cw + 4) + b.tr + Reset() + "\n";
    for (size_t i = 0; i < lines; ++i) {
        std::wstring text;
        if (i < s.size()) text = buf_.substr(s[i], (i + 1 < s.size() ? s[i + 1] : buf_.size()) - s[i]);
        std::string t = U8(text);
        out += std::string(Grey()) + b.v + Reset() + " " + (i == 0 ? std::string(Accent()) + "> " + Reset() : std::string("  ")) + t +
               std::string(cw - std::min(cw, text.size()), ' ') + " " + Grey() + b.v + Reset() + "\n";
    }
    out += std::string(Grey()) + b.bl + Rep(b.h, cw + 4) + b.br + Reset();
    const int rows = static_cast<int>(lines) + 2;
    const int target = static_cast<int>(line) + 1;
    out += "\x1b[" + std::to_string(rows - 1 - target) + "A";
    if (rows - 1 - target == 0) out.erase(out.size() - 4);  // ESC[0A moves one line on some consoles
    out += "\x1b[" + std::to_string(col + 5) + "G";
    Out(out);
    fflush(stdout);
    drawnRows_ = rows;
    cursorRow_ = target;
}

}  // namespace skqe::console
