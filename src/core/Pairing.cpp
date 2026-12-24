#include "core/Pairing.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <map>

namespace kaflip::core {

namespace {
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n\f");
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n\f") - b + 1);
}
std::optional<int> arabic(const std::string& s) {
    if (s.empty() || s.size() > 4) return std::nullopt;   // a page number, not a zip code
    int v = 0;
    auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (e != std::errc{} || p != s.data() + s.size() || v <= 0) return std::nullopt;
    return v;
}
Side other(Side s) { return s == Side::Left ? Side::Right : s == Side::Right ? Side::Left : s; }
Side side_of(int n) { return n % 2 ? Side::Right : Side::Left; }
}  // namespace

std::optional<int> roman_value(const std::string& s) {
    static const std::pair<int, const char*> kRoman[] = {
        {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
    if (s.empty() || s.size() > 9) return std::nullopt;
    const std::string t = lower(s);
    if (s != t && std::any_of(s.begin(), s.end(), [](unsigned char c) { return std::islower(c); }))
        return std::nullopt;   // "Mix", "Civil"
    int v = 0;
    for (char c : t) {
        const int d = c == 'c' ? 100 : c == 'l' ? 50 : c == 'x' ? 10 : c == 'v' ? 5 : c == 'i' ? 1 : 0;
        if (!d) return std::nullopt;
        v += d;
    }
    for (const auto* pair : {"iv", "ix"}) if (t.find(pair) != std::string::npos) v -= 2;
    for (const auto* pair : {"xl", "xc"}) if (t.find(pair) != std::string::npos) v -= 20;
    std::string back;   // canonical, or it is a word made of these letters
    int left = v;
    for (const auto& [n, r] : kRoman) while (left >= n) { back += r; left -= n; }
    if (back != t) return std::nullopt;
    return v;
}

void folio_candidates(const std::string& line, std::vector<int>& numbers, std::vector<int>& romans) {
    // Words, with the dressing around a folio (dashes, brackets, bullets, any
    // non-ASCII ornament) taken off each end.
    std::vector<std::string> w;
    std::string cur;
    const auto flush = [&] {
        std::size_t b = 0, e = cur.size();
        const auto plain = [](unsigned char c) { return c < 0x80 && std::isalnum(c); };
        while (b < e && !plain(static_cast<unsigned char>(cur[b]))) ++b;
        while (e > b && !plain(static_cast<unsigned char>(cur[e - 1]))) --e;
        if (e > b) w.push_back(cur.substr(b, e - b));
        cur.clear();
    };
    for (char c : line) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '|') flush();
        else cur += c;
    }
    flush();
    if (w.empty()) return;
    if (w.size() == 2 && (lower(w[0]) == "page" || lower(w[0]) == "p")) w.erase(w.begin());
    const auto add = [](std::vector<int>& v, int n) {
        if (std::find(v.begin(), v.end(), n) == v.end()) v.push_back(n);
    };
    const bool alone = w.size() == 1;
    for (const auto* t : {&w.front(), &w.back()}) {
        if (auto n = arabic(*t)) add(numbers, *n);
        // "I" opens many a sentence: a capital roman counts only on its own.
        else if (auto r = roman_value(*t); r && (alone || std::islower(static_cast<unsigned char>((*t)[0]))))
            add(romans, *r);
    }
}

// A number is believed when the pages around it count along: page q, q-p
// further on, prints a number q-p higher. Chapter numbers, years and note
// numbers do not do that.
std::vector<Folio> trusted_folios(const std::vector<PageClues>& pages) {
    constexpr int kReach = 12, kNeed = 2;
    const int n = static_cast<int>(pages.size());
    std::vector<Folio> out(pages.size());
    const auto has = [&](int q, int v, bool roman) {
        const auto& l = roman ? pages[std::size_t(q)].romans : pages[std::size_t(q)].numbers;
        return std::find(l.begin(), l.end(), v) != l.end();
    };
    for (int p = 0; p < n; ++p) {
        int best = 0;
        for (const bool roman : {false, true})
            for (int v : roman ? pages[std::size_t(p)].romans : pages[std::size_t(p)].numbers) {
                int votes = 0;
                for (int q = std::max(0, p - kReach); q <= std::min(n - 1, p + kReach); ++q)
                    if (q != p && v + (q - p) > 0 && has(q, v + (q - p), roman)) ++votes;
                if (votes >= std::min(kNeed, std::max(1, n - 2)) && votes > best) {
                    best = votes;
                    out[std::size_t(p)] = Folio{v, roman};
                }
            }
    }
    return out;
}

