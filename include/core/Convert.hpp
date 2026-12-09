#pragma once
// core/Convert -- EPUB -> ODT / RTF / DOCX (s014). GTK-free, so the app and the
// headless `kaflip-convert` CLI run the same code.
//
// Two halves with a plain model between them:
//
//   Book --build()--> Doc --to_odt() / to_rtf() / to_docx()--> bytes
//
// The model is what a manuscript needs and no more: paragraphs and headings
// made of styled runs, scene breaks, images, a page break where each spine
// item (chapter file) begins. The book's CSS is read only for what it SAYS
// about emphasis and alignment (a Calibre book puts its italics in classes);
// fonts, sizes and margins are NOT carried -- the output is a plain manuscript
// in named styles (Text Body, First Paragraph, Heading 1-6, Scene Break...) so
// restyling the whole book in LibreOffice / Word is one style edit.
#include "core/Epub.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace kaflip::core::convert {

// ── The model ──────────────────────────────────────────────────────────────
enum RunStyle : unsigned {
    kBold = 1, kItalic = 2, kUnderline = 4, kStrike = 8,
    kSuper = 16, kSub = 32, kSmallCaps = 64,
};

struct Run {
    std::string text;            // UTF-8; whitespace already collapsed (not in pre)
    unsigned    style = 0;       // RunStyle bits
    bool        line_break = false;   // a <br/>: text is empty
    std::string image;           // zip path of an inline image: text is empty
    std::string hint;            // image: its alt, file name and the classes / ids
                                 // around it, lower case (scene-break detection)
};

enum class BlockKind { Para, Heading, SceneBreak, Image };
enum class Align { Default, Left, Center, Right, Justify };

struct Block {
    BlockKind        kind = BlockKind::Para;
    int              level = 0;          // Heading: 1..6
    std::vector<Run> runs;               // Image: one run holding the image
    Align            align = Align::Default;
    int              indent = 0;         // blockquote depth
    bool             pre = false;        // whitespace kept as written
    bool             page_break = false; // the first block of a chapter file
    int              chapter = -1;       // spine index it came from
    std::vector<std::string> anchors;    // s014 m2: ids that land on this block
    bool             cover = false;      // s014 m2: the book's cover image
};

struct Doc {
    BookMeta             meta;
    std::string          cover;          // zip path of the cover image, or ""
    std::vector<Block>   blocks;
    std::vector<TocEntry> toc;           // the book's TOC (s014 m2)
    std::vector<std::string> warnings;   // chapters that did not parse cleanly
};

// The plain text of a block (runs joined, a line break as '\n').
std::string block_text(const Block& b);

// ── EPUB -> model ──────────────────────────────────────────────────────────
// Every spine item in reading order (non-linear ones too -- a note is still
// text you wrote). A chapter that will not parse is warned about and skipped,
// never a failure of the whole book.
Doc build(const Book& book);

// One chapter's XHTML -> blocks (the selftest drives this directly). `css`
// is the book's stylesheets joined; `base` the chapter's zip path (for
// resolving image hrefs). False when the XHTML did not parse at all.
bool build_chapter(const std::string& xhtml, const std::string& base,
                   const std::string& css, int chapter, std::vector<Block>& out);

// s014 m1b: every scene break comes out as "* * *", whatever the book drew:
//   * text marks -- core/Proof's is_scene_break, plus what only a converter
//     needs: ✦ ❖ ◆ ★ ⚜ ❋ ※ ⁑ and friends, a lone ―  ⸺  ⸻, two or more long
//     dashes ("——");
//   * <hr/>;
//   * an empty block whose class or id says so (scene, divider, separator,
//     ornament, fleuron, dinkus, asterism, a "break" that is not a page break);
//   * an ornament IMAGE standing alone: named so (as above, in its file, alt,
//     class or id), or small (both sides <= 96 px), or a short wide strip
//     (height <= 150 px and width >= twice it), or one used two or more times
//     standalone in the book and no taller than 200 px. Never the cover.
// Then: runs of breaks become one; a break that opens a chapter, follows a
// heading, or ends a chapter is decoration and dropped.
bool is_break_text(const std::string& utf8);
bool hints_break(const std::string& hint);   // lower-case class / id / alt / file
// PNG / GIF / JPEG / WebP header -> pixel size (0,0 when unknown).
struct Size { int w = 0, h = 0; };
Size image_size(const std::string& bytes);
// Apply the rules above to a built document (build() calls it; public for
// the selftest). `size_of` answers an image's pixel size.
void normalize_breaks(Doc& doc, const std::function<Size(const std::string&)>& size_of);

