// core/Convert -- American punctuation (s014 m2b). An option of the
// conversion: off unless asked for. Works on the model, so every writer gets it.
//
// Per paragraph (British dialogue opens each paragraph of a long speech and
// closes only at its end, so the "a quote is open" state starts fresh each
// paragraph -- which is also what makes that case come out right):
//
//   1. Quotes. A single quote that opens dialogue (‘ or ' after a space / an
//      opening bracket / a dash, before text) becomes “; its close (’ or '
//      after text, before a space, punctuation or the end) becomes ”. Inside
//      such a quote, doubles become singles (“ ” -> ‘ ’). An apostrophe is left
//      alone: inside a word (don’t), with no quote open, or a plural possessive
//      ("the boys’ toys": s’ then a space and a lower-case word). A book whose
//      dialogue is already in doubles keeps them.
//   2. A period or comma after a closing quote moves inside it ("‘word’." ->
//      "“word.”"). ; : ? ! stay where they are. An ellipsis is not moved.
//   3. A spaced dash (" – " or " — ") becomes a closed em dash ("—"), Chicago's
//      way; also before a closing quote ("to –’" -> "to—”"). Unspaced en dashes
//      (ranges: 1914–18) are untouched.
//   4. Mr Mrs Ms Dr St Prof Messrs Jr Sr take a period when a capitalised word
//      follows ("Mr Smith" -> "Mr. Smith").
#include "core/Convert.hpp"

#include <string>
#include <vector>

namespace kaflip::core::convert {

namespace {

constexpr char32_t kLS = 0x2018, kRS = 0x2019, kLD = 0x201C, kRD = 0x201D;
constexpr char32_t kEn = 0x2013, kEm = 0x2014;
constexpr char32_t kObj = 0xFFFC;   // an image or a line break: holds its place

struct U { char32_t c; int run; };

void decode(const std::string& s, int run, std::vector<U>& out) {
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const int n = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 1;
        char32_t c = n == 1 ? b : n == 2 ? (b & 0x1F) : n == 3 ? (b & 0x0F) : (b & 0x07);
        for (int k = 1; k < n && i + k < s.size(); ++k) c = (c << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out.push_back({c, run});
        i += static_cast<std::size_t>(n);
    }
}

void encode(char32_t c, std::string& o) {
    if (c < 0x80) o += char(c);
    else if (c < 0x800) { o += char(0xC0 | (c >> 6)); o += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += char(0xE0 | (c >> 12)); o += char(0x80 | ((c >> 6) & 0x3F)); o += char(0x80 | (c & 0x3F)); }
    else { o += char(0xF0 | (c >> 18)); o += char(0x80 | ((c >> 12) & 0x3F)); o += char(0x80 | ((c >> 6) & 0x3F)); o += char(0x80 | (c & 0x3F)); }
}

bool space(char32_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == 0xA0 || c == 0x2009 || c == 0x200A || c == 0x202F || c == kObj;
}
bool letter(char32_t c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    if (c < 0xC0) return false;
    return !(c >= 0x2000 && c <= 0x206F) && c != 0xFFFC;   // general punctuation is not a letter
}
bool upper(char32_t c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7); }
bool lower_l(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7); }
bool opener_before(char32_t p) {   // what may stand just before an opening quote
    return space(p) || p == '(' || p == '[' || p == '{' || p == kEm || p == kEn || p == '-' ||
           p == kLD || p == kLS || p == '"' || p == '\'' || p == '/';
}
bool closer_after(char32_t n) {    // what may follow a closing quote
    return space(n) || n == '.' || n == ',' || n == ';' || n == ':' || n == '!' || n == '?' ||
           n == ')' || n == ']' || n == kEm || n == kEn || n == '-' || n == 0x2026 || n == kRD || n == kRS ||
           n == '"' || n == '\'';
}

class Para {
public:
    explicit Para(std::vector<U>& u) : v(u) {}

    void quotes(AmericanStats& st) {
        bool single_open = false;   // British dialogue open
        bool double_open = false;   // a double quote open (outer, or inner under single)
        closing.assign(v.size(), false);
        for (std::size_t i = 0; i < v.size(); ++i) {
            const char32_t c = v[i].c;
            const char32_t p = i ? v[i - 1].c : U' ';
            const char32_t n = i + 1 < v.size() ? v[i + 1].c : U' ';
            const bool at_end = i + 1 >= v.size();
            const bool opens  = opener_before(p) && !space(n) && !at_end;
            const bool closes = !space(p) && (at_end || closer_after(n));

            if (c == kLS || c == '\'' || c == kRS) {
                if (c != kRS && opens && !(c == '\'' && letter(p))) {
                    if (!single_open && !double_open) {
                        v[i].c = kLD;
                        single_open = true;
                        ++st.quotes;
                    }
                    continue;   // a single inside doubles: already American
                }
                if ((c == kRS || c == '\'') && closes && single_open && !double_open) {
                    // A plural possessive: s’ + space + a lower-case word.
                    const bool possessive = (p == 's' || p == 'S') && space(n) && i + 2 < v.size() &&
                                            lower_l(v[i + 2].c);
                    if (possessive) continue;
                    v[i].c = kRD;
                    closing[i] = true;
                    single_open = false;
                    ++st.quotes;
                }
                continue;
            }
            if (c == kLD || c == kRD || c == '"') {
                const bool is_open = c == kLD || (c == '"' && opens);
                const bool is_close = c == kRD || (c == '"' && !is_open && closes);
                if (single_open) {   // nested in British dialogue: doubles -> singles
                    if (is_open && !double_open) { v[i].c = kLS; double_open = true; ++st.quotes; }
                    else if (is_close && double_open) { v[i].c = kRS; double_open = false; closing[i] = true; ++st.quotes; }
                } else {
                    if (is_open) double_open = true;
                    else if (is_close) { double_open = false; closing[i] = true; }
                }
            }
        }
    }