namespace {
double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// The margins' word. A page's lean is trusted when most of its neighbours
// alternate with it; which lean means "right" comes from the first run that
// holds, read against plain pairing.
std::vector<Side> margin_sides(const std::vector<PageClues>& pages, const std::vector<bool>& wide,
                               const std::vector<Side>& plain) {
    constexpr double kLean = 0.015;   // of the page's width: less is noise
    const int n = static_cast<int>(pages.size());
    std::vector<Side> out(pages.size(), Side::None);
    // Against the middle: a book set off-centre leans one way on every page.
    std::vector<double> leans;
    for (const auto& p : pages) if (p.lean != 0) leans.push_back(p.lean);
    if (leans.size() < 8) return out;
    std::sort(leans.begin(), leans.end());
    const double mid = (leans[leans.size() / 10] + leans[leans.size() - 1 - leans.size() / 10]) / 2;
    std::vector<int> sign(pages.size(), 0);
    for (int i = 0; i < n; ++i) {
        const auto& p = pages[std::size_t(i)];
        if (p.lean == 0 || wide[std::size_t(i)]) continue;
        const double d = p.lean - mid;
        if (std::abs(d) >= kLean) sign[std::size_t(i)] = d > 0 ? 1 : -1;
    }
    std::vector<bool> ok(pages.size(), false);
    int trusted = 0;
    for (int i = 0; i < n; ++i) {
        if (!sign[std::size_t(i)]) continue;
        // One side's neighbours are enough: a page beside a slip agrees with
        // the pages on its own side of it.
        for (const int dir : {-1, 1}) {
            int yes = 0, seen = 0;
            for (int k = 1; k <= 6; ++k) {
                const int q = i + dir * k;
                if (q < 0 || q >= n || !sign[std::size_t(q)]) continue;
                ++seen;
                yes += (sign[std::size_t(q)] == sign[std::size_t(i)]) == (k % 2 == 0);
            }
            if (seen >= 4 && yes >= seen - 1) ok[std::size_t(i)] = true;
        }
        trusted += ok[std::size_t(i)];
    }
    if (trusted < 8 || trusted * 2 < n) return out;   // not a book whose margins swap
    int vote = 0, counted = 0;
    for (int i = 0; i < n && counted < 10; ++i)
        if (ok[std::size_t(i)]) {
            ++counted;
            vote += (sign[std::size_t(i)] > 0) == (plain[std::size_t(i)] == Side::Right) ? 1 : -1;
        }
    if (vote == 0) return out;
    for (int i = 0; i < n; ++i)
        if (ok[std::size_t(i)])
            out[std::size_t(i)] = (sign[std::size_t(i)] > 0) == (vote > 0) ? Side::Right : Side::Left;
    return out;
}
}  // namespace

