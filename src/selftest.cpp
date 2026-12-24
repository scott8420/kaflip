// kaflip_selftest -- the headless core harness.
//
// A seed is only trustworthy if its paradigms are EXERCISED, not just described
// (CANON: "a claim in the doc isn't a fact until a consumer exercises it"). This
// runs the GTK-free core with no display, so a future you can trust the pump and
// the mapping before wiring any widget on top:
//   * Recents  -- move-to-front + trim + the JSON round-trip with stale-prune;
//   * TextMap  -- forward(selection) -> inverse(map_range) round-trips byte-exact
//                 across single-line / multi-line / cross-paragraph / UTF-8, and
//                 chrome lines are never landed on.
//
//   cmake --build build --target kaflip_selftest && ./build/kaflip_selftest

#include "core/Recents.hpp"
#include "core/Shortcuts.hpp"
#include "core/Stones.hpp"
#include "core/Undo.hpp"
#include "core/TextMap.hpp"
#include "core/Zip.hpp"
#include "core/Epub.hpp"
#include "core/Paging.hpp"
#include "core/Tabs.hpp"
#include "core/Library.hpp"
#include "core/Pairing.hpp"   // s016
#include "core/ReadingStyle.hpp"
#include "core/Progress.hpp"
#include "core/Proof.hpp"
#include "core/Convert.hpp"
#include "core/ZipWrite.hpp"
#include <pugixml.hpp>
#include <fstream>
#include <set>
#include <chrono>
#include <unistd.h>
#include <map>

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace core = kaflip::core;

namespace {
int g_pass = 0, g_fail = 0;
void check(const std::string& name, bool ok, const std::string& detail = "") {
    if (ok) { ++g_pass; std::cout << "  PASS  " << name; }
    else    { ++g_fail; std::cout << "  FAIL  " << name; }
    if (!detail.empty()) std::cout << "  (" << detail << ")";
    std::cout << "\n";
}

// The FORWARD mapping, mirroring what a viewer's selection() would do: a
// (al,ac)-(cl,cc) mark -> V byte endpoints -> codepoint range + quote. Returns
// the byte endpoints too, so the round-trip through map_range can be exact.
struct Fwd { int cp_start, cp_end, bstart, bend; std::string quote, V; };
Fwd forward(const std::vector<core::FlatLine>& flat, int al, int ac, int cl, int cc) {
    std::vector<int> off;
    std::string V = core::visible_text(flat, off);
    int bstart = off[static_cast<std::size_t>(al)] +
                 std::min(ac, static_cast<int>(flat[static_cast<std::size_t>(al)].text.size()));
    int bend   = off[static_cast<std::size_t>(cl)] +
                 std::min(cc, static_cast<int>(flat[static_cast<std::size_t>(cl)].text.size()));
    std::string quote = V.substr(static_cast<std::size_t>(bstart),
                                 static_cast<std::size_t>(bend - bstart));
    int cps = core::utf8_length(V.substr(0, static_cast<std::size_t>(bstart)));
    int cpe = cps + core::utf8_length(quote);
    return {cps, cpe, bstart, bend, quote, V};
}

// Assert map_range inverts forward(): endpoints mapped back through byte_off
// reproduce the forward byte endpoints and reconstruct the same quote.
void roundtrip(const std::vector<core::FlatLine>& flat,
               int al, int ac, int cl, int cc, const std::string& what) {
    Fwd f = forward(flat, al, ac, cl, cc);
    std::vector<int> off;
    (void)core::visible_text(flat, off);
    core::LineCol s, e;
    const bool ok = core::map_range(flat, f.cp_start, f.cp_end, s, e);
    check("textmap: " + what + " maps", ok);
    if (!ok) return;
    const int rb0 = off[static_cast<std::size_t>(s.line)] + s.col;
    const int rb1 = off[static_cast<std::size_t>(e.line)] + e.col;
    check("textmap: " + what + " round-trips byte-exact",
          rb0 == f.bstart && rb1 == f.bend,
          std::to_string(rb0) + "," + std::to_string(rb1) +
          " vs " + std::to_string(f.bstart) + "," + std::to_string(f.bend));
    check("textmap: " + what + " reconstructs quote",
          f.V.substr(static_cast<std::size_t>(rb0),
                     static_cast<std::size_t>(rb1 - rb0)) == f.quote);
}

// ── A test-only zip WRITER (s002) ──────────────────────────────────────────
// The fixtures are built in code, so a test reads as the archive it checks and
// no binary file has to ride in the repo. method 0 = stored, 8 = deflate.
struct ZEnt { std::string name, data; int method = 8; };
void put16(std::string& o, unsigned v) { o += char(v & 0xff); o += char((v >> 8) & 0xff); }
void put32(std::string& o, unsigned long v) { put16(o, unsigned(v & 0xffff)); put16(o, unsigned((v >> 16) & 0xffff)); }
std::string deflate_raw(const std::string& in) {
    z_stream zs{};
    deflateInit2(&zs, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&zs, static_cast<uLong>(in.size())), '\0');
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    zs.next_out = reinterpret_cast<Bytef*>(out.data());
    zs.avail_out = static_cast<uInt>(out.size());
    deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}
std::string make_zip(const std::vector<ZEnt>& ents, const std::string& comment = "") {
    std::string body, cd;
    for (const auto& e : ents) {
        const unsigned long crc = crc32(0L, reinterpret_cast<const Bytef*>(e.data.data()),
                                        static_cast<uInt>(e.data.size()));
        const std::string payload = e.method == 8 ? deflate_raw(e.data) : e.data;
        const unsigned long off = body.size();
        put32(body, 0x04034b50); put16(body, 20); put16(body, 0); put16(body, unsigned(e.method));
        put16(body, 0); put16(body, 0); put32(body, crc);
        put32(body, payload.size()); put32(body, e.data.size());
        put16(body, unsigned(e.name.size())); put16(body, 0);
        body += e.name; body += payload;
        put32(cd, 0x02014b50); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, unsigned(e.method));
        put16(cd, 0); put16(cd, 0); put32(cd, crc);
        put32(cd, payload.size()); put32(cd, e.data.size());
        put16(cd, unsigned(e.name.size())); put16(cd, 0); put16(cd, 0);
        put16(cd, 0); put16(cd, 0); put32(cd, 0); put32(cd, off);
        cd += e.name;
    }
    std::string out = body + cd;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
    put16(out, unsigned(ents.size())); put16(out, unsigned(ents.size()));
    put32(out, cd.size()); put32(out, body.size());
    put16(out, unsigned(comment.size())); out += comment;
    return out;
}

// A small, well-formed EPUB 3: the OPF in OEBPS/ with a prefixed namespace
// (opf:), a chapter in a subfolder, a non-linear item, a dangling idref, a
// file name with a space, and an image.
const char* kContainer =
    "<?xml version=\"1.0\"?><container version=\"1.0\" "
    "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles>"
    "<rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
    "</rootfiles></container>";
const char* kOpf =
    "<?xml version=\"1.0\"?><opf:package xmlns:opf=\"http://www.idpf.org/2007/opf\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" version=\"3.0\">"
    "<opf:metadata><dc:title>Tapper  </dc:title><dc:creator>Scott</dc:creator>"
    "<dc:creator>Second Author</dc:creator><dc:language>en</dc:language>"
    "<dc:identifier>urn:test:1</dc:identifier></opf:metadata>"
    "<opf:manifest>"
    "<opf:item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
    "<opf:item id=\"c1\" href=\"Text/ch%201.xhtml\" media-type=\"application/xhtml+xml\"/>"
    "<opf:item id=\"c2\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
    "<opf:item id=\"note\" href=\"Text/note.xhtml\" media-type=\"application/xhtml+xml\"/>"
    "<opf:item id=\"img\" href=\"Images/cover.png\" media-type=\"image/png\" properties=\"cover-image\"/>"
    "<opf:item id=\"css\" href=\"Styles/book.css\" media-type=\"text/css\"/>"
    "</opf:manifest><opf:spine>"
    "<opf:itemref idref=\"c1\"/><opf:itemref idref=\"ghost\"/>"
    "<opf:itemref idref=\"c2\"/><opf:itemref idref=\"note\" linear=\"no\"/>"
    "</opf:spine></opf:package>";
const std::string kCh1 = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><p>One. "
                         + std::string(400, 'x') + "</p></body></html>";
const std::string kPng = std::string("\x89PNG\r\n\x1a\n", 8) + std::string("\0\x01\x02\xff", 4);
std::vector<ZEnt> good_epub() {
    return {
        {"mimetype", "application/epub+zip", 0},
        {"META-INF/", "", 0},
        {"META-INF/container.xml", kContainer, 8},
        {"OEBPS/content.opf", kOpf, 8},
        {"OEBPS/nav.xhtml", "<html/>", 8},
        {"OEBPS/Text/ch 1.xhtml", kCh1, 8},
        {"OEBPS/Text/ch2.xhtml", "<html/>", 0},
        {"OEBPS/Text/note.xhtml", "<html/>", 8},
        {"OEBPS/Images/cover.png", kPng, 0},
        {"OEBPS/Styles/book.css", "p{}", 8},
    };
}
}  // namespace