    void stops_inside(AmericanStats& st) {
        for (std::size_t i = 0; i + 1 < v.size(); ++i) {
            if (!closing[i]) continue;
            const char32_t n = v[i + 1].c;
            if (n != '.' && n != ',') continue;
            if (n == '.' && i + 2 < v.size() && v[i + 2].c == '.') continue;   // an ellipsis
            std::swap(v[i], v[i + 1]);
            { const bool t = closing[i]; closing[i] = closing[i + 1]; closing[i + 1] = t; }
            ++st.moved;
            ++i;
        }
    }

    void dashes(AmericanStats& st) {
        std::vector<U> out;
        out.reserve(v.size());
        std::vector<bool> cl;
        for (std::size_t i = 0; i < v.size(); ++i) {
            const char32_t c = v[i].c;
            if ((c == kEn || c == kEm) && i > 0 && v[i - 1].c == ' ' && i >= 2 && !space(v[i - 2].c)) {
                const char32_t n = i + 1 < v.size() ? v[i + 1].c : U'\0';
                const bool before_space = n == ' ';
                const bool before_close = n == kRD || n == kRS || n == '"' || n == '\'' || n == U'\0';
                if (before_space || before_close) {
                    out.pop_back();   // the space before
                    cl.pop_back();
                    out.push_back({kEm, v[i].run});
                    cl.push_back(false);
                    if (before_space) ++i;   // the space after
                    ++st.dashes;
                    continue;
                }
            }
            out.push_back(v[i]);
            cl.push_back(i < closing.size() && closing[i]);
        }
        v.swap(out);
        closing.swap(cl);
    }

    void titles(AmericanStats& st) {
        static const std::u32string kT[] = {U"Mr", U"Mrs", U"Ms", U"Dr", U"St", U"Prof", U"Messrs", U"Jr", U"Sr"};
        std::vector<U> out;
        out.reserve(v.size() + 8);
        for (std::size_t i = 0; i < v.size(); ++i) {
            out.push_back(v[i]);
            if (!letter(v[i].c)) continue;
            if (i + 1 < v.size() && letter(v[i + 1].c)) continue;   // not a word's end
            // The word ending here.
            std::size_t a = i + 1;
            while (a > 0 && letter(v[a - 1].c)) --a;
            std::u32string w;
            for (std::size_t k = a; k <= i; ++k) w += v[k].c;
            bool hit = false;
            for (const auto& t : kT) if (w == t) hit = true;
            if (!hit) continue;
            if (i + 2 < v.size() && v[i + 1].c == ' ' && upper(v[i + 2].c)) {
                out.push_back({U'.', v[i].run});
                ++st.titles;
            }
        }
        v.swap(out);
    }

    std::vector<U>&   v;
    std::vector<bool> closing;
};

}  // namespace

AmericanStats americanize(Doc& doc) {
    AmericanStats st;
    for (auto& b : doc.blocks) {
        if ((b.kind != BlockKind::Para && b.kind != BlockKind::Heading) || b.pre) continue;
        std::vector<U> u;
        for (std::size_t r = 0; r < b.runs.size(); ++r) {
            const Run& run = b.runs[r];
            if (run.line_break || !run.image.empty()) u.push_back({kObj, int(r)});
            else decode(run.text, int(r), u);
        }
        Para p(u);
        p.quotes(st);
        p.stops_inside(st);
        p.dashes(st);
        p.titles(st);

        // Back into runs: each unit keeps the run (style) it came from.
        std::vector<Run> out;
        for (std::size_t i = 0; i < u.size();) {
            const int r = u[i].run;
            const Run& src = b.runs[std::size_t(r)];
            if (src.line_break || !src.image.empty()) { out.push_back(src); ++i; continue; }
            Run nr = src;
            nr.text.clear();
            while (i < u.size() && u[i].run == r) encode(u[i++].c, nr.text);
            if (!out.empty() && out.back().image.empty() && !out.back().line_break &&
                out.back().style == nr.style)
                out.back().text += nr.text;
            else
                out.push_back(std::move(nr));
        }
        b.runs = std::move(out);
    }
    return st;
}

std::string americanize_text(const std::string& s) {
    Doc d;
    Block b;
    b.runs.push_back(Run{s, 0, false, ""});
    d.blocks.push_back(std::move(b));
    americanize(d);
    return block_text(d.blocks[0]);
}

}  // namespace kaflip::core::convert
