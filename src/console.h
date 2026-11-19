// The terminal look shared by skqe dbq and skqeedit's edit menu: UTF-8 console
// setup, colour, display widths, box-drawn tables fitted to the console width,
// a property / value pane, and the growing input box with history.
//
// No database and no plugin writer here: skqe.exe and skqeedit.exe both link
// it (library skqe_console). Output is UTF-8 on stdout. When stdout is not a
// console (redirected), there is no colour and no input box redraw.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace skqe::console {

struct Style {
    bool color = false;   // VT colour sequences (on when Setup() finds a console)
    bool unicode = true;  // box drawing and "…"; false: + - | and "~" (--ascii)
    int width = 120;      // console columns
};
// The one style; Setup() fills it, callers may change unicode / color after.
Style& style();

// Sets the console to UTF-8 and VT colour and reads its width; plain output
// (binary stdout, width 200) when stdout is not a console.
void Setup();

// Colour codes, or "" when colour is off.
const char* Reset();
const char* Bold();
const char* Dim();
const char* Accent();  // the bullet, headings, the prompt
const char* Blue();    // pane keys
const char* Green();   // success ("Learned: ...")
const char* Red();     // errors
const char* Grey();    // borders

void Out(const std::string& s);  // as is, to stdout

std::string U8(const std::wstring& w);
std::wstring W(const std::string& s);

// Display width: UTF-8 code points (no wide-character tables).
size_t Cols(const std::string& s);
// Cut to w columns with "…" ("~" without unicode).
std::string Fit(const std::string& s, size_t w);
// Fit, then pad to w columns, on the left when `right`.
std::string Pad(const std::string& s, size_t w, bool right);
std::string Rep(const char* unit, size_t n);
std::string Grouped(int64_t n);  // 1234567 -> "1,234,567"

struct Box {
    const char *tl, *tr, *bl, *br, *h, *v, *tj, *bj, *lj, *rj, *x;
};
Box Lines();  // rounded box drawing, or + - | without unicode

// A table with box lines, fitted to the console width (the widest columns
// shrink first, with "…"). Cells are shown as given; `right` right-aligns a
// column (numbers).
struct Grid {
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
    std::vector<bool> right;
};
void PrintGrid(const Grid& t, int indent = 2);

// A titled property / value pane: rows of (key, value); a value with line
// breaks takes several lines.
void PrintPane(const std::vector<std::pair<std::string, std::string>>& rows, const std::string& title);

// One line from the console (UTF-8), or from redirected stdin. *eof on end of
// input or Ctrl+Z.
std::string ReadLine(bool* eof);

// The input box: a bordered box that grows a line at a time as the text
// wraps, with the cursor anywhere in it. Up / Down move between wrapped
// lines, and from the first / last line through `history` (oldest first);
// Down past the newest returns what was being typed. Esc clears, Ctrl+C clears
// (or ends input on an empty box), Ctrl+Left / Right jump words, Home / End,
// Ctrl+A / E / U / K. A pasted line break is a space, not Enter. Without
// colour (not a console) it is a plain "> " prompt. A non-empty line is added
// to `history`; saving it is the caller's job.
class InputBox {
public:
    explicit InputBox(std::vector<std::wstring>* history) : hist_(history) {}
    std::string Read(bool* eof);

private:
    std::vector<std::wstring>* hist_;
    std::wstring buf_, draft_;
    size_t cur_ = 0, hi_ = 0;
    int drawnRows_ = 0, cursorRow_ = 0;

    void Insert(wchar_t c);
    size_t WordLeft(size_t p) const;
    size_t WordRight(size_t p) const;
    size_t TextWidth() const;
    std::vector<size_t> Starts(size_t cw) const;
    void Where(const std::vector<size_t>& s, size_t cw, size_t* line, size_t* col) const;
    void Up();
    void Down();
    void Render();
};

}  // namespace skqe::console