// s014 m2: the cover first (unless a chapter already shows it), flagged so a
// writer sizes it to the page; every TOC entry's target becomes a heading
// (level = depth + 1) when the book left it a short paragraph. build() calls
// both; public for the selftest.
void place_cover(Doc& doc);
void apply_toc(Doc& doc);

// Fit pixels (at 96 dpi) into a box in inches; unknown sizes get 4 x 3 in.
struct Inches { double w = 0, h = 0; };
Inches fit_inches(Size px, double max_w, double max_h);

// ── Model -> files ─────────────────────────────────────────────────────────
enum class Format { Odt, Rtf, Docx };

const char* format_ext(Format f);             // "odt"
const char* format_label(Format f);           // "OpenDocument Text (.odt)"
std::optional<Format> format_from_name(const std::string& s);   // "odt" / ".ODT"
std::vector<Format> all_formats();

// The output bytes. `book` supplies images (and is otherwise unread).
// "" + err on failure.
std::string to_odt(const Doc& doc, const Book& book, std::string& err);
// s014 m3: RTF -- the same styles; PNG / JPEG pictures only (RTF has no
// GIF / WebP / SVG); the Contents as a Word TOC field.
std::string to_rtf(const Doc& doc, const Book& book, std::string& err);
// s014 m4: DOCX -- Word's own style ids where it has them; PNG / JPEG / GIF
// pictures; a TOC field linked to heading bookmarks, updated by Word on open.
std::string to_docx(const Doc& doc, const Book& book, std::string& err);

// Where `in` converts to: `out_dir`/<stem>.<ext>, or beside `in` when
// out_dir is "".
std::string output_path(const std::string& in, const std::string& out_dir, Format f);

// s014 m2b: American punctuation (src/core/Americanize.cpp has the rules):
// British single-quote dialogue -> doubles (nested doubles -> singles),
// periods and commas inside closing quotes, spaced dashes -> closed em
// dashes, Mr / Mrs / Dr ... take a period. What changed, counted.
struct AmericanStats { int quotes = 0, moved = 0, dashes = 0, titles = 0; };
AmericanStats americanize(Doc& doc);
std::string americanize_text(const std::string& s);   // one paragraph (selftest)

struct Options {
    bool american = false;   // americanize() before writing
};

// Open, build, write (through .tmp + rename). False + err. `stats` (when
// given) gets what the American option changed.
bool convert_file(const std::string& in, const std::string& out, Format f, std::string& err);
bool convert_file(const std::string& in, const std::string& out, Format f, const Options& opt,
                  std::string& err, AmericanStats* stats = nullptr);

// ── s014 m5: batch ─────────────────────────────────────────────────────────
// What a batch will do, worked out before anything is written (so a dry run
// and the app's dialog can show it). Inputs are .epub files or folders;
// folders are searched recursively (core::scan_epubs: hidden folders
// skipped). With an out_dir, a book found in a folder keeps its path under
// that folder ("Doc Savage/Brand.epub" -> out/Doc Savage/Brand.odt); a book
// named on its own goes straight into out_dir. Two outputs with one name:
// the second gets "_2" (then "_3"...). An output newer than its EPUB is
// skipped unless `force`.
struct Job {
    std::string in, out;
    Format      fmt = Format::Odt;
    bool        skip = false;   // up to date
};
struct BatchPlan {
    std::vector<Job>         jobs;
    std::vector<std::string> errors;   // inputs that are neither an .epub nor a folder
};
BatchPlan plan_batch(const std::vector<std::string>& inputs, const std::vector<Format>& formats,
                     const std::string& out_dir, bool force);
// "odt,rtf" / "all" -> formats; nullopt on an unknown name.
std::optional<std::vector<Format>> formats_from_list(const std::string& list);

// ── s014 m6: the app's remembered choices (~/.config/kaflip/convert.json) ──
struct Prefs {
    std::vector<Format> formats{Format::Odt};
    bool        american = false;
    bool        to_folder = false;   // false: beside each book
    std::string folder;              // used when to_folder
    bool        force = false;
    bool operator==(const Prefs&) const = default;
};
std::string prefs_to_json(const Prefs& p);
// Missing or unknown fields keep their defaults; false only for text that
// is not JSON at all.
bool prefs_from_json(const std::string& text, Prefs& p);

// ── Helpers the writers share (pure; the selftest pins them) ───────────────
std::string xml_escape(const std::string& s);   // & < > " ; drops XML-illegal controls

}  // namespace kaflip::core::convert