int main() {
    std::cout << "kaflip_selftest -- recents pump + textmap mapping\n";

    // ── Undo -- the one door, two pictures, gestures, merging (s046) ──────────
    {
        std::cout << "\n-- undo --\n";
        using core::Stones;
        using core::Stone;
        using Clock = core::StoneJournal::Clock;
        using SnapMap = std::vector<std::pair<std::string, Stone>>;
        const auto snap = [](const Stones& s) {
            SnapMap out;
            for (const auto& id : s.ids()) out.emplace_back(id, *s.get(id));
            return out;
        };
        const auto names = [](const Stones& s) {
            std::string out;
            for (const auto& id : s.ids()) out += s.get(id)->name + ",";
            return out;
        };
        // A fixture: three stones, LOADED (not a user choice -- not undoable).
        struct Fix {
            Stones s;
            core::StoneJournal j{s};
            std::vector<std::string> sel;
            Fix() {
                s.set_door([this] { return j.open(); });
                j.set_selection_source([this] { return sel; });
                Stones::Loading load(s);
                for (const char* n : {"Ruby", "Jade", "Onyx"}) {
                    const auto id = s.fresh_id();
                    s.put(id, Stone{n, 3, s.pos_after({})});
                }
            }
        };

        // THE GATE. Every verb the page offers, from a fresh fixture: nothing
        // written with the door shut; at least one step; undoing them all puts
        // the model back exactly; redoing them all reproduces the result.
        for (const auto& v : core::stones::verbs()) {
            Fix f;
            const auto first = f.s.ids().front();
            const auto before = snap(f.s);
            v.run(f.j, f.s, first);
            const auto after = snap(f.s);
            const auto steps = f.j.size();
            check("gate/" + v.name + ": through the one door", f.s.strays() == 0,
                  std::to_string(f.s.strays()) + " stray write(s)");
            check("gate/" + v.name + ": is a step", steps > 0 && !(after == before));
            for (std::size_t i = 0; i < steps; ++i) f.j.undo();
            check("gate/" + v.name + ": undo puts it back exactly", snap(f.s) == before);
            for (std::size_t i = 0; i < steps; ++i) f.j.redo();
            check("gate/" + v.name + ": redo reproduces it", snap(f.s) == after);
        }
        {   // ...and the gate bites: a write around the door is counted.
            Fix f;
            const auto id = f.s.ids().front();
            f.s.put(id, Stone{"sneaky", 3, 0.5});
            check("gate: a write around the door is a stray", f.s.strays() == 1);
        }

        {   // Delete comes back whole, in its place, under its id, selected.
            Fix f;
            const auto ids = f.s.ids();
            f.sel = {ids[1]};
            core::stones::remove(f.j, f.s, ids[1]);
            f.sel = {ids[2]};      // the UI selects the neighbour...
            f.j.reselect(f.sel);   // ...and tells the step
            check("delete: gone", names(f.s) == "Ruby,Onyx,", names(f.s));
            check("delete: the label names it", f.j.undo_label() == "Delete “Jade”", f.j.undo_label());
            const auto r = f.j.undo();
            check("delete: undo -- back in its place", names(f.s) == "Ruby,Jade,Onyx,", names(f.s));
            check("delete: undo -- the same id", f.s.ids()[1] == ids[1]);
            check("delete: undo hands back its selection", r.selection == std::vector<std::string>{ids[1]});
            const auto r2 = f.j.redo();
            check("delete: redo -- gone again, the neighbour selected",
                  names(f.s) == "Ruby,Onyx," && r2.selection == std::vector<std::string>{ids[2]});
        }

        {   // Created records: undo removes, redo brings back the same id.
            Fix f;
            const auto first = f.s.ids()[0];
            const auto made = core::stones::add(f.j, f.s, "Opal", first);
            check("add: just after the one given", names(f.s) == "Ruby,Opal,Jade,Onyx,", names(f.s));
            f.j.undo();
            check("add: undone", !f.s.get(made));
            f.j.redo();
            check("add: redone, same id, same place", f.s.get(made) && names(f.s) == "Ruby,Opal,Jade,Onyx,");
        }

        {   // A no-op is not a step.
            Fix f;
            const auto id = f.s.ids()[0];
            core::stones::rename(f.j, f.s, id, "Ruby");
            core::stones::remove(f.j, f.s, "nope");
            core::stones::move_up(f.j, f.s, id);   // already first
            check("no-op: nothing kept", f.j.size() == 0 && !f.j.can_undo());
        }

        {   // Merging: arrows on the slider fold into one step inside the window.
            Fix f;
            const auto id = f.s.ids()[0];
            const auto t0 = Clock::now();
            core::stones::resize(f.j, f.s, id, 4);
            f.j.run("Size", {id}, [&] { auto v = *f.s.get(id); v.size = 5; f.s.put(id, v); }, "size:" + id,
                    t0 + std::chrono::milliseconds(400));
            f.j.run("Size", {id}, [&] { auto v = *f.s.get(id); v.size = 6; f.s.put(id, v); }, "size:" + id,
                    t0 + std::chrono::milliseconds(800));
            check("merge: three presses, one step", f.j.size() == 1, std::to_string(f.j.size()));
            f.j.run("Size", {id}, [&] { auto v = *f.s.get(id); v.size = 7; f.s.put(id, v); }, "size:" + id,
                    t0 + std::chrono::seconds(10));
            check("merge: after the window, a new step", f.j.size() == 2);
            f.j.undo();
            f.j.undo();
            check("merge: two undos, back to the start", f.s.get(id)->size == 3);
            // Another stone's key never merges into this one's step.
            Fix g;
            const auto a = g.s.ids()[0], b = g.s.ids()[1];
            core::stones::resize(g.j, g.s, a, 5);
            core::stones::resize(g.j, g.s, b, 5);
            check("merge: a different key is a different step", g.j.size() == 2);
            // Nor into a step that was undone.
            core::stones::resize(g.j, g.s, b, 6);
            g.j.undo();
            core::stones::resize(g.j, g.s, b, 7);
            check("merge: never into an undone step", g.j.size() == 2 && g.j.can_undo() && !g.j.can_redo());
            // Back to where it started inside the window: the step goes away.
            Fix h;
            const auto c = h.s.ids()[0];
            core::stones::resize(h.j, h.s, c, 4);
            core::stones::resize(h.j, h.s, c, 3);
            check("merge: there and back again is no step", h.j.size() == 0);
        }

        {   // A gesture is one step, however many writes the drag made.
            Fix f;
            const auto id = f.s.ids()[0];
            core::stones::drag_begin(f.j, f.s, id);
            for (int n = 4; n <= 9; ++n) core::stones::drag_to(f.j, f.s, id, n);
            check("gesture: open while dragging", f.j.in_gesture() && f.j.size() == 0);
            core::stones::drag_end(f.j);
            check("gesture: a six-write drag is one step", f.j.size() == 1 && f.s.get(id)->size == 9);
            f.j.undo();
            check("gesture: one undo, back to the start", f.s.get(id)->size == 3);
            // Escape mid-drag: back, and nothing kept.
            core::stones::drag_begin(f.j, f.s, id);
            core::stones::drag_to(f.j, f.s, id, 7);
            f.j.cancel();
            check("gesture: cancel puts it back and keeps nothing",
                  f.s.get(id)->size == 3 && !f.j.in_gesture() && f.j.can_redo());
            // Ctrl+Z mid-drag: the drag becomes a step, then is undone.
            core::stones::drag_begin(f.j, f.s, id);
            core::stones::drag_to(f.j, f.s, id, 2);
            f.j.undo();
            check("gesture: undo mid-drag closes the drag, then undoes it",
                  !f.j.in_gesture() && f.s.get(id)->size == 3 && f.j.can_redo());
            check("gesture: no stray writes", f.s.strays() == 0);
        }

        {   // A new step forgets the redo branch; Move keeps both stones in one step.
            Fix f;
            const auto ids = f.s.ids();
            core::stones::move_down(f.j, f.s, ids[0]);
            check("move: one step for both stones", f.j.size() == 1 && names(f.s) == "Jade,Ruby,Onyx,", names(f.s));
            f.j.undo();
            check("move: undone", names(f.s) == "Ruby,Jade,Onyx,");
            core::stones::rename(f.j, f.s, ids[2], "Coal");
            check("redo branch: a new step forgets it", !f.j.can_redo() && f.j.size() == 1);
        }

        {   // The cap: the oldest step falls off; the newest still undoes.
            Fix f;
            const auto id = f.s.ids()[0];
            for (std::size_t i = 0; i < core::StoneJournal::kMax + 20; ++i)
                core::stones::rename(f.j, f.s, id, "n" + std::to_string(i));
            check("cap: kMax steps kept", f.j.size() == core::StoneJournal::kMax);
            f.j.undo();
            check("cap: the newest still undoes", f.s.get(id)->name == "n" + std::to_string(core::StoneJournal::kMax + 18));
        }

        {   // on_change: the UI hears every journal change (labels, greying).
            Fix f;
            int heard = 0;
            f.j.set_on_change([&] { ++heard; });
            core::stones::rename(f.j, f.s, f.s.ids()[0], "X");
            f.j.undo();
            f.j.redo();
            f.j.clear();
            check("on_change: step, undo, redo, clear -- four", heard == 4, std::to_string(heard));
        }
    }
    // ── Zip (s002) ───────────────────────────────────────────────────────────
    {
        std::cout << "\n-- zip --\n";
        const std::string big(5000, 'q');
        core::Zip z;
        const bool ok = z.open_bytes(make_zip({{"a.txt", "hello", 0}, {"dir/", "", 0},
                                               {"dir/b.txt", big, 8}}, "a trailing comment"));
        check("zip: opens (with an archive comment)", ok, z.error());
        check("zip: directory entries are skipped", z.entries().size() == 2);
        auto a = z.read("a.txt");
        check("zip: stored entry reads back", a && *a == "hello");
        auto b = z.read("dir/b.txt");
        check("zip: deflated entry inflates back", b && *b == big);
        check("zip: deflate really compressed it", z.find("dir/b.txt")->comp_size < 200);
        check("zip: a missing entry is nullopt + error", !z.read("nope") && !z.error().empty());

        std::string bad = make_zip({{"a.txt", "hello", 0}});
        bad[30 + 5] = 'j';   // flip a payload byte; the CRC no longer matches
        core::Zip zb;
        check("zip: corrupt bytes still open", zb.open_bytes(bad));
        check("zip: ...but fail the CRC on read", !zb.read("a.txt") &&
              zb.error().find("CRC") != std::string::npos, zb.error());

        std::string odd = make_zip({{"a.txt", "hello", 0}});
        odd[8] = 12;   // local header method -> bzip2; the CD still says stored
        const auto cdm = odd.find("PK\x01\x02");
        odd[cdm + 10] = 12;
        core::Zip zo;
        zo.open_bytes(odd);
        check("zip: an unsupported method is reported", !zo.read("a.txt") &&
              zo.error().find("method 12") != std::string::npos, zo.error());

        core::Zip zn;
        check("zip: plain text is not a zip", !zn.open_bytes(std::string(100, 'z')));
        const std::string full = make_zip({{"a.txt", "hello", 8}});
        check("zip: a truncated archive is refused", !zn.open_bytes(full.substr(0, full.size() - 10)));
    }

    // ── EPUB paths + the URI scheme (s002) ────────────────────────────────────
    {
        std::cout << "\n-- epub paths --\n";
        check("path: normalize folds . and ..",
              core::normalize_path("OEBPS/./Text/../Images//a.png") == "OEBPS/Images/a.png");
        check("path: normalize never climbs above the root", core::normalize_path("../../a") == "a");
        check("path: dir_of", core::dir_of("OEBPS/Text/c.xhtml") == "OEBPS/Text/" && core::dir_of("c") == "");
        check("href: relative to the file's folder",
              core::resolve_href("OEBPS/content.opf", "Text/c1.xhtml") == "OEBPS/Text/c1.xhtml");
        check("href: .. climbs out of a subfolder",
              core::resolve_href("OEBPS/Text/c1.xhtml", "../Images/a.png") == "OEBPS/Images/a.png");
        check("href: fragment and query are stripped",
              core::resolve_href("OEBPS/Text/c1.xhtml", "c2.xhtml?x=1#sec") == "OEBPS/Text/c2.xhtml");
        check("href: a bare #frag is the same file",
              core::resolve_href("OEBPS/Text/c1.xhtml", "#top") == "OEBPS/Text/c1.xhtml");
        check("href: percent escapes decode",
              core::resolve_href("OPS/a.xhtml", "ch%201.xhtml") == "OPS/ch 1.xhtml");
        check("href: http and mailto are outside the book",
              core::resolve_href("a.xhtml", "https://x.org/a").empty() &&
              core::resolve_href("a.xhtml", "mailto:s@x.org").empty());
        check("encode/decode round-trip",
              core::percent_decode(core::percent_encode_path("OEBPS/ch 1 é#.xhtml")) == "OEBPS/ch 1 é#.xhtml");
        const std::string u = core::book_uri(7, "OEBPS/Text/ch 1.xhtml");
        check("uri: built", u == "kaflip-book://b7/OEBPS/Text/ch%201.xhtml", u);
        auto pu = core::parse_book_uri(u + "#sec2");
        check("uri: parses back (token, path, no fragment)",
              pu && pu->token == 7 && pu->path == "OEBPS/Text/ch 1.xhtml");
        check("uri: other schemes and bad hosts are refused",
              !core::parse_book_uri("https://b7/a") && !core::parse_book_uri("kaflip-book://x7/a") &&
              !core::parse_book_uri("kaflip-book://b/a"));
        check("media type from the extension",
              core::media_type_for_ext("a/B.XHTML") == "application/xhtml+xml" &&
              core::media_type_for_ext("f.woff2") == "font/woff2" &&
              core::media_type_for_ext("noext") == "application/octet-stream");
    }

    // ── EPUB: container -> OPF -> metadata, manifest, spine (s002) ────────────
    {
        std::cout << "\n-- epub --\n";
        core::Book b;
        const bool ok = b.open_bytes(make_zip(good_epub()));
        check("epub: opens", ok, b.error());
        check("epub: OPF found through container.xml", b.opf_path() == "OEBPS/content.opf");
        check("epub: title (trimmed, prefixed dc:)", b.meta().title == "Tapper", b.meta().title);
        check("epub: both creators, in order", b.meta().creators ==
              std::vector<std::string>{"Scott", "Second Author"});
        check("epub: language + identifier", b.meta().language == "en" &&
              b.meta().identifier == "urn:test:1");
        check("epub: manifest has all six items", b.manifest().size() == 6);
        check("epub: spine skips the dangling idref", b.spine().size() == 3);
        check("epub: spine order + resolved, decoded paths",
              b.spine().size() == 3 && b.spine()[0].path == "OEBPS/Text/ch 1.xhtml" &&
              b.spine()[1].path == "OEBPS/Text/ch2.xhtml");
        check("epub: linear=no is kept and marked",
              b.spine().size() == 3 && !b.spine()[2].linear && b.spine()[0].linear);
        check("epub: spine_index_of ignores the fragment",
              b.spine_index_of("OEBPS/Text/ch2.xhtml#p3") == 1 && b.spine_index_of("OEBPS/nav.xhtml") == -1);
        auto c1 = b.read(b.spine()[0].path);
        check("epub: a chapter reads back byte-exact", c1 && *c1 == kCh1);
        auto png = b.read("OEBPS/Images/cover.png");
        check("epub: binary (an image) reads back byte-exact", png && *png == kPng);
        check("epub: media type from the manifest", b.media_type_of("OEBPS/Images/cover.png") == "image/png");
        check("epub: media type falls back to the extension",
              b.media_type_of("OEBPS/Fonts/x.otf") == "font/otf");
        const std::string uri = core::book_uri(3, b.spine()[0].path);
        auto back = core::parse_book_uri(uri);
        check("epub: spine -> uri -> spine round-trips",
              back && b.spine_index_of(back->path) == 0, uri);

        // Failures are reported, never a half-open book.
        auto without = [](const std::string& drop) {
            std::vector<ZEnt> v;
            for (auto& e : good_epub()) if (e.name != drop) v.push_back(e);
            return v;
        };
        core::Book f1;
        check("epub: no container.xml -> refused",
              !f1.open_bytes(make_zip(without("META-INF/container.xml"))) && !f1.error().empty(), f1.error());
        core::Book f2;
        check("epub: container names a missing OPF -> refused",
              !f2.open_bytes(make_zip(without("OEBPS/content.opf"))), f2.error());
        auto v3 = without("OEBPS/content.opf");
        v3.push_back({"OEBPS/content.opf", "<package><metadata>", 8});
        core::Book f3;
        check("epub: malformed OPF -> refused with the reason",
              !f3.open_bytes(make_zip(v3)) && f3.error().find("well-formed") != std::string::npos, f3.error());
        auto v4 = without("OEBPS/content.opf");
        v4.push_back({"OEBPS/content.opf", "<package><manifest/><spine/></package>", 8});
        core::Book f4;
        check("epub: empty spine -> refused",
              !f4.open_bytes(make_zip(v4)) && f4.error().find("empty spine") != std::string::npos, f4.error());
        core::Book f5;
        check("epub: a missing file on disk -> refused", !f5.open("/nonexistent/x.epub"));
    }
    // ── Paging: turns, the column sheet, the page's report (s003) ────────────
    {
        std::cout << "\n-- paging --\n";
        using K = core::Turn::Kind;
        using core::Land;
        auto fw = core::turn_forward, bk = core::turn_back;
        check("turn: forward within the chapter", fw(2, 5, 7) == core::Turn{K::Page, 3, Land::First});
        check("turn: forward off the last page -> next chapter, first page",
              fw(4, 5, 7) == core::Turn{K::Chapter, 7, Land::First});
        check("turn: forward at the end of the book does nothing", fw(4, 5, -1).kind == K::None);
        check("turn: back within the chapter", bk(3, 5, 1) == core::Turn{K::Page, 2, Land::First});
        check("turn: back off page one -> previous chapter, LAST page",
              bk(0, 5, 1) == core::Turn{K::Chapter, 1, Land::Last});
        check("turn: back at the start of the book does nothing", bk(0, 5, -1).kind == K::None);
        check("turn: a one-page chapter hands off both ways",
              fw(0, 1, 4).kind == K::Chapter && bk(0, 1, 2).kind == K::Chapter);
        check("turn: nothing while the page has not reported (count 0)",
              fw(0, 0, 4).kind == K::None && bk(0, 0, 2).kind == K::None);

        const std::string css = core::pagination_css({48, 40, 760});
        const std::string X = "max(48px, calc((100vw - 760px) / 2))";
        check("css: columns one viewport apart (width = 100vw - 2x, gap = 2x)",
              css.find("column-width: calc(100vw - calc(2 * " + X + "))") != std::string::npos &&
              css.find("column-gap: calc(2 * " + X + ")") != std::string::npos, css);
        check("css: body padding is y x, x growing past the line cap",
              css.find("padding: 40px " + X + " !important") != std::string::npos);
        check("css: the root does not scroll", css.find("overflow: hidden !important") != std::string::npos);
        check("css: images held inside one page",
              css.find("max-height: calc(100vh - 80px)") != std::string::npos);

        const std::string spread = core::pagination_css({48, 40, 760, true});
        check("css: a spread is two columns, the cap per page (50vw)",
              spread.find("column-count: 2 !important") != std::string::npos &&
              spread.find("calc((50vw - 760px) / 2)") != std::string::npos, spread);

        auto r = core::parse_page_report("3/11");
        check("report: parses", r && r->page == 3 && r->count == 11);
        check("report: junk refused",
              !core::parse_page_report("") && !core::parse_page_report("3") &&
              !core::parse_page_report("/4") && !core::parse_page_report("3/") &&
              !core::parse_page_report("a/4") && !core::parse_page_report("3/4x") &&
              !core::parse_page_report("-1/4"));
        check("report: impossible numbers refused",
              !core::parse_page_report("0/0") && !core::parse_page_report("4/4"));
        // s008: the place in the text rides along.
        auto rp = core::parse_page_report("3/11@1200,1585,1230\tIt was a dark night");
        check("report: place + snippet", rp && rp->page == 3 && rp->count == 11 && rp->start == 1200 &&
              rp->end == 1585 && rp->mark == 1230 && rp->snippet == "It was a dark night");
        auto rn = core::parse_page_report("0/1@0,0,0");
        check("report: an empty chapter's place, no snippet", rn && rn->end == 0 && rn->snippet.empty());
        check("report: old form leaves the place unknown", r && r->start == -1 && r->mark == -1);
        check("report: bad places refused",
              !core::parse_page_report("3/11@1,2") && !core::parse_page_report("3/11@5,2,3") &&
              !core::parse_page_report("3/11@a,2,3") && !core::parse_page_report("3/11@-1,2,3") &&
              !core::parse_page_report("3/11@1,2,3,4") && !core::parse_page_report("9/4@1,2,3"));
    }
    // ── Tabs: the rail's one list (s004) ──────────────────────────────────────
    {
        std::cout << "\n-- tabs --\n";
        std::set<std::string> ids;
        bool shaped = true;
        for (const auto& t : core::tab_registry()) {
            ids.insert(std::string(t.id));
            if (t.title.empty() || t.icon.empty() || t.css.empty()) shaped = false;
            if (std::string(t.icon).rfind("kaflip-tab-", 0) != 0 ||
                std::string(t.icon).find("-symbolic") == std::string::npos) shaped = false;
            if (std::string(t.css).rfind("tab-", 0) != 0) shaped = false;
        }
        check("tabs: ids unique", ids.size() == core::tab_registry().size());
        check("tabs: every page has a title, a bundled symbolic glyph and a colour class", shaped);
        check("tabs: the Library is first", !core::tab_registry().empty() && core::tab_registry().front().id == "library");
        check("tabs: find_tab", core::find_tab("recents") && !core::find_tab("nope"));
    }
    // ── TOC: EPUB 3 nav, EPUB 2 NCX, which entry am I in (s008) ──────────────
    {
        std::cout << "\n-- toc --\n";
        const std::string nav =
            "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\" "
            "xmlns:epub=\"http://www.idpf.org/2007/ops\"><body>"
            "<nav epub:type=\"landmarks\"><ol><li><a href=\"Text/ch2.xhtml\">Start</a></li></ol></nav>"
            "<nav epub:type=\"toc\" id=\"toc\"><h1>Contents</h1><ol>"
            "<li><a href=\"Text/ch%201.xhtml\">  Chapter\n   <em>One</em> </a>"
            "  <ol><li><a href=\"Text/ch%201.xhtml#s2\">A part</a></li></ol></li>"
            "<li><span>Part Two</span><ol>"
            "<li><a href=\"Text/ch2.xhtml#top%20x\">Chapter Two</a></li></ol></li>"
            "<li><a href=\"http://example.com/\">Web</a></li>"
            "</ol></nav></body></html>";
        const auto t = core::parse_nav(nav, "OEBPS/nav.xhtml");
        check("toc nav: the toc nav, not landmarks", t.size() == 5 && t[0].title == "Chapter One",
              t.empty() ? "empty" : t[0].title);
        if (t.size() == 5) {
            check("toc nav: href resolved + decoded, no fragment",
                  t[0].path == "OEBPS/Text/ch 1.xhtml" && t[0].fragment.empty(), t[0].path);
            check("toc nav: nested -> depth 1, fragment kept",
                  t[1].depth == 1 && t[1].fragment == "s2" && t[1].title == "A part");
            check("toc nav: a span heading has no path", t[2].title == "Part Two" && t[2].path.empty());
            check("toc nav: fragment percent-decoded", t[3].fragment == "top x" && t[3].depth == 1, t[3].fragment);
            check("toc nav: a web link is not a book path", t[4].path.empty());
        }
        check("toc nav: malformed -> empty", core::parse_nav("<html><nav>", "x").empty());
        check("toc nav: no nav -> empty", core::parse_nav("<html><body/></html>", "x").empty());
        const std::string untyped = "<html><body><nav><ul><li><a href=\"a.xhtml\">A</a></li></ul></nav></body></html>";
        check("toc nav: an untyped nav, ul -- still read", core::parse_nav(untyped, "t/n.xhtml").size() == 1 &&
              core::parse_nav(untyped, "t/n.xhtml")[0].path == "t/a.xhtml");

        const std::string ncx =
            "<?xml version=\"1.0\"?><ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">"
            "<head/><docTitle><text>T</text></docTitle><navMap>"
            "<navPoint id=\"n1\" playOrder=\"1\"><navLabel><text>One</text></navLabel>"
            "<content src=\"Text/ch%201.xhtml\"/>"
            "<navPoint id=\"n2\" playOrder=\"2\"><navLabel><text> One, part\n two </text></navLabel>"
            "<content src=\"Text/ch%201.xhtml#p2\"/></navPoint></navPoint>"
            "<navPoint id=\"n3\" playOrder=\"3\"><navLabel><text>Two</text></navLabel>"
            "<content src=\"Text/ch2.xhtml\"/></navPoint>"
            "</navMap></ncx>";
        const auto n = core::parse_ncx(ncx, "OEBPS/toc.ncx");
        check("toc ncx: three points in order", n.size() == 3 && n[0].title == "One" && n[2].title == "Two");
        if (n.size() == 3)
            check("toc ncx: nested depth, fragment, collapsed title",
                  n[1].depth == 1 && n[1].fragment == "p2" && n[1].title == "One, part two" &&
                  n[1].path == "OEBPS/Text/ch 1.xhtml", n[1].title);
        check("toc ncx: malformed -> empty", core::parse_ncx("<ncx><navMap>", "x").empty());

        // The Book picks the nav, fills spine indexes.
        auto with = [](const std::string& opf, const std::vector<ZEnt>& extra) {
            std::vector<ZEnt> v;
            for (auto& e : good_epub())
                if (e.name != "OEBPS/content.opf" && e.name != "OEBPS/nav.xhtml") v.push_back(e);
            v.push_back({"OEBPS/content.opf", opf, 8});
            for (auto& e : extra) v.push_back(e);
            return v;
        };
        core::Book b;
        b.open_bytes(make_zip(with(kOpf, {{"OEBPS/nav.xhtml", nav, 8}})));
        check("toc book: EPUB 3 reads the nav", b.toc_source() == "nav" && b.toc().size() == 5, b.toc_source());
        if (b.toc().size() == 5)
            check("toc book: spine indexes (ch1=0, ch2=1, heading -1)",
                  b.toc()[0].spine == 0 && b.toc()[1].spine == 0 && b.toc()[2].spine == -1 &&
                  b.toc()[3].spine == 1 && b.toc()[4].spine == -1);

        const std::string opf2 =
            "<package version=\"2.0\"><metadata/><manifest>"
            "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
            "<item id=\"c1\" href=\"Text/ch%201.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"c2\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "</manifest><spine toc=\"ncx\"><itemref idref=\"c1\"/><itemref idref=\"c2\"/></spine></package>";
        core::Book b2;
        b2.open_bytes(make_zip(with(opf2, {{"OEBPS/toc.ncx", ncx, 8}})));
        check("toc book: EPUB 2 reads the NCX", b2.toc_source() == "ncx" && b2.toc().size() == 3, b2.toc_source());
        // A nav that lists nothing falls through to the NCX.
        const std::string opf3 =
            "<package version=\"3.0\"><metadata/><manifest>"
            "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
            "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
            "<item id=\"c1\" href=\"Text/ch%201.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "</manifest><spine><itemref idref=\"c1\"/></spine></package>";
        core::Book b3;
        b3.open_bytes(make_zip(with(opf3, {{"OEBPS/nav.xhtml", "<html><body/></html>", 8},
                                           {"OEBPS/toc.ncx", ncx, 8}})));
        check("toc book: empty nav -> the NCX (no spine toc= needed)", b3.toc_source() == "ncx", b3.toc_source());
        core::Book b4;
        b4.open_bytes(make_zip(good_epub()));   // nav.xhtml is "<html/>"
        check("toc book: no TOC still opens, toc empty", b4.error().empty() && b4.toc().empty());

        // Which entry am I in?
        std::vector<core::TocEntry> w(4);
        w[0].spine = 1; w[1].spine = 1; w[2].spine = 3; w[3].spine = -1;
        check("toc where: the cover (before any entry) -> -1", core::toc_index_for(w, 0) == -1);
        check("toc where: first entry INTO the chapter", core::toc_index_for(w, 1) == 0);
        check("toc where: an unlisted file keeps the chapter before", core::toc_index_for(w, 2) == 0);
        check("toc where: listed", core::toc_index_for(w, 3) == 2);
        check("toc where: past the end -> last chapter", core::toc_index_for(w, 9) == 2);
        check("toc where: no chapter -> -1", core::toc_index_for(w, -1) == -1);
        check("toc: collapse_ws", core::collapse_ws("  a \n\t b  c ") == "a b c");
    }
    // ── Progress: the whole book (s009) ──────────────────────────────────────
    {
        std::cout << "\n-- progress --\n";
        const std::string x =
            "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Skip me</title>"
            "<style>p{}</style></head><body>\n  <h1>Ab</h1>\n  <p>caf\xc3\xa9 &amp; <em>x</em></p>"
            "<script>var y=1;</script><p>\xf0\x9f\x98\x80</p>\n</body></html>";
        // "Ab" 2 + "café & " 7 + "x" 1 + emoji 2 (a surrogate pair) = 12; blanks, head, script out.
        check("progress: text_length counts like paginate.js", core::text_length(x) == 12,
              std::to_string(core::text_length(x)));
        check("progress: inner spaces count, blank nodes do not",
              core::text_length("<html><body><p> a  b </p>\n\n<p>c</p></body></html>") == 7,
              std::to_string(core::text_length("<html><body><p> a  b </p>\n\n<p>c</p></body></html>")));
        check("progress: malformed -> 0", core::text_length("<html><body><p>") == 0);
        check("progress: no body -> the whole document", core::text_length("<div>abc</div>") == 3);
        const std::vector<int> len{100, 300, 50, 600};
        const std::vector<bool> lin{true, true, false, true};
        check("progress: start of the book", core::book_progress(len, lin, 0, 0) == 0.0);
        check("progress: through ch 2 of 3 linear",
              std::abs(core::book_progress(len, lin, 1, 300) - 0.4) < 1e-9);
        check("progress: a note counts where the text before it ended",
              std::abs(core::book_progress(len, lin, 2, 40) - 0.4) < 1e-9);
        check("progress: the end is 1", core::book_progress(len, lin, 3, 600) == 1.0);
        check("progress: through is clamped", core::book_progress(len, lin, 3, 99999) == 1.0 &&
              core::book_progress(len, lin, 0, -5) == 0.0);
        check("progress: an empty book is 0", core::book_progress({0, 0}, {true, true}, 1, 0) == 0.0);
        check("progress: percent floored", core::percent_text(0.379) == "37%" &&
              core::percent_text(0.999) == "99%" && core::percent_text(1.0) == "100%" &&
              core::percent_text(-1) == "0%");
        core::Book b;
        b.open_bytes(make_zip(good_epub()));
        const auto& L = b.text_lengths();
        check("progress: Book measures each spine item", L.size() == b.spine().size() && L[0] == 405,
              L.empty() ? "empty" : std::to_string(L[0]));
        check("progress: Book::progress skips the non-linear note", b.progress(1, 0) == 1.0 &&
              std::abs(b.progress(0, 81) - 0.2) < 1e-9, std::to_string(b.progress(0, 81)));
    }
    // ── EPUB covers (s006) ────────────────────────────────────────────────────
    {
        std::cout << "\n-- covers --\n";
        core::Book b;
        b.open_bytes(make_zip(good_epub()));
        check("cover: EPUB 3 properties=cover-image", b.cover_path() == "OEBPS/Images/cover.png", b.cover_path());
        auto with_opf = [](const std::string& opf) {
            std::vector<ZEnt> v;
            for (auto& e : good_epub()) if (e.name != "OEBPS/content.opf") v.push_back(e);
            v.push_back({"OEBPS/content.opf", opf, 8});
            return v;
        };
        const std::string epub2 =
            "<package><metadata><meta name=\"cover\" content=\"pic\"/></metadata><manifest>"
            "<item id=\"c1\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"pic\" href=\"Images/cover.png\" media-type=\"image/png\"/>"
            "</manifest><spine><itemref idref=\"c1\"/></spine></package>";
        core::Book b2;
        b2.open_bytes(make_zip(with_opf(epub2)));
        check("cover: EPUB 2 <meta name=cover>", b2.cover_path() == "OEBPS/Images/cover.png", b2.cover_path());
        const std::string named =
            "<package><manifest>"
            "<item id=\"c1\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"i9\" href=\"Images/Cover.png\" media-type=\"image/png\"/>"
            "</manifest><spine><itemref idref=\"c1\"/></spine></package>";
        core::Book b3;
        b3.open_bytes(make_zip(with_opf(named)));
        check("cover: an image named cover", b3.cover_path() == "OEBPS/Images/Cover.png", b3.cover_path());
        const std::string none =
            "<package><manifest><item id=\"c1\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "</manifest><spine><itemref idref=\"c1\"/></spine></package>";
        core::Book b4;
        b4.open_bytes(make_zip(with_opf(none)));
        check("cover: none -> empty", b4.cover_path().empty());
    }

    // ── PDFs (s016): which pages face each other ──────────────────────────────
    {
        std::cout << "\n-- pdf pairing --\n";
        using namespace core;
        const auto cand = [](const std::string& l) {
            std::vector<int> a, r;
            folio_candidates(l, a, r);
            std::string o;
            for (int n : a) o += std::to_string(n) + " ";
            for (int n : r) o += "r" + std::to_string(n) + " ";
            return o;
        };
        check("folio: alone, dressed, or in a running head",
              cand("47") == "47 " && cand("- 47 -") == "47 " && cand("Page 47") == "47 " && cand("[ 47 ]") == "47 " &&
              cand("\u2014 47 \u2014") == "47 " && cand("46   CHAPTER ONE") == "46 " && cand("THE RED DOOR | 47") == "47 ");
        check("folio: roman", cand("xiv") == "r14 " && cand("XIV") == "r14 " && cand("PREFACE  ix") == "r9 ");
        check("folio: words are not numbers", cand("I went out").empty() && cand("the mix").empty() &&
              cand("10017-2204").empty() && cand("").empty() && !roman_value("iiii") && !roman_value("Mix"));

        // A book: `f` holds each page's printed number, 0 = prints none.
        const auto book = [](const std::vector<int>& f) {
            std::vector<PageClues> v;
            for (int n : f) { PageClues c{432, 648, {}, {}, "", 0}; if (n) c.numbers = {n}; v.push_back(c); }
            return v;
        };
        // "|-0|1 2|3 *|" : openings, page INDEXES; - = the desk, * = a supplied blank.
        const auto show = [](const Pairing& p) {
            std::string o = "|";
            for (const auto& s : p.spreads) {
                const std::string gap = s.blank ? "*" : "-";
                if (s.wide) o += "=" + std::to_string(s.left);
                else o += (s.left >= 0 ? std::to_string(s.left) : gap) + " " + (s.right >= 0 ? std::to_string(s.right) : gap);
                o += "|";
            }
            return o;
        };
        const auto is = [&](const std::string& name, const Pairing& p, const std::string& want) {
            check("pairing: " + name, show(p) == want, show(p) + " by " + p.clue);
        };
        is("no clues: the first page alone on the right", pair_pages(book({0,0,0,0,0})), "|- 0|1 2|3 4|");
        is("numbers from the first page", pair_pages(book({1,2,3,4,5,6})), "|- 0|1 2|3 4|5 -|");
        is("an unnumbered cover, then page 1: the inside cover is missing",
           pair_pages(book({0,1,2,3,4,5})), "|- 0|* 1|2 3|4 5|");
        is("a blank lost before a chapter that prints its number",
           pair_pages(book({1,2,3,4,5,7,8,9,10,11})), "|- 0|1 2|3 4|* 5|6 7|8 9|");
        is("a blank lost before a chapter opening that prints none",
           pair_pages(book({1,2,3,4,5,0,8,9,10,11})), "|- 0|1 2|3 4|* 5|6 7|8 9|");
        is("two blanks lost in one book", pair_pages(book({1,2,3,4,5,7,8,9,11,12,13,14})),
           "|- 0|1 2|3 4|* 5|6 7|* 8|9 10|11 -|");
        is("two pages lost together: nothing to supply", pair_pages(book({1,2,3,4,7,8,9,10})), "|- 0|1 2|3 4|5 6|7 -|");
        is("a plate added, its back not in the file", pair_pages(book({1,2,3,4,5,0,6,7,8,9})),
           "|- 0|1 2|3 4|* 5|6 7|8 9|");
        {   // chapter numbers, years and a stray number do not count along
            auto b = book({1,2,3,4,5,6,7,8,9,10});
            b[3].numbers = {1984, 4}; b[6].numbers = {2}; b[8].numbers = {9, 12};
            is("stray numbers are not believed", pair_pages(b), "|- 0|1 2|3 4|5 6|7 8|9 -|");
            const auto f = trusted_folios(b);
            const auto q = pair_pages(book({1,2,3,4,5,0,8,9,10,11}));
            check("folio: an opening goes by the number its neighbours give it",
                  page_number(q, 5).n == 7 && page_number(q, 4).n == 5 && page_number(pair_pages(book({0,0,0})), 1).n == 0);
            check("folio: the neighbours decide", f[3].n == 4 && f[6].n == 0 && f[8].n == 9);
        }
        {   // i..iv, then 1: roman front matter counts too
            auto b = book({0,0,0,0,1,2,3,4,5});
            for (int i = 0; i < 4; ++i) b[std::size_t(i)].romans = {i + 1};
            is("roman front matter", pair_pages(b), "|- 0|1 2|3 4|5 6|7 8|");
            b.erase(b.begin() + 3);   // the blank iv was dropped
            is("roman front matter, its last blank lost", pair_pages(b), "|- 0|1 2|* 3|4 5|6 7|");
        }
        {
            auto b = book({1,2,3,4,5,8,9,10});
            b.insert(b.begin() + 5, PageClues{864, 648, {}, {}, "", 0});   // 6-7 as one wide page
            is("a page that is an opening already stands alone", pair_pages(b), "|- 0|1 2|3 4|=5|6 7|8 -|");
            auto c = book({0,0,0,0,0});
            c[2].width = 1300;
            is("a foldout with a page waiting before it", pair_pages(c), "|- 0|1 *|=2|3 4|");
            auto d = book({0,0,0,0});
            for (auto& x : d) x.width = 960;
            is("all wide (slides, or scanned two-up): one at a time", pair_pages(d), "|=0|=1|=2|=3|");
            auto e = book({1,2,3,4,5,6});
            e[2].width = 460; e[3].height = 600;
            is("slightly different sizes still pair", pair_pages(e), "|- 0|1 2|3 4|5 -|");
        }
        {   // labels: only when the maker set them, and only without folios
            auto b = book(std::vector<int>(8, 0));
            const char* l[] = {"Cover", "1", "2", "3", "4", "5", "7", "8"};
            for (std::size_t i = 0; i < 8; ++i) b[i].label = l[i];
            is("page labels", pair_pages(b), "|- 0|* 1|2 3|4 5|* 6|7 -|");
            for (std::size_t i = 0; i < 8; ++i) b[i].label = std::to_string(i + 1);
            check("pairing: labels 1, 2, 3 say nothing", pair_pages(b).clue == "plain");
        }
        {   // margins: 20 pages, the inner margin wider, a blank lost before index 11
            auto b = book(std::vector<int>(20, 0));
            for (int i = 0; i < 20; ++i) {
                const bool right = i < 11 ? i % 2 == 0 : i % 2 == 1;
                b[std::size_t(i)].lean = (right ? 0.05 : -0.05) + 0.02;   // and set off-centre throughout
            }
            is("the margins show the slip", pair_pages(b),
               "|- 0|1 2|3 4|5 6|7 8|9 10|* 11|12 13|14 15|16 17|18 19|");
            for (auto& x : b) x.lean = -x.lean;   // the inner margin narrower: the same book
            is("whichever margin is wider", pair_pages(b),
               "|- 0|1 2|3 4|5 6|7 8|9 10|* 11|12 13|14 15|16 17|18 19|");
            for (std::size_t i = 0; i < b.size(); ++i) b[i].lean = (i * 7 % 5) * 0.03 - 0.05;
            check("pairing: ragged margins are not a clue", pair_pages(b).clue == "plain", pair_pages(b).clue);
        }
        {   // the reader's shifts
            const auto b = book({0,0,0,0,0,0,0});
            is("shift the odd page out: the rest follows", pair_pages(b, {3}), "|- 0|1 2|* 3|4 5|6 -|");
            is("shift a right-hand page", pair_pages(b, {2}), "|- 0|1 *|2 3|4 5|6 -|");
            is("two shifts", pair_pages(b, {3, 5}), "|- 0|1 2|* 3|4 *|5 6|");
            check("shift: the same page again takes it back", toggled_shift({3, 5}, 3) == std::vector<int>{5} &&
                  toggled_shift({5}, 3) == (std::vector<int>{3, 5}));
            const auto f = book({1,2,3,4,5,7,8,9,10,11});
            is("a shift takes out a blank Ka-flip supplied", pair_pages(f, {5}), "|- 0|1 2|3 4|5 6|7 8|9 -|");
            is("a shift beats the numbers; a slip further on is still a slip", pair_pages(f, {1}), "|- 0|* 1|2 3|4 *|5 6|7 8|9 -|");
            is("the first page to the left", pair_pages(b, {0}), "|0 1|2 3|4 5|6 -|");
            is("the PDF asks for no cover", pair_pages(b, {}, true), "|0 1|2 3|4 5|6 -|");
            is("a shift past the end does nothing", pair_pages(b, {99}), "|- 0|1 2|3 4|5 6|");
        }
        {   // every page is in exactly one opening, in order, whatever the clues say
            bool good = true;
            unsigned seed = 7;
            const auto rnd = [&seed](unsigned m) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % m; };
            for (int t = 0; t < 400 && good; ++t) {
                std::vector<int> f, sh;
                int no = 1;
                for (unsigned i = 0, n = 1 + rnd(40); i < n; ++i) {
                    no += 1 + (rnd(8) == 0 ? int(rnd(3)) : 0);
                    f.push_back(rnd(5) ? no : 0);
                    if (rnd(9) == 0) sh.push_back(int(i));
                }
                auto b = book(f);
                for (auto& c : b) if (rnd(15) == 0) c.width = 1000;
                const auto p = pair_pages(b, sh, rnd(4) == 0);
                int next = 0;
                for (std::size_t k = 0; k < p.spreads.size(); ++k)
                    for (int x : {p.spreads[k].left, p.spreads[k].right})
                        if (x >= 0) good = good && x == next++ && p.spread_of[std::size_t(x)] == int(k);
                good = good && next == int(b.size());
            }
            check("pairing: 400 random books, no page lost, doubled or out of order", good);
        }
        {   // s017: a scan says what it left out
            namespace fs = std::filesystem;
            const fs::path d = fs::temp_directory_path() / "kaflip-selftest-unread";
            fs::remove_all(d);
            fs::create_directories(d / "sub");
            for (const char* f : {"a.mobi", "b.AZW3", "b.epub", "c.cbz", "c.pdf", "notes.txt", "sub/d.djvu"}) std::ofstream(d / f) << "x";
            const auto u = scan_unread(d.string());
            check("scan: formats not read are named, unless an EPUB or PDF sits beside them",
                  u.size() == 2 && u[0].path == (d / "a.mobi").string() && u[0].why == "Ka-flip doesn't read MOBI" &&
                  u[1].why == "Ka-flip doesn't read DJVU");
            check("scan: finds EPUBs and PDFs", scan_books(d.string()).size() == 2 && scan_epubs(d.string()).size() == 1);
            fs::remove_all(d);
            check("scan: says what it added and left out",
                  scan_said(1, "/s", {}) == "Added 1 book from /s  (Ctrl+Z takes it back)" &&
                  scan_said(0, "/s", {{"/s/x.pdf", "This PDF is locked with a password."}}) ==
                      "Nothing new in /s\n1 left out: x.pdf (This PDF is locked with a password)" &&
                  scan_said(9, "/s", {{"1", "w"}, {"2", "w"}, {"3", "w"}, {"4", "w"}, {"5", "w"}}).ends_with("3 (w) and 2 more"));
        }
        check("pairing: an empty file", pair_pages({}).spreads.empty());
        check("pdf: page paths", page_path(0) == "pdf-page/1" && page_index("pdf-page/12") == 11 &&
              !page_index("OEBPS/c1.xhtml") && !page_index("pdf-page/0") && !page_index("pdf-page/x"));
        check("pdf: a working file's name is not a title",
              clean_pdf_title("Microsoft Word - ch1.doc").empty() && clean_pdf_title("Untitled-1").empty() &&
              clean_pdf_title("tapper_FINAL.indd").empty() && clean_pdf_title("0471").empty() &&
              clean_pdf_title("  Tapper ") == "Tapper");
        {
            Book b;
            b.set_pages("/b/t.pdf", BookMeta{"T", {}, "", ""}, 4, {TocEntry{"Two", page_path(2), "", 0, 2}});
            check("pdf: a book of pages", b.fixed() && b.spine().size() == 4 && b.spine_index_of("pdf-page/3") == 2 &&
                  b.progress(1, 1) == 0.5 && b.progress(3, 1) == 1.0 && b.toc_source() == "pdf");
            Library l;
            LibraryJournal j{l};
            l.set_door([&] { return j.open(); });
            library::note_opened(l, LibItem{LibItem::Kind::Book, "/b/t.pdf", "T"});
            library::shift_page(j, l, "/b/t.pdf", 2);
            library::note_opened(l, LibItem{LibItem::Kind::Book, "/b/t.pdf", "T"});
            Library back;
            back.from_json(l.to_json());
            check("pdf: shifts are saved, and opening again keeps them",
                  back.get(Library::book_id("/b/t.pdf"))->shifts == std::vector<int>{2});
            library::add_folder(j, l, "/b", {LibItem{LibItem::Kind::Book, "/b/x.epub", "X"}});
            check("library: the same folder again brings only what is new",
                  library::add_folder(j, l, "/b", {LibItem{LibItem::Kind::Book, "/b/x.epub", "X"},
                                                   LibItem{LibItem::Kind::Book, "/b/y.pdf", "Y"}}) &&
                  l.books().size() == 3 && l.folders().size() == 1);
            j.undo();
            check("library: undo takes back only those", l.books().size() == 2 && l.folders().size() == 1);
        }
    }

    // ── Library search (s011): a pure view filter ─────────────────────────────
    {
        std::cout << "\n-- library search --\n";
        using core::LibItem;
        using core::library::matches;
        const LibItem t{LibItem::Kind::Book, "/shelf/Marquez/cien_anos.epub",
                        "Cien años de soledad", "Gabriel García Márquez"};
        const LibItem w{LibItem::Kind::Book, "/shelf/WH.epub", "Wuthering Heights", "Emily Brontë"};
        check("search: empty / blank matches everything", matches(t, "") && matches(t, "   "));
        check("search: title words, any case", matches(w, "wuthering") && matches(w, "HEIGHTS"));
        check("search: author", matches(w, "emily"));
        check("search: the file's name", matches(t, "cien_anos") && matches(w, "wh.epub"));
        check("search: not the folder", !matches(t, "shelf"));
        check("search: every word, any order, across fields", matches(w, "bronte heights") && matches(w, "  heights   emily "));
        check("search: one missing word -> no", !matches(w, "bronte austen"));
        check("search: accents fold both ways", matches(t, "garcia") && matches(t, "GARCÍA") &&
                                                 matches(w, "brontë") && matches(t, "anos"));
        check("search: substrings count", matches(w, "uther"));
        check("search: fold leaves other scripts alone",
              core::library::fold("Война É") == "Война e");
    }

    // ── Library sort (s011): the orders, the keys, the saved choice ───────────
    {
        std::cout << "\n-- library sort --\n";
        using core::Library;
        using core::LibItem;
        using core::SortBy;
        using K = LibItem::Kind;
        namespace L = core::library;
        check("sort key: a leading article is ignored", L::title_key("The Hobbit") == "hobbit" &&
              L::title_key("A Princess of Mars") == "princess of mars" && L::title_key("An Ice") == "ice" &&
              L::title_key("Theory") == "theory" && L::title_key("Anathem") == "anathem");
        check("sort key: surname first", L::author_key("Keith Laumer") == "laumer\x01keith " &&
              L::author_key("Laumer, Keith") == "laumer\x01 keith" && L::author_key("Plato") == "plato\x01");
        check("sort key: Jr. is not the surname", L::author_key("Kurt Vonnegut Jr.").rfind("vonnegut\x01", 0) == 0);
        check("sort key: no author -> empty", L::author_key("  ").empty());

        Library l;   // no door: loading only
        {
            Library::Loading load(l);
            l.put(Library::book_id("/b/hobbit.epub"), LibItem{K::Book, "/b/hobbit.epub", "The Hobbit", "J. R. R. Tolkien", "", "", 1});
            l.put(Library::book_id("/b/bolo.epub"),   LibItem{K::Book, "/b/bolo.epub", "Bolo", "Keith Laumer", "", "", 2});
            l.put(Library::book_id("/b/end.epub"),    LibItem{K::Book, "/b/end.epub", "Childhood's End", "Arthur C. Clarke", "", "", 3});
            l.put(Library::book_id("/b/anon.epub"),   LibItem{K::Book, "/b/anon.epub", "Beowulf", "", "", "", 4});
            l.put(Library::folder_id("/b"),           LibItem{K::Folder, "/b", "b"});
        }
        auto titles = [&](SortBy by) {
            std::string out;
            for (const auto& b : l.books(by)) out += (out.empty() ? "" : ",") + b.title;
            return out;
        };
        check("sort: title (articles ignored, folders left out)",
              titles(SortBy::Title) == "Beowulf,Bolo,Childhood's End,The Hobbit", titles(SortBy::Title));
        check("sort: author by surname, no author last",
              titles(SortBy::Author) == "Childhood's End,Bolo,The Hobbit,Beowulf", titles(SortBy::Author));
        check("sort: date added, newest first",
              titles(SortBy::Added) == "Beowulf,Childhood's End,Bolo,The Hobbit", titles(SortBy::Added));
        l.set_opened("/b/bolo.epub", 100);
        l.set_opened("/b/hobbit.epub", 200);
        check("sort: recently read first, never opened after (A..Z)",
              titles(SortBy::Recent) == "The Hobbit,Bolo,Beowulf,Childhood's End", titles(SortBy::Recent));
        l.set_progress("/b/bolo.epub", 0.2);
        l.set_progress("/b/end.epub", 1.0);
        l.set_progress("/b/hobbit.epub", 0.7);
        check("sort: progress -- reading (furthest first), finished, unread",
              titles(SortBy::Progress) == "The Hobbit,Bolo,Childhood's End,Beowulf", titles(SortBy::Progress));
        check("sort: books() is still by title", l.books().size() == 4);

        l.set_sort(SortBy::Progress);
        Library back;
        check("sort: the choice and the opened times round-trip",
              back.from_json(l.to_json()) && back.sort() == SortBy::Progress &&
              back.opened("/b/hobbit.epub") == std::optional<std::int64_t>{200} &&
              back.to_json() == l.to_json());
        Library old;
        check("sort: a pre-s011 library.json reads as Title",
              old.from_json(R"({"version":1,"items":[],"places":{}})") && old.sort() == SortBy::Title);
        check("sort: an unknown word reads as Title",
              old.from_json(R"({"version":1,"items":[],"view":{"sort":"colour"}})") && old.sort() == SortBy::Title);
        bool names = true;
        for (auto s : core::sort_orders()) names = names && core::sort_from_name(core::sort_name(s)) == s;
        check("sort: every order's name reads back", names && core::sort_orders().size() == 5);
        check("sort: no strays", l.strays() == 0);
    }

    // ── Library: store, verbs through the door, JSON, scan (s006) ─────────────
    {
        std::cout << "\n-- library --\n";
        using core::Library;
        using core::LibItem;
        using K = LibItem::Kind;
        struct Fix {
            Library l;
            core::LibraryJournal j{l};
            Fix() {
                l.set_door([this] { return j.open(); });
                LibItem one{K::Book, "/books/one.epub", "One", "Scott"};
                one.marks.push_back(core::Bookmark{1, core::Place{"OEBPS/c1.xhtml", 5}, 1, "One", "Call me"});   // s008
                core::library::note_opened(l, one);
                core::library::note_opened(l, LibItem{K::Book, "/books/two.epub", "Two"});
            }
        };
        const auto snap = [](const Library& l) { return l.to_json(); };

        // The gate: every verb through the one door, a step, undo exact, redo exact.
        for (const auto& v : core::library::verbs()) {
            Fix f;
            const auto before = snap(f.l);
            v.run(f.j, f.l);
            const auto after = snap(f.l);
            check("library gate/" + v.name + ": through the one door", f.l.strays() == 0);
            check("library gate/" + v.name + ": is one step", f.j.size() == 1 && after != before);
            f.j.undo();
            check("library gate/" + v.name + ": undo puts it back exactly", snap(f.l) == before);
            f.j.redo();
            check("library gate/" + v.name + ": redo reproduces it", snap(f.l) == after);
        }
        {
            Fix f;
            check("library: opening is not a step", f.j.size() == 0 && f.l.books().size() == 2 && f.l.strays() == 0);
            f.l.put(Library::book_id("/x.epub"), LibItem{K::Book, "/x.epub"});
            check("library: a write around the door is a stray", f.l.strays() == 1);
        }
        {
            Fix f;
            core::library::add_folder(f.j, f.l, "/shelf",
                {LibItem{K::Book, "/shelf/z.epub", "zebra"}, LibItem{K::Book, "/books/one.epub", "One again"},
                 LibItem{K::Book, "/shelf/a.epub", "Aardvark"}});
            const auto bs = f.l.books();
            std::string titles;
            for (const auto& b : bs) titles += b.title + ",";
            check("library: add folder brings its books, sorted by title (any case)",
                  titles == "Aardvark,One,Two,zebra,", titles);
            check("library: a book already there keeps its own record",
                  f.l.get(Library::book_id("/books/one.epub"))->folder.empty());
            check("library: the step's label names the folder", f.j.undo_label() == "Add folder “shelf”", f.j.undo_label());
            check("library: the same folder twice is no step",
                  !core::library::add_folder(f.j, f.l, "/shelf", {}) && f.j.size() == 1);
            f.j.undo();
            check("library: one undo takes the folder and its books away",
                  f.l.books().size() == 2 && f.l.folders().empty());
        }
        {
            Fix f;
            core::library::remove_book(f.j, f.l, "/books/two.epub");
            check("library: remove names the book", f.j.undo_label() == "Remove “Two”", f.j.undo_label());
            check("library: removing a book that is not there is no step",
                  !core::library::remove_book(f.j, f.l, "/books/two.epub") && f.j.size() == 1);
        }
        {
            Fix f;
            core::library::note_opened(f.l, LibItem{K::Book, "/books/one.epub", "One (2nd ed)", "Scott", "c.png"});
            const auto one = f.l.get(Library::book_id("/books/one.epub"));
            check("library: reopening refreshes title and cover, keeps its place",
                  one && one->title == "One (2nd ed)" && one->cover == "c.png" && one->added == 1);
        }
        {
            Fix f;
            core::library::add_folder(f.j, f.l, "/shelf", {LibItem{K::Book, "/shelf/a.epub", "A"}});
            Library back;
            // s008: positions + bookmarks
            {
                Fix g;
                check("place: none yet", !g.l.place("/books/one.epub"));
                const int before_strays = g.l.strays();
                g.l.set_place("/books/one.epub", core::Place{"OEBPS/c3.xhtml", 4410});
                check("place: set, no stray, not a step", g.l.strays() == before_strays && !g.j.can_undo() &&
                      g.l.place("/books/one.epub") == core::Place{"OEBPS/c3.xhtml", 4410});
                g.l.set_place("/books/one.epub", core::Place{"", 9});
                check("place: an empty href is ignored", g.l.place("/books/one.epub")->ch == 4410);
                Library back2;
                g.l.set_progress("/books/one.epub", 0.42);
                g.l.set_progress("/books/one.epub", -1);   // unknown: ignored
                check("place: JSON round-trip", back2.from_json(g.l.to_json()) &&
                      back2.progress("/books/one.epub") == 0.42 &&
                      back2.place("/books/one.epub") == core::Place{"OEBPS/c3.xhtml", 4410});
                check("marks: JSON round-trip", back2.get(Library::book_id("/books/one.epub"))->marks ==
                      g.l.get(Library::book_id("/books/one.epub"))->marks &&
                      back2.to_json() == g.l.to_json());

                using core::Bookmark;
                using core::Place;
                const auto marks = [&] { return g.l.get(Library::book_id("/books/one.epub"))->marks; };
                check("marks: add", core::library::add_bookmark(g.j, g.l, "/books/one.epub",
                      Bookmark{0, Place{"OEBPS/c0.xhtml", 3}, 0, "Zero", "x"}) && marks().size() == 2);
                check("marks: in reading order, fresh id", marks()[0].at.href == "OEBPS/c0.xhtml" && marks()[0].id == 2,
                      std::to_string(marks()[0].id));
                check("marks: labelled step", g.j.undo_label() == "Add bookmark “Zero”", g.j.undo_label());
                check("marks: the same place twice -> no", !core::library::add_bookmark(g.j, g.l, "/books/one.epub",
                      Bookmark{0, Place{"OEBPS/c0.xhtml", 3}, 0, "Zero", "x"}));
                check("marks: a book not in the library -> no", !core::library::add_bookmark(g.j, g.l, "/x.epub",
                      Bookmark{0, Place{"a", 1}, 0, "", ""}));
                g.l.set_place("/books/one.epub", Place{"OEBPS/c9.xhtml", 77});
                g.j.undo();
                check("marks: undo takes it away", marks().size() == 1);
                check("marks: undo does not move the reading position",
                      g.l.place("/books/one.epub") == Place{"OEBPS/c9.xhtml", 77});
                check("marks: remove by id", core::library::remove_bookmark(g.j, g.l, "/books/one.epub", 1) &&
                      marks().empty());
                check("marks: remove an unknown id -> no", !core::library::remove_bookmark(g.j, g.l, "/books/one.epub", 42));
                g.j.undo();
                check("marks: remove undone", marks().size() == 1 && marks()[0].id == 1);
                const auto one = *g.l.get(Library::book_id("/books/one.epub"));
                check("marks: on this page [from, to)", core::library::marks_between(one, "OEBPS/c1.xhtml", 0, 6) == std::vector<int>{1} &&
                      core::library::marks_between(one, "OEBPS/c1.xhtml", 6, 9).empty() &&
                      core::library::marks_between(one, "OEBPS/c1.xhtml", 5, -1) == std::vector<int>{1} &&
                      core::library::marks_between(one, "OEBPS/c2.xhtml", 0, -1).empty());
                core::library::note_opened(g.l, LibItem{K::Book, "/books/one.epub", "One (new title)", "Scott"});
                check("marks: re-opening keeps them", marks().size() == 1);
                check("marks: no strays", g.l.strays() == 0);
            }
            check("library: JSON round-trips", back.from_json(f.l.to_json()) && back.to_json() == f.l.to_json());
            check("library: junk JSON is refused", !back.from_json("{nope"));
            const auto dir = std::filesystem::temp_directory_path() / "kaflip_selftest_lib";
            std::filesystem::remove_all(dir);
            const std::string file = (dir / "library.json").string();
            check("library: save", f.l.save(file));
            Library disk;
            check("library: load", disk.load(file) && disk.to_json() == f.l.to_json());
            Library none;
            check("library: a missing file is an empty library", none.load((dir / "nope.json").string()) && none.size() == 0);

            // scan
            const auto root = dir / "scan";
            std::filesystem::create_directories(root / "Author" / "Title");
            std::filesystem::create_directories(root / ".hidden");
            for (auto p : {root / "b.epub", root / "Author" / "Title" / "a.EPUB",
                           root / ".hidden" / "x.epub", root / "notes.txt"})
                std::ofstream(p.string()) << "x";
            const auto found = core::scan_epubs(root.string());
            check("scan: every .epub (any case), recursively, hidden skipped, sorted",
                  found.size() == 2 && found[0] == (root / "Author" / "Title" / "a.EPUB").string() &&
                  found[1] == (root / "b.epub").string());
            check("scan: a missing folder is empty, not fatal", core::scan_epubs((dir / "gone").string()).empty());
            std::filesystem::remove_all(dir);
        }
        check("cover key: stable", core::cover_key("/a.epub", 10, 5) == core::cover_key("/a.epub", 10, 5));
        check("cover key: changes with the file",
              core::cover_key("/a.epub", 10, 5) != core::cover_key("/a.epub", 11, 5) &&
              core::cover_key("/a.epub", 10, 5) != core::cover_key("/a.epub", 10, 6) &&
              core::cover_key("/a.epub", 10, 5) != core::cover_key("/b.epub", 10, 5));
        check("cover key: a .png name", core::cover_key("/a", 1, 1).size() == 20);
    }
    // ── Reading style (s007) ──────────────────────────────────────────────────
    {
        std::cout << "\n-- reading style --\n";
        using core::ReadingStyle;
        using core::Override;
        const auto has = [](const std::string& h, const std::string& n) { return h.find(n) != std::string::npos; };
        std::string names;
        for (const auto& p : core::presets()) names += p.preset + ",";
        check("presets: Day, Sepia, Night, Paper", names == "Day,Sepia,Night,Paper,", names);
        check("presets: Night forces its colours (Everything)", core::find_preset("Night")->level == Override::Everything);

        ReadingStyle s;   // Day, Fonts
        s.body_font = "Literata";
        const std::string css = core::style_css(s);
        check("style: the page ground and base text are always ours",
              has(css, "html { background: #ffffff !important;") && has(css, "color: #1f2328 !important;"));
        check("style: size scales the root", has(css, "font-size: 100% !important"));
        check("style: Fonts level forces the body font onto the book's elements",
              has(css, "font-family: \"Literata\" !important;") && has(css, "body p, body li"));
        check("style: Fonts level leaves element colours to the book", !has(css, "color: inherit !important"));
        check("style: a drop cap keeps its size -- no forced line height on spans or a dropcap block, our font on spans",
              !has(css, "body span, ") && !has(css, "body span {" " line-height") && has(css, "body span { font-family: \"Literata\" !important; }") &&
                  has(css, "body div:not([class*=\"dropcap\" i])"));
        {
            ReadingStyle bf = s;   // the book's font: nothing forced on spans at all
            bf.body_font.clear();
            check("style: the book's font -- spans left to the book", !has(core::style_css(bf), "body span"));
        }
        ReadingStyle pub = s;
        pub.level = Override::Publisher;
        const std::string pcss = core::style_css(pub);
        check("style: Publisher level -- our font is only a default",
              has(pcss, "font-family: \"Literata\";") && !has(pcss, "font-family: \"Literata\" !important"));
        ReadingStyle all = s;
        all.level = Override::Everything;
        check("style: Everything clears the book's element colours",
              has(core::style_css(all), "body * { background-color: transparent !important; color: inherit !important; }"));
        ReadingStyle para = s;
        para.paras = core::Paras::Indent; para.justify = core::Justify::Full; para.hyphens = true;
        const std::string pa = core::style_css(para);
        check("style: indented paragraphs, first one flush",
              has(pa, "text-indent: 1.5em !important") && has(pa, "body h1 + p"));
        check("style: justified + hyphenated", has(pa, "text-align: justify !important") && has(pa, "hyphens: auto !important"));
        // s015: centred / right paragraphs (tagged by paginate.js) and an
        // inline text-indent (a letter's salutation) are passed by.
        check("style: alignment passes the book's centred paragraphs",
              has(pa, "body:not(:where(.kaflip-align-keep)), body p:not(:where(.kaflip-align-keep)) { text-align: justify !important; }"));
        check("style: indent passes centred paragraphs and inline indents",
              has(pa, "body p:not(:where(.kaflip-align-keep)):not(:where([style*=\"text-indent\"])) { text-indent: 1.5em !important; }"));
        ReadingStyle sp = s; sp.paras = core::Paras::Spaced;
        check("style: spaced paragraphs pass centred ones",
              has(core::style_css(sp), "body p:not(:where(.kaflip-align-keep)) { margin-top: 0"));
        check("style: book_css = the columns + the style",
              has(core::book_css(s), "column-fill: auto") && has(core::book_css(s), "font-family: \"Literata\""));

        ReadingStyle bad = s;
        bad.body_font = "x\"; } body { display:none"; bad.page = "red"; bad.size_pct = 999; bad.line_height = 0.2;
        const ReadingStyle clean = core::sanitized(bad);
        check("sanitize: an unsafe font name is dropped", clean.body_font.empty());
        check("sanitize: a bad colour falls back, numbers clamp",
              clean.page == "#ffffff" && clean.size_pct == 220 && clean.line_height == 1.0);

        ReadingStyle j = *core::find_preset("Paper");
        j.size_pct = 115; j.spread = true; j.head_font = "Inter";
        auto back = core::style_from_json(core::style_to_json(j));
        check("style JSON round-trips", back && *back == j);
        check("style JSON: missing fields keep defaults", core::style_from_json("{}") && *core::style_from_json("{}") == ReadingStyle{});
        check("style JSON: junk refused", !core::style_from_json("[1,2"));

        // s012 m1 -- scene breaks.
        {
            ReadingStyle sb = s;
            check("scene breaks: on by default", ReadingStyle{}.scene_breaks);
            const std::string on = core::style_css(sb);
            check("scene breaks: centred, a line-height gap above and below",
                  has(on, ".kaflip-scene-break { text-align: center !important") &&
                  has(on, "em 0 !important; padding: 0 !important; break-after: avoid"));
            check("scene breaks: the next paragraph starts flush", has(on, ".kaflip-scene-break + p { text-indent: 0 !important; }"));
            sb.scene_breaks = false;
            check("scene breaks: off -> no rule", !has(core::style_css(sb), "kaflip-scene-break"));
            auto rt = core::style_from_json(core::style_to_json(sb));
            check("scene breaks: off survives JSON", rt && !rt->scene_breaks);
            check("scene breaks: old style.json reads as on",
                  core::style_from_json("{\"hyphens\": true}") && core::style_from_json("{\"hyphens\": true}")->scene_breaks);
        }
        {
            using core::is_scene_break;
            check("scene break: '* * *', '***', '*'", is_scene_break("* * *") && is_scene_break("***") && is_scene_break("*"));
            check("scene break: \u2042, '# # #', '~ ~ ~', bullets",
                  is_scene_break("\u2042") && is_scene_break("# # #") && is_scene_break("~ ~ ~") && is_scene_break("\u2022 \u2022 \u2022"));
            check("scene break: rules need three ('---', '\u2014 \u2014 \u2014', '___')",
                  is_scene_break("---") && is_scene_break("\u2014 \u2014 \u2014") && is_scene_break("___") && !is_scene_break("\u2014"));
            check("scene break: nbsp and padding allowed", is_scene_break("\u00a0 *\u00a0*\u00a0* \n"));
            check("scene break: '. . .', '...', empty are not", !is_scene_break(". . .") && !is_scene_break("...") && !is_scene_break("  "));
            check("scene break: letters or digits are not ('* Note *', '1 * 2')",
                  !is_scene_break("* Note *") && !is_scene_break("1 * 2") && !is_scene_break("Chapter 1"));
            check("scene break: over 24 marks is not", !is_scene_break(std::string(25, '*')) && is_scene_break(std::string(24, '*')));
        }

        {
            ReadingStyle r = *core::find_preset("Paper");
            r.size_pct = 140; r.body_font = "Literata"; r.margin_x = 90; r.spread = true;
            const ReadingStyle f = *core::find_preset("Night");
            const ReadingStyle e = core::focus_effective(r, f);
            check("focus follows reading: fonts, size, page from Reading",
                  e.size_pct == 140 && e.body_font == "Literata" && e.margin_x == 90 && e.spread &&
                  e.justify == core::Justify::Full);
            check("focus follows reading: colours from Focus",
                  e.page == f.page && e.text == f.text && e.head == f.head && e.link == f.link);
            check("focus follows reading: the stronger override level", e.level == Override::Everything);
        }

        // the store + the gate
        core::Styles st;
        check("styles: defaults are Day for reading, Night for focus",
              st.at(core::Styles::kReading).preset == "Day" && st.at(core::Styles::kFocus).preset == "Night");
        for (const auto& v : core::styles::verbs()) {
            core::Styles s2;
            core::StyleJournal jn{s2};
            s2.set_door([&] { return jn.open(); });
            if (v.prep) v.prep(s2);
            const auto before = s2.to_json();
            v.run(jn, s2);
            const auto after = s2.to_json();
            check("style gate/" + v.name + ": through the door", s2.strays() == 0);
            check("style gate/" + v.name + ": one step", jn.size() == 1 && after != before);
            jn.undo();
            check("style gate/" + v.name + ": undo exact", s2.to_json() == before);
            jn.redo();
            check("style gate/" + v.name + ": redo exact", s2.to_json() == after);
        }
        {
            core::Styles s3;
            core::StyleJournal jn{s3};
            s3.set_door([&] { return jn.open(); });
            const auto t0 = core::StyleJournal::Clock::now();
            ReadingStyle n = s3.at(core::Styles::kReading);
            for (int i = 1; i <= 5; ++i) {
                n.size_pct = 100 + i * 5;
                jn.run("Text size", {core::Styles::kReading}, [&] { s3.put(core::Styles::kReading, n); },
                       "reading:size", t0 + std::chrono::milliseconds(i * 100));
            }
            check("styles: a slider drag merges into one step", jn.size() == 1 &&
                  s3.at(core::Styles::kReading).size_pct == 125);
            check("styles: the same preset twice is no step",
                  core::styles::apply_preset(jn, s3, core::Styles::kReading, "Night") &&
                  !core::styles::apply_preset(jn, s3, core::Styles::kReading, "Night"));
            core::Styles back2;
            check("styles: store JSON round-trips", back2.from_json(s3.to_json()) && back2.to_json() == s3.to_json());
        }
        {   // s010 -- per-book style
            core::Styles s4;
            core::StyleJournal jn{s4};
            s4.set_door([&] { return jn.open(); });
            const std::string bk = "/books/a.epub";
            check("book style: a book follows yours by default",
                  !s4.has_own(bk) && s4.reading_id(bk) == core::Styles::kReading && s4.reading_id("") == core::Styles::kReading);
            core::styles::apply_preset(jn, s4, core::Styles::kReading, "Sepia");
            check("book style: own starts from a copy of yours",
                  core::styles::own_for_book(jn, s4, bk) && s4.reading_id(bk) == core::Styles::book_id(bk) &&
                  s4.at(s4.reading_id(bk)) == s4.at(core::Styles::kReading));
            check("book style: own twice is no step", !core::styles::own_for_book(jn, s4, bk));
            core::styles::apply_preset(jn, s4, s4.reading_id(bk), "Night");
            check("book style: editing it leaves yours alone",
                  s4.at(s4.reading_id(bk)).preset == "Night" && s4.at(core::Styles::kReading).preset == "Sepia" &&
                  s4.reading_id("/books/b.epub") == core::Styles::kReading);
            core::Styles back4;
            check("book style: saved in style.json and read back",
                  back4.from_json(s4.to_json()) && back4.has_own(bk) && back4.at(back4.reading_id(bk)).preset == "Night");
            check("book style: follow drops it",
                  core::styles::follow_mine(jn, s4, bk) && !s4.has_own(bk) && !core::styles::follow_mine(jn, s4, bk));
            jn.undo();
            check("book style: undo brings its own style back", s4.has_own(bk) && s4.at(s4.reading_id(bk)).preset == "Night");
            check("book style: no strays", s4.strays() == 0);
        }
    }

    std::cout << "-----------------------------------------------\n";

    // -- Recents: list ops + JSON round-trip with prune -----------------------
    {
        std::vector<std::string> l;
        core::recents_add(l, "/a");
        core::recents_add(l, "/b");
        core::recents_add(l, "/c");
        check("recents: newest first", l.size() == 3 && l.front() == "/c");
        core::recents_add(l, "/a");
        check("recents: re-add moves to front (no dup)",
              l.size() == 3 && l.front() == "/a");
        core::recents_add(l, "/x/");
        check("recents: trailing slash normalised",
              std::find(l.begin(), l.end(), "/x") != l.end() &&
              std::find(l.begin(), l.end(), "/x/") == l.end());
        std::vector<std::string> cap;
        for (int i = 0; i < 20; ++i)
            core::recents_add(cap, "/p" + std::to_string(i), 8);
        check("recents: trim to max (8)", cap.size() == 8 && cap.front() == "/p19");

        const std::string base =
            (std::filesystem::temp_directory_path() / "kaflip_selftest_recents").string();
        std::error_code ec;
        std::filesystem::remove_all(base, ec);
        const std::string live = base + "/live";
        std::filesystem::create_directories(live, ec);
        const std::string file = base + "/recent.json";

        std::vector<std::string> to_save = {live, base + "/GONE"};
        check("recents: save ok", core::save_recents(file, to_save));
        auto loaded = core::load_recents(file);
        check("recents: load prunes the missing path",
              loaded.size() == 1 && loaded.front() == live);
        check("recents: missing file -> empty",
              core::load_recents(base + "/nope.json").empty());
    }

    // -- TextMap: forward/inverse round-trip ----------------------------------
    {
        // A scene as a viewer flattens it:
        //   0 "The Cellar"     title  (non-prose)
        //   1 ""               gap    (non-prose)
        //   2 "She opened the" prose, para_start   <- para 1, wrap 1
        //   3 "old iron door." prose               <- para 1, wrap 2
        //   4 "Caf\u00e9 dust." prose, para_start  <- para 2 (UTF-8: é)
        std::vector<core::FlatLine> flat = {
            {"The Cellar",     false, false},
            {"",               false, false},
            {"She opened the", true,  true },
            {"old iron door.", true,  false},
            {"Caf\xC3\xA9 dust.", true, true },
        };
        roundtrip(flat, 2, 0, 2, 14, "single line");
        roundtrip(flat, 2, 4, 3, 8,  "multi-line (soft wrap)");
        roundtrip(flat, 2, 0, 4, 10, "cross-paragraph");
        roundtrip(flat, 4, 0, 4, 6,  "UTF-8 span (accented)");

        // Chrome is never landed on: a range covering all prose starts on line 2.
        std::vector<int> off;
        (void)core::visible_text(flat, off);
        core::LineCol s, e;
        core::map_range(flat, 0, 3, s, e);
        check("textmap: start snaps to prose, never chrome", s.line == 2);

        // Degenerate / empty inputs fail cleanly.
        check("textmap: empty range rejected", !core::map_range(flat, 5, 5, s, e));
        std::vector<core::FlatLine> no_prose = {{"Title", false, false}};
        check("textmap: no prose -> false", !core::map_range(no_prose, 0, 3, s, e));
    }
    // -- Shortcuts: the registry paradigm, exercised ---------------------------
    // A seed's claim isn't a fact until a consumer exercises it. The registry's
    // whole promise is that a key and its advertised row can't drift, because
    // both read one list -- so the guard that matters is pure and lives here:
    // no two chords may collide. (App wires from this same list; ShortcutsDialog
    // renders from it.)
    {
        namespace sc = kaflip::core;

        check("shortcuts: format_accel renders modifiers + key",
              sc::format_accel("<Ctrl><Shift>n") == "Ctrl+Shift+N",
              sc::format_accel("<Ctrl><Shift>n"));
        check("shortcuts: format_accel maps a named key to its glyph",
              sc::format_accel("<Ctrl>question") == "Ctrl+?",
              sc::format_accel("<Ctrl>question"));

        {
            sc::ShortcutSpec derived; derived.accels = {"<Ctrl>question", "<Ctrl>slash"};
            check("shortcuts: display_keys derives + joins accels",
                  derived.display_keys() == "Ctrl+?  /  Ctrl+/",
                  derived.display_keys());
            sc::ShortcutSpec doc; doc.keys = "Click a recent";
            check("shortcuts: display_keys prefers an explicit key string",
                  doc.display_keys() == "Click a recent");
        }

        check("shortcuts: registry is populated",
              !sc::shortcut_registry().empty(),
              std::to_string(sc::shortcut_registry().size()) + " specs");
        check("shortcuts: registry is accel-collision-free",
              sc::find_accel_collisions().empty(),
              sc::find_accel_collisions().empty()
                  ? "clean" : sc::find_accel_collisions().front());

        // Sections authored A-Z + contiguous: the dialog walks linearly and
        // starts a heading on change, so a stray out-of-order row would split a
        // section into two headings.
        {
            std::vector<std::string> secs;
            for (const auto& r : sc::shortcut_registry())
                if (secs.empty() || secs.back() != r.section) secs.push_back(r.section);
            std::vector<std::string> sorted = secs;
            std::sort(sorted.begin(), sorted.end());
            check("shortcuts: sections are contiguous and A-Z ordered", secs == sorted);
        }

        // The doc-only half of the paradigm: a gesture row documents without
        // binding (no accels), but must still show keys.
        {
            bool ok = true, saw_doc_only = false;
            for (const auto& r : sc::shortcut_registry())
                if (r.action.empty()) {
                    saw_doc_only = true;
                    if (!r.accels.empty() || r.keys.empty()) ok = false;
                }
            check("shortcuts: a doc-only row binds nothing but still displays keys",
                  ok && saw_doc_only);
        }
    }



    // -- s014: conversion -- the zip writer, EPUB -> model, the ODT writer ----
    {
        namespace cv = core::convert;
        // Zip writer: entries in order, stored when asked, CRC good, read back.
        {
            core::ZipWriter z;
            check("zipwrite: add", z.add("mimetype", "application/x-test", false) &&
                                   z.add("a/b.xml", std::string(500, 'a')) && z.add("empty", ""));
            check("zipwrite: a duplicate is refused", !z.add("a/b.xml", "x"));
            const std::string bytes = z.finish();
            check("zipwrite: no add after finish", !z.add("late", "x"));
            core::Zip r;
            const bool opened = r.open_bytes(bytes);
            check("zipwrite: our reader opens it", opened, r.error());
            check("zipwrite: order kept, mimetype first and stored",
                  opened && r.entries().size() == 3 && r.entries()[0].name == "mimetype" &&
                  r.entries()[0].method == 0);
            check("zipwrite: the mimetype is at byte 38 (ODF's sniff)",
                  bytes.compare(38, 18, "application/x-test") == 0);
            check("zipwrite: repetitive data deflated", opened && r.entries()[1].method == 8 &&
                  r.entries()[1].comp_size < 100);
            auto back = r.read("a/b.xml");
            check("zipwrite: read back byte for byte (CRC checked)", back && *back == std::string(500, 'a'));
            auto e = r.read("empty");
            check("zipwrite: an empty entry", e && e->empty());
        }

        auto blocks = [](const std::string& body, const std::string& css = "") {
            std::vector<cv::Block> out;
            cv::build_chapter("<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>T</title>"
                              "<style>p{color:red}</style></head><body>" + body + "</body></html>",
                              "OEBPS/Text/c.xhtml", css, 3, out);
            return out;
        };
        {
            auto b = blocks("<h1>Chapter  One</h1>\n<p>It   was\n a <i>dark</i> and <b>stormy</b> night.</p>");
            check("convert: a heading and a paragraph", b.size() == 2 && b[0].kind == cv::BlockKind::Heading &&
                  b[0].level == 1 && b[1].kind == cv::BlockKind::Para, std::to_string(b.size()));
            check("convert: whitespace collapsed, head skipped",
                  b.size() == 2 && cv::block_text(b[0]) == "Chapter One" &&
                  cv::block_text(b[1]) == "It was a dark and stormy night.", b.size() == 2 ? cv::block_text(b[1]) : "");
            check("convert: runs carry italic and bold",
                  b.size() == 2 && b[1].runs.size() == 5 && b[1].runs[1].style == cv::kItalic &&
                  b[1].runs[1].text == "dark" && b[1].runs[3].style == cv::kBold);
            check("convert: the chapter index rides on every block", b.size() == 2 && b[1].chapter == 3);
        }
        {
            auto b = blocks("<p class=\"calibre3 x\">Leaving <span class=\"it\">his</span> chair</p>"
                            "<p class=\"c\">Centred</p>",
                            "/* a comment */ .it { font-style: italic } p.c{text-align:center;}"
                            " @media print { .it { font-weight: bold } } .x{}");
            check("convert: a CSS class makes italic (Calibre's way)",
                  b.size() == 2 && b[0].runs.size() == 3 && b[0].runs[1].style == cv::kItalic);
            check("convert: @media is not read", b.size() == 2 && !(b[0].runs[1].style & cv::kBold));
            check("convert: a class can centre", b.size() == 2 && b[1].align == cv::Align::Center);
        }
        {
            auto b = blocks("<p style=\"font-weight:bold\">Loud <span style=\"font-weight:normal\">quiet</span></p>");
            check("convert: inline style on and off",
                  b.size() == 1 && b[0].runs.size() == 2 && b[0].runs[0].style == cv::kBold && b[0].runs[1].style == 0);
        }
        {
            auto b = blocks("<p>one</p><p>* * *</p><p>two</p><hr/><p>three</p>");
            check("convert: a scene-break paragraph and an hr",
                  b.size() == 5 && b[1].kind == cv::BlockKind::SceneBreak && cv::block_text(b[1]) == "* * *" &&
                  b[3].kind == cv::BlockKind::SceneBreak);
        }
        {
            auto b = blocks("<p>Doc&nbsp;Savage&mdash;the line<br/>  next</p>");
            check("convert: HTML entities and a line break",
                  b.size() == 1 && cv::block_text(b[0]) == "Doc\xC2\xA0Savage\xE2\x80\x94the line\nnext",
                  b.empty() ? "" : cv::block_text(b[0]));
        }
        {
            auto b = blocks("<blockquote><p>quoted</p></blockquote><ol><li>first</li><li>second</li></ol>"
                            "<ul><li>dot</li></ul>");
            check("convert: blockquote depth", b.size() == 4 && b[0].indent == 1);
            check("convert: list markers",
                  b.size() == 4 && cv::block_text(b[1]) == "1. first" && cv::block_text(b[2]) == "2. second" &&
                  cv::block_text(b[3]) == "\xE2\x80\xA2 dot");
        }
        {
            auto b = blocks("<div><img src=\"../Images/a.png\" alt=\"\"/></div><p>Text <img src=\"b.jpg\"/> on</p>"
                            "<div>loose <p>inner</p> tail</div>");
            check("convert: an image alone is an Image block, path resolved",
                  b.size() >= 1 && b[0].kind == cv::BlockKind::Image && b[0].runs[0].image == "OEBPS/Images/a.png");
            check("convert: an inline image stays in its paragraph",
                  b.size() >= 2 && b[1].kind == cv::BlockKind::Para && b[1].runs.size() == 3 &&
                  b[1].runs[1].image == "OEBPS/Text/b.jpg");
            check("convert: loose text around a block makes its own paragraphs",
                  b.size() == 5 && cv::block_text(b[2]) == "loose" && cv::block_text(b[3]) == "inner" &&
                  cv::block_text(b[4]) == "tail");
        }
        {
            auto b = blocks("<pre>a  b\n  c</pre>");
            check("convert: pre keeps its spaces", b.size() == 1 && b[0].pre && cv::block_text(b[0]) == "a  b\n  c");
        }
        {
            auto b = blocks("<p>   </p><p><span> </span></p><p><br/></p>");
            check("convert: empty paragraphs are dropped", b.empty(), std::to_string(b.size()));
        }

        // A book: two chapters with text -> a page break at the second.
        auto ents = good_epub();
        for (auto& e : ents)
            if (e.name == "OEBPS/Text/ch2.xhtml")
                e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h2>Two</h2><p>Second &amp; last.</p></body></html>";
        core::Book book;
        const bool opened = book.open_bytes(make_zip(ents));
        check("convert: fixture opens", opened, book.error());
        const cv::Doc doc = cv::build(book);
        {
            int brk = -1, n = 0;
            for (std::size_t i = 0; i < doc.blocks.size(); ++i)
                if (doc.blocks[i].page_break) { brk = int(i); ++n; }
            check("convert: page breaks after the cover and at the second chapter's heading",
                  n == 2 && brk >= 0 && doc.blocks[std::size_t(brk)].kind == cv::BlockKind::Heading &&
                  cv::block_text(doc.blocks[std::size_t(brk)]) == "Two" && doc.blocks.size() > 1 &&
                  doc.blocks[1].page_break, std::to_string(n));
            check("convert: the cover comes first, flagged, no page break before it",
                  !doc.blocks.empty() && doc.blocks[0].cover && doc.blocks[0].kind == cv::BlockKind::Image &&
                  !doc.blocks[0].page_break);
            check("convert: meta and cover carried", doc.meta.title == book.meta().title &&
                  doc.cover == "OEBPS/Images/cover.png");
        }

        // The ODT.
        {
            std::string err;
            const std::string odt = cv::to_odt(doc, book, err);
            check("odt: written", !odt.empty(), err);
            core::Zip z;
            const bool zok = z.open_bytes(odt);
            check("odt: mimetype first, stored, the ODF type",
                  zok && !z.entries().empty() && z.entries()[0].name == "mimetype" && z.entries()[0].method == 0 &&
                  z.read("mimetype").value_or("") == "application/vnd.oasis.opendocument.text");
            check("odt: the five parts", zok && z.has("content.xml") && z.has("styles.xml") &&
                  z.has("meta.xml") && z.has("META-INF/manifest.xml"));
            bool well = true;
            for (const char* part : {"content.xml", "styles.xml", "meta.xml", "META-INF/manifest.xml"}) {
                pugi::xml_document x;
                const auto s = z.read(part).value_or("");
                if (!x.load_buffer(s.data(), s.size())) well = false;
            }
            check("odt: every part is well-formed XML", well);
            const std::string content = z.read("content.xml").value_or("");
            check("odt: the heading is an outline heading",
                  content.find("text:outline-level=\"2\">Two</text:h>") != std::string::npos,
                  content.substr(0, 0));
            check("odt: the chapter's page break is an automatic style",
                  content.find("style:parent-style-name=\"Heading_20_2\"><style:paragraph-properties fo:break-before=\"page\"/>") != std::string::npos);
            check("odt: text escaped", content.find("Second &amp; last.") != std::string::npos);
            check("odt: the paragraph after a heading is First Paragraph",
                  content.find("<text:p text:style-name=\"First_20_Paragraph\">Second") != std::string::npos);
            const std::string meta = z.read("meta.xml").value_or("");
            check("odt: meta has the title and authors",
                  meta.find("<dc:title>Tapper</dc:title>") != std::string::npos &&
                  meta.find("Scott, Second Author") != std::string::npos, meta);
        }
        {
            // Emphasis -> T<bits> automatic text styles.
            cv::Doc d2;
            d2.blocks = blocks("<p><b><i>both</i></b> plain <sup>2</sup></p><p>  a\ttab</p>");
            std::string err;
            core::Book none;
            core::Zip z;
            z.open_bytes(cv::to_odt(d2, none, err));
            const std::string c = z.read("content.xml").value_or("");
            check("odt: bold+italic is T3, defined once",
                  c.find("<text:span text:style-name=\"T3\">both</text:span>") != std::string::npos &&
                  c.find("style:name=\"T3\"") != std::string::npos);
            check("odt: superscript", c.find("style:text-position=\"super 58%\"") != std::string::npos);
            check("odt: the second paragraph is Text Body (indented)",
                  c.find("<text:p text:style-name=\"Text_20_Body\">a tab</text:p>") != std::string::npos, c);
        }
        // -- s014 m1b: every scene break becomes "* * *" --------------------
        {
            check("breaks: text marks", cv::is_break_text("* * *") && cv::is_break_text("\xE2\x9C\xA6 \xE2\x9C\xA6 \xE2\x9C\xA6") &&
                  cv::is_break_text("\xE2\xB8\xBB") && cv::is_break_text("\xE2\x80\x94\xE2\x80\x94") &&
                  cv::is_break_text("\xE2\x9D\x96") && cv::is_break_text("\xC2\xA0\xE2\x80\x95\xC2\xA0"));
            check("breaks: not a break", !cv::is_break_text("\xE2\x80\x94") && !cv::is_break_text("...") &&
                  !cv::is_break_text("* Note *") && !cv::is_break_text(""));
            check("breaks: class hints", cv::hints_break(" scenebreak") &&
                  cv::hints_break(" sep") && cv::hints_break(" hr-ornament") && cv::hints_break(" divider3") &&
                  !cv::hints_break(" mbppagebreak") && !cv::hints_break(" page-break") && !cv::hints_break(" chrome") &&
                  !cv::hints_break(" calibre1"));
            auto png = [](unsigned w, unsigned h) {
                std::string s("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR", 16);
                for (unsigned v : {w, h}) for (int k = 3; k >= 0; --k) s += char((v >> (8 * k)) & 0xff);
                return s;
            };
            const cv::Size ps = cv::image_size(png(640, 48));
            check("breaks: PNG size read", ps.w == 640 && ps.h == 48);
            check("breaks: GIF / JPEG size read",
                  cv::image_size(std::string("GIF89a\x20\x01\x10\x00", 10)).w == 288 &&
                  cv::image_size(std::string("\xFF\xD8\xFF\xE0\x00\x04\x00\x00\xFF\xC0\x00\x11\x08\x01\x2C\x02\x58", 17)).h == 300);

            auto doc_of = [&](const std::string& body) {
                cv::Doc d;
                blocks(body).swap(d.blocks);
                for (auto& b : d.blocks) b.chapter = 0;
                return d;
            };
            std::map<std::string, cv::Size> sz = {
                {"OEBPS/Text/orn.png", {300, 40}},    // a short wide strip
                {"OEBPS/Text/tiny.png", {48, 48}},    // a small ornament
                {"OEBPS/Text/map.png", {900, 1200}},  // a real figure
                {"OEBPS/Text/x.png", {400, 400}},
            };
            auto size_of = [&](const std::string& p) { auto it = sz.find(p); return it == sz.end() ? cv::Size{} : it->second; };
            auto kinds = [](const cv::Doc& d) {
                std::string k;
                for (const auto& b : d.blocks)
                    k += b.kind == cv::BlockKind::SceneBreak ? "B" : b.kind == cv::BlockKind::Image ? "I"
                       : b.kind == cv::BlockKind::Heading ? "H" : "p";
                return k;
            };
            {
                cv::Doc d = doc_of("<p>a</p><p>\xE2\x9D\xA7</p><p>b</p><div><img src=\"orn.png\"/></div><p>c</p>"
                                   "<p><img src=\"tiny.png\"/></p><p>d</p><div class=\"scene-break\"></div><p>e</p>"
                                   "<p class=\"sep\">&nbsp;</p><p>f</p><div><img src=\"x.png\" alt=\"divider\"/></div><p>g</p>"
                                   "<div><img src=\"map.png\"/></div><p>h</p><p>\xE2\xB8\xBB</p><p>i</p>");
                cv::normalize_breaks(d, size_of);
                check("breaks: glyph, strip, tiny, empty div, nbsp p, alt, three-em dash -> breaks; a map stays",
                      kinds(d) == "pBpBpBpBpBpBpIpBp", kinds(d));
                bool all = true;
                for (const auto& b : d.blocks)
                    if (b.kind == cv::BlockKind::SceneBreak && (cv::block_text(b) != "* * *" || b.align != cv::Align::Center))
                        all = false;
                check("breaks: every one reads * * *, centred", all);
            }
            {
                cv::Doc d = doc_of("<p>\xE2\x9D\xA7</p><h2>Two</h2><hr/><p>a</p><hr/><hr/><p>b</p><hr/>");
                cv::normalize_breaks(d, size_of);
                check("breaks: at the start, after a heading, doubled, at the end -> dropped / one",
                      kinds(d) == "HpBp", kinds(d));
            }
            {
                cv::Doc d = doc_of("<p>a</p><p>* * *</p><h2>Next</h2><p>b</p>");
                cv::normalize_breaks(d, size_of);
                check("breaks: a break just before a heading is dropped", kinds(d) == "pHp", kinds(d));
            }
            {
                cv::Doc d = doc_of("<p>a</p><p>b</p><hr/><p>c</p><p>d</p>");
                d.blocks[2].chapter = 1;   // the hr opens chapter 1's file
                d.blocks[2].page_break = true;
                d.blocks[3].chapter = 1;
                d.blocks[4].chapter = 1;
                cv::normalize_breaks(d, size_of);
                check("breaks: a dropped chapter opener hands on its page break",
                      kinds(d) == "pppp" && d.blocks[2].page_break && cv::block_text(d.blocks[2]) == "c", kinds(d));
            }
            {
                cv::Doc d = doc_of("<p>a</p><div><img src=\"same.png\"/></div><p>b</p><div><img src=\"same.png\"/></div>"
                                   "<p>c</p><div><img src=\"once.png\"/></div><p>e</p>");
                sz["OEBPS/Text/same.png"] = {200, 180};
                sz["OEBPS/Text/once.png"] = {200, 180};
                cv::normalize_breaks(d, size_of);
                check("breaks: an image used twice standalone is an ornament; once is a figure",
                      kinds(d) == "pBpBpIp", kinds(d));
            }
            {
                cv::Doc d = doc_of("<p>a</p><div><img src=\"tiny.png\"/></div><p>b</p>");
                d.cover = "OEBPS/Text/tiny.png";
                cv::normalize_breaks(d, size_of);
                check("breaks: never the cover", kinds(d) == "pIp", kinds(d));
            }
        }
        // -- s014 m2: anchors, the cover, the TOC, pictures -----------------
        {
            {
                auto b = blocks("<div id=\"top\"></div><h2 id=\"c1\">One</h2><p>a <a id=\"mid\"/>b</p>"
                                "<p><a name=\"old\"></a>c</p><span id=\"tail\"></span>");
                check("anchors: ids land on their blocks",
                      b.size() == 3 && b[0].anchors == std::vector<std::string>{"top", "c1"} &&
                      b[1].anchors == std::vector<std::string>{"mid"} &&
                      b[2].anchors == std::vector<std::string>{"old", "tail"});
            }
            {
                cv::Doc d;
                d.cover = "OEBPS/c.png";
                d.blocks = blocks("<p>text</p>");
                cv::place_cover(d);
                check("cover: put first, flagged, the text after it on a new page",
                      d.blocks.size() == 2 && d.blocks[0].cover && d.blocks[0].runs[0].image == "OEBPS/c.png" &&
                      d.blocks[1].page_break);
                cv::Doc e;
                e.cover = "OEBPS/Text/c.png";
                e.blocks = blocks("<div><img src=\"c.png\"/></div><p>text</p>");
                cv::place_cover(e);
                check("cover: a chapter that shows it already is not doubled", e.blocks.size() == 2 && e.blocks[0].cover);
            }
            {
                cv::Doc d;
                std::vector<cv::Block> c3 = blocks("<p class=\"chap\">CHAPTER 1O</p><p>Doc strode in.</p>"
                                                   "<p id=\"s2\">THE TRAIN</p><p id=\"long\">" + std::string(200, 'w') + "</p>"
                                                   "<h1>Kept</h1>");
                d.blocks = c3;
                d.toc = {core::TocEntry{"Chapter 10", "OEBPS/Text/c.xhtml", "", 0, 3},
                         core::TocEntry{"The Train", "OEBPS/Text/c.xhtml", "s2", 1, 3},
                         core::TocEntry{"Long", "OEBPS/Text/c.xhtml", "long", 0, 3},
                         core::TocEntry{"Elsewhere", "OEBPS/Text/z.xhtml", "", 0, 9}};
                cv::apply_toc(d);
                check("toc: an OCR chapter title becomes Heading 1",
                      d.blocks[0].kind == cv::BlockKind::Heading && d.blocks[0].level == 1);
                check("toc: a fragment target at depth 1 becomes Heading 2",
                      d.blocks[2].kind == cv::BlockKind::Heading && d.blocks[2].level == 2);
                check("toc: prose is never promoted; other text untouched",
                      d.blocks[3].kind == cv::BlockKind::Para && d.blocks[1].kind == cv::BlockKind::Para &&
                      d.blocks[4].level == 1);
            }
            {
                const auto a = cv::fit_inches({1600, 2400}, 6.5, 8.8);
                const auto b = cv::fit_inches({96, 48}, 6.5, 8.0);
                const auto c = cv::fit_inches({}, 6.5, 8.0);
                check("pictures: fit to the page, 96 dpi, unknown 4 x 3",
                      std::abs(a.h - 8.8) < 1e-9 && std::abs(a.w - 8.8 * 1600 / 2400) < 1e-9 &&
                      b.w == 1.0 && b.h == 0.5 && c.w == 4 && c.h == 3);
                const auto s1 = cv::image_size("<?xml version=\"1.0\"?><svg xmlns=\"x\" width=\"600\" height=\"800px\">");
                const auto s2 = cv::image_size("<svg viewBox=\"0 0 1200 1600\" width=\"100%\">");
                check("pictures: SVG size from width/height, else the viewBox",
                      s1.w == 600 && s1.h == 800 && s2.w == 1200 && s2.h == 1600);
            }
            {
                // The fixture book, chapter 1 with an inline picture, chapter 2 a heading.
                auto ents2 = good_epub();
                for (auto& e : ents2) {
                    if (e.name == "OEBPS/Text/ch 1.xhtml")
                        e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h1>One</h1>"
                                 "<p>Look <img src=\"../Images/pic.png\" alt=\"x\"/> here.</p></body></html>";
                    if (e.name == "OEBPS/Text/ch2.xhtml")
                        e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h2>Two</h2><p>end</p></body></html>";
                    if (e.name == "OEBPS/content.opf") {
                        // nav in the spine: it must be skipped
                        const std::string from = "<opf:itemref idref=\"c1\"/>";
                        e.data.replace(e.data.find(from), from.size(), "<opf:itemref idref=\"nav\"/>" + from);
                    }
                    if (e.name == "OEBPS/nav.xhtml")
                        e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><p>NAVTEXT</p></body></html>";
                }
                ents2.push_back({"OEBPS/Images/pic.png", kPng, 0});
                core::Book bk;
                check("m2 fixture opens", bk.open_bytes(make_zip(ents2)), bk.error());
                const cv::Doc d2 = cv::build(bk);
                bool nav = false;
                for (const auto& b : d2.blocks) if (cv::block_text(b).find("NAVTEXT") != std::string::npos) nav = true;
                check("convert: the nav document is skipped", !nav);
                std::string err;
                core::Zip z;
                const bool zok = z.open_bytes(cv::to_odt(d2, bk, err));
                const std::string c = z.read("content.xml").value_or("");
                const std::string man = z.read("META-INF/manifest.xml").value_or("");
                check("odt: two pictures, each once, in the manifest",
                      zok && z.has("Pictures/1_cover.png") && z.has("Pictures/2_pic.png") && z.entries().size() == 7 &&
                      man.find("Pictures/1_cover.png\" manifest:media-type=\"image/png\"") != std::string::npos, man);
                check("odt: the picture stored, not deflated",
                      zok && z.find("Pictures/1_cover.png") && z.find("Pictures/1_cover.png")->method == 0);
                std::size_t frames = 0;
                for (std::size_t at = 0; (at = c.find("<draw:frame", at)) != std::string::npos; ++at) ++frames;
                check("odt: two frames (the cover page and the inline one)", frames == 2, std::to_string(frames));
                check("odt: the Contents index lists both headings, linked",
                      c.find("<text:table-of-content ") != std::string::npos &&
                      c.find("xlink:href=\"#One|outline\"") != std::string::npos &&
                      c.find("text:style-name=\"Contents_20_2\"><text:a xlink:type=\"simple\" xlink:href=\"#Two|outline\"") != std::string::npos);
                check("odt: Contents after the cover, on its own page",
                      c.find("<draw:frame") < c.find("<text:table-of-content ") && c.find("PTocHead") != std::string::npos);
                pugi::xml_document x;
                check("odt: content with pictures and index is well-formed", x.load_buffer(c.data(), c.size()));
                const std::string st = z.read("styles.xml").value_or("");
                pugi::xml_document xs;
                check("odt: styles with the Contents styles are well-formed",
                      xs.load_buffer(st.data(), st.size()) && st.find("Contents_20_3") != std::string::npos);
            }
        }
        // -- s014 m2b: American punctuation ------------------------------------
        {
            const std::string L = "\xE2\x80\x98", R = "\xE2\x80\x99", LD = "\xE2\x80\x9C", RD = "\xE2\x80\x9D",
                              EN = "\xE2\x80\x93", EM = "\xE2\x80\x94";
            auto am = [](const std::string& s) { return cv::americanize_text(s); };
            check("american: British dialogue -> doubles, stops inside",
                  am(L + "Come here," + R + " he said. " + L + "I want you." + R) ==
                  LD + "Come here," + RD + " he said. " + LD + "I want you." + RD, am(L + "Come here," + R + " he said."));
            check("american: a period after a quoted word moves in; apostrophes stay",
                  am("She called it " + L + "rubbish" + R + ". He didn" + R + "t agree.") ==
                  "She called it " + LD + "rubbish." + RD + " He didn" + R + "t agree.");
            check("american: nested doubles -> singles, comma in, Mr -> Mr.",
                  am(L + "He said " + LD + "No" + RD + ", and left," + R + " Mr Smith said.") ==
                  LD + "He said " + L + "No," + R + " and left," + RD + " Mr. Smith said.");
            check("american: a plural possessive is not a close; spaced en dashes close up",
                  am(L + "The boys" + R + " toys were " + EN + " as ever " + EN + " everywhere." + R) ==
                  LD + "The boys" + R + " toys were" + EM + "as ever" + EM + "everywhere." + RD);
            check("american: a dash before the closing quote",
                  am(L + "I was going to " + EN + R + " she began.") == LD + "I was going to" + EM + RD + " she began.");
            check("american: straight quotes; a range dash stays",
                  am("'Hello,' said Dr Watson. 'Born 1914" + EN + "18.'") ==
                  LD + "Hello," + RD + " said Dr. Watson. " + LD + "Born 1914" + EN + "18." + RD);
            check("american: a book already in doubles keeps them (stops still go in)",
                  am(LD + "Yes" + RD + ", she said, " + LD + "and " + L + "nested" + R + " too" + RD + ".") ==
                  LD + "Yes," + RD + " she said, " + LD + "and " + L + "nested" + R + " too." + RD);
            check("american: an ellipsis is not moved; ? stays outside",
                  am(L + "Wait" + R + "... was it " + L + "fine" + R + "?") == LD + "Wait" + RD + "... was it " + LD + "fine" + RD + "?");
            check("american: Mr only before a name; Mrs. already done is left",
                  am("Mr and Mrs. Jones; mr smith; the Dr said") == "Mr and Mrs. Jones; mr smith; the Dr said");
            check("american: a long speech's open-only paragraph",
                  am(L + "It went on and on, and then") == LD + "It went on and on, and then");
            // Runs keep their styles across the rewrite.
            cv::Doc d;
            d.blocks = blocks("<p>&#8216;<i>Never</i>&#8217;, he said &#8211; twice.</p>");
            const auto st = cv::americanize(d);
            check("american: styles survive; counts reported",
                  d.blocks.size() == 1 && d.blocks[0].runs.size() == 3 && d.blocks[0].runs[1].text == "Never" &&
                  d.blocks[0].runs[1].style == cv::kItalic && d.blocks[0].runs[2].text == "," + RD + " he said" + EM + "twice." &&
                  st.quotes == 2 && st.moved == 1 && st.dashes == 1,
                  d.blocks.empty() ? "" : cv::block_text(d.blocks[0]));
            cv::Doc p;
            p.blocks = blocks("<pre>'a' -- 'b' </pre><p>* * *</p>");
            cv::americanize(p);
            check("american: pre and scene breaks untouched", cv::block_text(p.blocks[0]) == "'a' -- 'b' ");
        }
        // -- s014 m3: RTF ----------------------------------------------------
        {
            auto ents3 = good_epub();
            for (auto& e : ents3) {
                if (e.name == "OEBPS/Text/ch 1.xhtml")
                    e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h1>One {x}</h1>"
                             "<p>A <i>quiet</i> back\\slash, caf\xC3\xA9 \xF0\x9F\x98\x80 <img src=\"../Images/pic.gif\"/></p>"
                             "<pre>tab\there</pre></body></html>";
                if (e.name == "OEBPS/Text/ch2.xhtml")
                    e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h2>Two</h2><p>end</p></body></html>";
            }
            ents3.push_back({"OEBPS/Images/pic.gif", std::string("GIF89a\x02\x00\x02\x00", 10), 0});
            core::Book bk;
            bk.open_bytes(make_zip(ents3));
            const cv::Doc d3 = cv::build(bk);
            std::string err;
            const std::string r = cv::to_rtf(d3, bk, err);
            int depth = 0, low = 0;
            for (std::size_t i = 0; i < r.size(); ++i) {
                if (r[i] == '\\') { ++i; continue; }
                if (r[i] == '{') ++depth;
                else if (r[i] == '}') { --depth; low = std::min(low, depth); }
            }
            check("rtf: a header, braces balanced", r.rfind("{\\rtf1\\ansi", 0) == 0 && depth == 0 && low >= 0,
                  std::to_string(depth));
            check("rtf: braces and backslashes in text escaped",
                  r.find("One \\{x\\}") != std::string::npos && r.find("back\\\\slash") != std::string::npos);
            check("rtf: non-ASCII as \\uN?, past the BMP as a surrogate pair",
                  r.find("caf\\u233?") != std::string::npos && r.find("\\u-10179?\\u-8704?") != std::string::npos);
            check("rtf: italic run, tab", r.find("{\\i quiet}") != std::string::npos && r.find("tab\\tab here") != std::string::npos);
            check("rtf: headings carry outline levels",
                  r.find("\\s3\\outlinelevel0") != std::string::npos && r.find("\\s4\\outlinelevel1") != std::string::npos);
            check("rtf: the cover as a PNG picture, scaled to the page",
                  r.find("{\\pict\\pngblip\\picw") != std::string::npos);
            check("rtf: a GIF has no RTF form and is left out", r.find("GIF89a") == std::string::npos &&
                  r.find("47494638") == std::string::npos);
            std::size_t brk = 0;
            for (std::size_t at = 0; (at = r.find("\\pagebb", at)) != std::string::npos; ++at) ++brk;
            check("rtf: page breaks -- Contents, chapter 1, chapter 2", brk == 3, std::to_string(brk));
            check("rtf: the Contents is a TOC field filled with the headings",
                  r.find("TOC \\\\o \"1-3\"") != std::string::npos && r.find("\\s15") != std::string::npos);
            check("rtf: title and authors in \\info",
                  r.find("{\\title Tapper}") != std::string::npos && r.find("{\\author Scott, Second Author}") != std::string::npos);
        }
        // -- s014 m4: DOCX ---------------------------------------------------
        {
            auto ents4 = good_epub();
            for (auto& e : ents4) {
                if (e.name == "OEBPS/Text/ch 1.xhtml")
                    e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h1>One &amp; only</h1>"
                             "<p>A <b><i>loud</i></b> word <img src=\"../Images/v.svg\"/> <img src=\"../Images/g.gif\"/></p>"
                             "<p style=\"text-align:right\">right<br/>side</p></body></html>";
                if (e.name == "OEBPS/Text/ch2.xhtml")
                    e.data = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><h2>Two</h2><p>end</p></body></html>";
            }
            ents4.push_back({"OEBPS/Images/g.gif", std::string("GIF89a\x10\x00\x08\x00", 10), 0});
            ents4.push_back({"OEBPS/Images/v.svg", "<svg width=\"10\" height=\"10\"/>", 8});
            core::Book bk;
            bk.open_bytes(make_zip(ents4));
            const cv::Doc d4 = cv::build(bk);
            std::string err;
            core::Zip z;
            const bool zok = z.open_bytes(cv::to_docx(d4, bk, err));
            check("docx: the package parts", zok && z.has("[Content_Types].xml") && z.has("_rels/.rels") &&
                  z.has("word/document.xml") && z.has("word/styles.xml") && z.has("word/settings.xml") &&
                  z.has("word/_rels/document.xml.rels") && z.has("docProps/core.xml"));
            bool well = true;
            for (const auto& e : z.entries()) {
                if (e.name.size() < 4 || (e.name.substr(e.name.size() - 4) != ".xml" && e.name.substr(e.name.size() - 5) != ".rels")) continue;
                const auto x = z.read(e.name).value_or("");
                pugi::xml_document doc;
                if (!doc.load_buffer(x.data(), x.size())) well = false;
            }
            check("docx: every XML part is well-formed", well);
            const std::string doc = z.read("word/document.xml").value_or("");
            const std::string rels = z.read("word/_rels/document.xml.rels").value_or("");
            check("docx: PNG cover and GIF in, SVG left out",
                  z.has("word/media/1_cover.png") && z.has("word/media/2_g.gif") && z.entries().size() == 10 &&
                  rels.find("Target=\"media/2_g.gif\"") != std::string::npos);
            check("docx: two drawings", doc.find("rIdImg1") != std::string::npos && doc.find("rIdImg2") != std::string::npos &&
                  doc.find("rIdImg3") == std::string::npos);
            check("docx: heading style, bookmark, escaped text",
                  doc.find("<w:pStyle w:val=\"Heading1\"/><w:pageBreakBefore/></w:pPr><w:bookmarkStart w:id=\"1\" w:name=\"_Toc1\"/>"
                           "<w:r><w:t xml:space=\"preserve\">One &amp; only</w:t></w:r><w:bookmarkEnd w:id=\"1\"/>") != std::string::npos);
            check("docx: bold+italic run; right-aligned paragraph with a break",
                  doc.find("<w:rPr><w:b/><w:bCs/><w:i/><w:iCs/></w:rPr><w:t xml:space=\"preserve\">loud") != std::string::npos &&
                  doc.find("<w:jc w:val=\"right\"/></w:pPr><w:r><w:t xml:space=\"preserve\">right</w:t></w:r><w:r><w:br/></w:r>") != std::string::npos);
            check("docx: the TOC field links both headings and ends in its last entry",
                  doc.find("<w:hyperlink w:anchor=\"_Toc1\"") != std::string::npos &&
                  doc.find("<w:hyperlink w:anchor=\"_Toc2\"") != std::string::npos &&
                  doc.find("</w:hyperlink><w:r><w:fldChar w:fldCharType=\"end\"/></w:r></w:p>") != std::string::npos);
            check("docx: Word updates fields on open",
                  z.read("word/settings.xml").value_or("").find("<w:updateFields w:val=\"true\"/>") != std::string::npos);
            check("docx: title and authors", z.read("docProps/core.xml").value_or("").find("<dc:creator>Scott, Second Author</dc:creator>") != std::string::npos);
            check("docx: Letter, 1 in margins", doc.find("<w:pgSz w:w=\"12240\" w:h=\"15840\"/>") != std::string::npos);
        }
        // -- s014 m5: the batch plan ---------------------------------------------
        {
            namespace fs = std::filesystem;
            const fs::path root = fs::temp_directory_path() / ("kaflip_batch_" + std::to_string(::getpid()));
            fs::remove_all(root);
            fs::create_directories(root / "lib" / "Doc Savage");
            fs::create_directories(root / "lib" / "other" / ".hidden");
            auto touch = [](const fs::path& p) { std::ofstream(p) << "x"; };
            touch(root / "lib" / "Doc Savage" / "Brand.epub");
            touch(root / "lib" / "other" / "Brand.EPUB");
            touch(root / "lib" / "other" / ".hidden" / "secret.epub");
            touch(root / "lib" / "other" / "notes.txt");
            touch(root / "loose.epub");
            const std::string lib = (root / "lib").string(), out = (root / "out").string();
            auto plan = cv::plan_batch({lib, (root / "loose.epub").string(), (root / "nothere").string(),
                                        (root / "lib" / "other" / "notes.txt").string()},
                                       {cv::Format::Odt, cv::Format::Docx}, out, false);
            std::set<std::string> outs;
            for (const auto& j : plan.jobs) outs.insert(fs::relative(j.out, out).string());
            check("batch: folders recursive, hidden skipped, any-case .epub, two formats each",
                  plan.jobs.size() == 6 && outs.count("Doc Savage/Brand.odt") && outs.count("other/Brand.docx") &&
                  outs.count("loose.odt") && !outs.count("other/.hidden/secret.odt"),
                  std::to_string(plan.jobs.size()));
            check("batch: a missing path and a non-epub are errors", plan.errors.size() == 2);
            auto flat = cv::plan_batch({(root / "lib" / "Doc Savage" / "Brand.epub").string(),
                                        (root / "lib" / "other" / "Brand.EPUB").string()},
                                       {cv::Format::Rtf}, out, false);
            check("batch: one name twice in one folder -> _2",
                  flat.jobs.size() == 2 && fs::path(flat.jobs[0].out).filename() == "Brand.rtf" &&
                  fs::path(flat.jobs[1].out).filename() == "Brand_2.rtf");
            auto beside = cv::plan_batch({lib}, {cv::Format::Odt}, "", false);
            check("batch: no out folder -> beside each book",
                  beside.jobs.size() == 2 && fs::path(beside.jobs[0].out).parent_path() == fs::path(beside.jobs[0].in).parent_path());
            auto dup = cv::plan_batch({lib, (root / "lib" / "Doc Savage").string()}, {cv::Format::Odt}, out, false);
            check("batch: a book reached twice is planned once", dup.jobs.size() == 2);
            // Up to date: an output newer than its book is skipped, unless forced.
            fs::create_directories(root / "out" / "Doc Savage");
            touch(root / "out" / "Doc Savage" / "Brand.odt");
            fs::last_write_time(root / "lib" / "Doc Savage" / "Brand.epub",
                                fs::last_write_time(root / "out" / "Doc Savage" / "Brand.odt") - std::chrono::hours(1));
            auto again = cv::plan_batch({lib}, {cv::Format::Odt}, out, false);
            int skips = 0;
            for (const auto& j : again.jobs) skips += j.skip;
            auto forced = cv::plan_batch({lib}, {cv::Format::Odt}, out, true);
            int fskips = 0;
            for (const auto& j : forced.jobs) fskips += j.skip;
            check("batch: up to date is skipped; force converts it", skips == 1 && fskips == 0);
            fs::remove_all(root);
            check("batch: format lists", cv::formats_from_list("odt, docx,odt")->size() == 2 &&
                  cv::formats_from_list("all")->size() == 3 && !cv::formats_from_list("odt,mobi") &&
                  !cv::formats_from_list(""));
        }
        // -- s014 m6: the Convert window's remembered choices --------------------
        {
            cv::Prefs p;
            p.formats = {cv::Format::Docx, cv::Format::Odt};
            p.american = true;
            p.to_folder = true;
            p.folder = "/home/scott/Converted \"x\"";
            p.force = true;
            cv::Prefs back;
            check("prefs: round trip", cv::prefs_from_json(cv::prefs_to_json(p), back) && back == p);
            cv::Prefs d;
            check("prefs: unknown / bad fields keep the defaults",
                  cv::prefs_from_json("{\"formats\":[\"mobi\",7],\"american\":\"yes\",\"extra\":1}", d) && d == cv::Prefs{});
            check("prefs: not JSON is refused", !cv::prefs_from_json("formats=odt", d));
        }
        {
            check("convert: format names", cv::format_from_name(".ODT") == cv::Format::Odt &&
                  cv::format_from_name("docx") == cv::Format::Docx && !cv::format_from_name("mobi"));
            check("convert: output path beside or in a folder",
                  cv::output_path("/books/Brand.epub", "", cv::Format::Odt) == "/books/Brand.odt" &&
                  cv::output_path("/books/Brand.epub", "/out", cv::Format::Rtf) == "/out/Brand.rtf");
            check("convert: xml_escape drops control characters",
                  cv::xml_escape("a<b>&\"\x01" "c") == "a&lt;b&gt;&amp;&quot;c");
        }
    }

    std::cout << "-----------------------------------------------\n";
    std::cout << g_pass << " pass / " << g_fail << " fail\n";
    return g_fail == 0 ? 0 : 1;
}
