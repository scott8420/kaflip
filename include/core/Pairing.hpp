#pragma once
// core::Pairing -- which pages of a PDF face each other (s016). GTK-free and
// poppler-free: the app hands in what it read off each page, this decides.
//
// THE RULE IS PRINT'S: odd page numbers go on the right. A PDF often lost its
// blank pages, or holds pages of other sizes, so counting pages in the file
// drifts out of step. The clues, best first:
//   1. the printed page numbers (folios), found in the text at the head and
//      foot of each page and trusted only when neighbours count along with them
//   2. the PDF's own page labels
//   3. the margins: inner and outer swap sides from page to page. They say
//      where the alternation slips, not which side is which, so the start of
//      the book sets that
//   4. nothing: pair plainly (the first page alone on the right), no guessing
// Where two clues disagree with plain alternation, a blank is missing (or a
// page was added) between them and a blank is supplied -- ON SCREEN ONLY. The
// file is never changed.
//
// The reader's own SHIFTS always win. A shift at page p puts p on the other
// side and everything after it follows; the same shift again takes it back.
#include <optional>
#include <string>
#include <vector>

namespace kaflip::core {

enum class Side { None, Left, Right };

// What the app read off one page.
struct PageClues {
    double           width = 0, height = 0;   // points
    std::vector<int> numbers;                 // could be the folio (see folio_candidates)
    std::vector<int> romans;                  // the same, roman (front matter)
    std::string      label;                   // the PDF's page label, "" = none
    double           lean = 0;                // (left margin - right margin) / width; 0 = no text
};

// The numbers a head or foot line could carry as its folio: "47", "- 47 -",
// "Page 47", "46  CHAPTER ONE", "THE RED DOOR  47". Roman numerals only in
// lower case or alone. Appends to the two lists.
void folio_candidates(const std::string& line, std::vector<int>& numbers, std::vector<int>& romans);
std::optional<int> roman_value(const std::string& s);   // "xiv" / "XIV" -> 14; not canonical -> nullopt

// The folio of each page once the neighbours have been heard: 0 = not known.
struct Folio { int n = 0; bool roman = false; bool operator==(const Folio&) const = default; };
std::vector<Folio> trusted_folios(const std::vector<PageClues>& pages);

// One opening of the book. -1 = no page there. `wide`: a page that already is
// a whole opening (or a foldout), alone; it sits in `left`.
struct Spread {
    int  left = -1, right = -1;
    bool wide = false;
    bool blank = false;   // the empty side is a missing blank page: draw paper there
    bool operator==(const Spread&) const = default;
    int  first() const { return left >= 0 ? left : right; }
    int  last() const { return right >= 0 ? right : left; }
};

struct Pairing {
    std::vector<Spread> spreads;
    std::vector<int>    spread_of;    // page -> index into spreads
    std::vector<Side>   side;         // page -> side (None = wide)
    std::vector<Folio>  folio;        // page -> the printed number, when trusted
    std::string         clue;         // "folios", "labels", "margins", "plain", "wide" (for the log)
};

// `first_left`: the PDF asks for its first page on the left (no cover).
Pairing pair_pages(const std::vector<PageClues>& pages, const std::vector<int>& shifts = {},
                   bool first_left = false);

// The number a page goes by: the one printed on it, or -- a chapter opening
// prints none -- the one the next pages count back to. n = 0: not known.
Folio page_number(const Pairing& p, int page);

// The shift that is one keypress: p in the list -> out, not in it -> in. Sorted.
std::vector<int> toggled_shift(std::vector<int> shifts, int page);

// A PDF's place in the library speaks the EPUB's language: page 12 is the
// "chapter" pdf-page/12 (1-based, the page's number in the file).
std::string        page_path(int index);
std::optional<int> page_index(const std::string& path);

// Many PDFs carry the working file's name as their title ("Microsoft Word -
// ch1.doc", "Untitled", "book_final.indd"). "" when it is not a title.
std::string clean_pdf_title(const std::string& title);

}  // namespace kaflip::core