Pairing pair_pages(const std::vector<PageClues>& pages, const std::vector<int>& shifts, bool first_left) {
    Pairing out;
    const std::size_t n = pages.size();
    out.side.assign(n, Side::None);
    out.spread_of.assign(n, 0);
    out.folio = trusted_folios(pages);
    if (!n) { out.clue = "plain"; return out; }

    // ── pages that are a whole opening already ──────────────────────────────
    std::vector<double> ratios;
    for (const auto& p : pages) ratios.push_back(p.height > 0 ? p.width / p.height : 1);
    const double usual = median(ratios);
    std::vector<bool> wide(n);
    // A book of openings (scanned two-up), or slides: every page stands alone.
    const bool all_alone = usual > 1.15;
    for (std::size_t i = 0; i < n; ++i) wide[i] = all_alone || ratios[i] > usual * 1.5;
    if (all_alone) {
        out.clue = "wide";
        for (std::size_t i = 0; i < n; ++i) {
            out.spread_of[i] = static_cast<int>(i);
            out.spreads.push_back({static_cast<int>(i), -1, true, false});
        }
        return out;
    }

    // ── plain alternation: the first page on the right, a wide one is L + R ─
    const auto after = [&](std::size_t i, Side s) { return wide[i] ? Side::Left : other(s); };
    std::vector<Side> plain(n);
    {
        Side s = first_left ? Side::Left : Side::Right;
        for (std::size_t i = 0; i < n; ++i) {
            plain[i] = wide[i] ? Side::None : s;
            s = after(i, s);
        }
    }

    // ── what the clues say ──────────────────────────────────────────────────
    std::vector<Side> known(n, Side::None);
    std::size_t heard = 0;
    for (std::size_t i = 0; i < n; ++i)
        if (out.folio[i].n && !wide[i]) { known[i] = side_of(out.folio[i].n); ++heard; }
    if (heard >= 3) out.clue = "folios";
    else {
        known.assign(n, Side::None);
        // Labels count when the maker set them: plain 1, 2, 3 says nothing.
        bool set = false;
        std::size_t read = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto& l = pages[i].label;
            const auto a = arabic(l);
            const auto v = a ? a : roman_value(l);
            if (!l.empty() && l != std::to_string(i + 1)) set = true;
            if (v && !wide[i]) { known[i] = side_of(*v); ++read; }
        }
        if (set && read >= 3) out.clue = "labels";
        else {
            known = margin_sides(pages, wide, plain);
            out.clue = std::any_of(known.begin(), known.end(), [](Side s) { return s != Side::None; })
                           ? "margins" : "plain";
        }
    }

    // ── fill the gaps. Between two known pages that do not alternate into each
    // other something is missing; it goes right after the first of them: the
    // page there prints no number because it opens a chapter, and chapters open
    // where the blank made room for them. ───────────────────────────────────
    std::vector<Side> side = plain;
    std::size_t first = 0;
    while (first < n && known[first] == Side::None) ++first;
    if (first < n) {
        // Back from the first known page to the start.
        side[first] = known[first];
        for (std::size_t i = first; i-- > 0;) {
            if (wide[i]) { side[i] = Side::None; continue; }
            side[i] = wide[i + 1] ? Side::Right : other(side[i + 1]);
        }
        // The cover keeps its place: the slip is behind it.
        if (first > 0 && !wide[0]) side[0] = plain[0];
        Side s = known[first];
        std::size_t last = first;
        for (std::size_t i = first + 1; i < n; ++i) {
            s = after(i - 1, s);
            if (wide[i]) { side[i] = Side::None; continue; }
            if (known[i] != Side::None && known[i] != s) {
                Side back = known[i];   // re-seat the pages between
                for (std::size_t k = i; k > last; --k) {
                    if (wide[k]) { side[k] = Side::None; back = Side::Right; }
                    else { side[k] = back; back = other(back); }
                }
                s = known[i];
            } else {
                side[i] = s;
            }
            if (known[i] != Side::None) last = i;
        }
    }

    // ── the reader's shifts, over everything ────────────────────────────────
    std::vector<int> sh = shifts;
    std::sort(sh.begin(), sh.end());
    std::size_t k = 0;
    bool flip = false;
    for (std::size_t i = 0; i < n; ++i) {
        while (k < sh.size() && sh[k] <= static_cast<int>(i)) {
            if (sh[k] == static_cast<int>(i)) flip = !flip;
            ++k;
        }
        if (flip) side[i] = other(side[i]);
    }

    // ── lay them out ────────────────────────────────────────────────────────
    out.side = side;
    for (std::size_t i = 0; i < n; ++i) {
        const int p = static_cast<int>(i);
        if (wide[i]) out.spreads.push_back({p, -1, true, false});
        else if (side[i] == Side::Left) out.spreads.push_back({p, -1, false, false});
        else if (!out.spreads.empty() && !out.spreads.back().wide && out.spreads.back().right < 0)
            out.spreads.back().right = p;
        else out.spreads.push_back({-1, p, false, false});
        out.spread_of[i] = static_cast<int>(out.spreads.size()) - 1;
    }
    // An empty side inside the book is a missing blank; outside the covers it
    // is just the desk.
    for (std::size_t i = 0; i < out.spreads.size(); ++i) {
        auto& s = out.spreads[i];
        if (s.wide || (s.left >= 0 && s.right >= 0)) continue;
        s.blank = !(i == 0 && s.left < 0) && !(i + 1 == out.spreads.size() && s.right < 0);
    }
    return out;
}

Folio page_number(const Pairing& p, int page) {
    const int n = static_cast<int>(p.folio.size());
    if (page < 0 || page >= n) return {};
    if (p.folio[std::size_t(page)].n) return p.folio[std::size_t(page)];
    for (int k = 1; k <= 3 && page + k < n; ++k) {
        const Folio& f = p.folio[std::size_t(page + k)];
        if (p.side[std::size_t(page + k)] == Side::None) return {};
        if (f.n) return f.n > k ? Folio{f.n - k, f.roman} : Folio{};
    }
    return {};
}

std::vector<int> toggled_shift(std::vector<int> shifts, int page) {
    const auto it = std::find(shifts.begin(), shifts.end(), page);
    if (it != shifts.end()) shifts.erase(it);
    else shifts.push_back(page);
    std::sort(shifts.begin(), shifts.end());
    return shifts;
}

namespace { constexpr const char* kPagePath = "pdf-page/"; }

std::string page_path(int index) { return kPagePath + std::to_string(index + 1); }

std::optional<int> page_index(const std::string& path) {
    const std::string pre = kPagePath;
    if (path.rfind(pre, 0) != 0) return std::nullopt;
    int v = 0;
    const char *b = path.data() + pre.size(), *e = path.data() + path.size();
    auto [p, ec] = std::from_chars(b, e, v);
    if (ec != std::errc{} || p != e || v < 1) return std::nullopt;
    return v - 1;
}

std::string clean_pdf_title(const std::string& title) {
    const std::string t = trim(title), l = lower(t);
    if (l.empty() || l.rfind("untitled", 0) == 0 || l.rfind("microsoft ", 0) == 0) return {};
    for (const char* ext : {".doc", ".docx", ".rtf", ".odt", ".txt", ".pdf", ".indd", ".qxd", ".qxp", ".pmd",
                            ".tif", ".tiff", ".jpg", ".ps", ".dvi", ".tex"}) {
        const std::string e = ext;
        if (l.size() > e.size() && l.compare(l.size() - e.size(), e.size(), e) == 0) return {};
    }
    if (std::none_of(t.begin(), t.end(), [](unsigned char c) { return std::isalpha(c) || c >= 0x80; })) return {};
    return t;
}

}  // namespace kaflip::core
