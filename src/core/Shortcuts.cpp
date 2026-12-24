#include "core/Shortcuts.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace kaflip::core {

// ─────────────────────────────────────────────────────────────────────────────
// Accel formatting
// ─────────────────────────────────────────────────────────────────────────────
namespace {

std::string lower(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) o += char(std::tolower((unsigned char)c));
    return o;
}

// GTK key name -> display glyph. Single alpha keys uppercase; named keys map to a
// glyph where one reads better, otherwise the name is prettified.
std::string map_key(const std::string& key) {
    if (key.empty()) return "";
    static const std::map<std::string, std::string> named = {
        {"comma", ","},     {"period", "."},     {"question", "?"},
        {"slash", "/"},     {"minus", "\u2212"}, {"plus", "+"},
        {"equal", "="},     {"space", "Space"},
        {"Return", "Enter"},{"Escape", "Esc"},
        {"Left", "\u2190"}, {"Right", "\u2192"}, {"Up", "\u2191"}, {"Down", "\u2193"},
        {"Delete", "Del"},  {"BackSpace", "Backspace"},
        {"Page_Up", "Page Up"}, {"Page_Down", "Page Down"},
        {"KP_Add", "Keypad +"}, {"KP_Subtract", "Keypad \u2212"}, {"KP_0", "Keypad 0"},
    };
    auto it = named.find(key);
    if (it != named.end()) return it->second;
    if (key.size() == 1) {
        std::string s = key;
        s[0] = char(std::toupper((unsigned char)s[0]));
        return s;
    }
    std::string s = key;
    for (char& c : s)
        if (c == '_') c = ' ';
    return s;
}

// Split an accel into its modifier flags + bare key name. Shared by
// format_accel and any future consumer so they can't disagree.
struct Parsed { bool ctrl = false, alt = false, shift = false, super = false; std::string key; };

Parsed parse_accel(const std::string& accel) {
    Parsed p;
    std::size_t i = 0;
    while (i < accel.size()) {
        if (accel[i] == '<') {
            std::size_t j = accel.find('>', i);
            if (j == std::string::npos) break;
            const std::string ml = lower(accel.substr(i + 1, j - i - 1));
            if (ml == "ctrl" || ml == "control" || ml == "primary") p.ctrl = true;
            else if (ml == "alt" || ml == "mod1")                   p.alt = true;
            else if (ml == "shift")                                 p.shift = true;
            else if (ml == "super" || ml == "meta" || ml == "mod4") p.super = true;
            i = j + 1;
        } else {
            p.key = accel.substr(i);
            break;
        }
    }
    return p;
}

}  // namespace

std::string format_accel(const std::string& accel) {
    const Parsed p = parse_accel(accel);
    const std::string k = map_key(p.key);
    std::string out;
    auto add = [&](const std::string& s) {
        if (!out.empty()) out += "+";
        out += s;
    };
    if (p.ctrl)  add("Ctrl");
    if (p.alt)   add("Alt");
    if (p.shift) add("Shift");
    if (p.super) add("Super");
    if (!k.empty()) add(k);
    return out;
}

std::string ShortcutSpec::display_keys() const {
    if (!keys.empty()) return keys;
    std::string out;
    for (const auto& a : accels) {
        if (!out.empty()) out += "  /  ";
        out += format_accel(a);
    }
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// The registry  (authored section [A-Z] -> row)
// ─────────────────────────────────────────────────────────────────────────────
const std::vector<ShortcutSpec>& shortcut_registry() {
    // Fields: {section, action, accels, keys, description}
    // action non-empty => wired via set_accels_for_action. keys empty => derived.
    // Deliberately small -- a seed proves the SHAPE, not a product's key set. It
    // carries one doc-only row so that half of the paradigm is exercised too.
    static const std::vector<ShortcutSpec> kReg = {
        // ── Diagnostics ───────────────────────────────────────────────────────
        {"Diagnostics", "win.dump-registry", {"<Ctrl>d"}, "",
         "Dump the widget registry to the log"},

        // ── Edit (s046) ───────────────────────────────────────────────────────
        // Doc-only ON PURPOSE: an accelerator would take Ctrl+Z from every text
        // box. The window hears these instead (Shell_bindings.cpp).
        {"Edit", "", {}, "Ctrl+Z", "Undo -- anywhere but a text box (which keeps its own)"},
        {"Edit", "", {}, "Ctrl+Shift+Z  /  Ctrl+Y", "Redo"},

        // ── General ───────────────────────────────────────────────────────────
        {"General", "win.open-book",     {"<Ctrl>o"}, "", "Open a book"},       // s002
        {"General", "win.shortcuts",     {"<Ctrl>question", "<Ctrl>slash"}, "",
         "Keyboard shortcuts (this window)"},
        {"General", "win.about",         {"F1"}, "", "About Ka-flip"},
        {"General", "win.convert",       {"<Ctrl>e"}, "", "Convert -- the open book (or the library) to ODT, RTF or DOCX"},   // s014
        {"General", "win.quit",          {"<Ctrl>q"}, "", "Quit"},

        // ── Library (s011) ────────────────────────────────────────────────────
        {"Library", "win.library-search", {"<Ctrl>f"}, "", "Search the Library -- title, author or file name"},
        {"Library", "", {}, "Enter (in the search)", "Open the first book that matches"},
        {"Library", "", {}, "Esc (in the search)", "Clear the search"},

        // ── Mouse ─────────────────────────────────────────────────────────────
        // Doc-only: a gesture is not a GAction, but the reader still needs it.
        {"Mouse", "", {}, "Click a recent", "Open that book (or folder)"},

        // ── Reading (s002) ──────────────────────────────────────────────────
        // s003: page keys are doc-only ON PURPOSE -- Space and the arrows belong
        // to text boxes, so the Reader page hears them itself
        // (Shell::bind_reader_input). Chapters stay accelerators.
        {"Reading", "", {}, "Page Down  /  \u2192  /  \u2193  /  Space", "Next page (into the next chapter at the end)"},
        {"Reading", "", {}, "Page Up  /  \u2190  /  \u2191  /  Shift+Space", "Previous page (onto the last page of the chapter before)"},
        {"Reading", "", {}, "Home  /  End", "First / last page of this chapter"},
        {"Reading", "", {}, "Mouse wheel", "Turn pages"},
        // s005 -- focus mode. Escape is the window's (doc-only); taps are the page's.
        {"Reading", "win.focus-mode",    {"F11"}, "", "Focus mode -- fullscreen, the page alone"},
        {"Reading", "win.reading-style", {"<Ctrl>comma"}, "", "Reading style -- fonts, colours, page, presets"},   // s007
        {"Reading", "win.text-bigger",   {"<Ctrl>plus", "<Ctrl>equal"}, "", "Bigger text"},          // s008a
        {"Reading", "win.text-smaller",  {"<Ctrl>minus"}, "", "Smaller text"},
        {"Reading", "win.text-reset",    {"<Ctrl>0"}, "", "Text size back to 100%"},
        {"Reading", "", {}, "Esc", "Leave focus mode"},
        {"Reading", "", {}, "Click left / right third", "Turn the page (focus mode)"},
        {"Reading", "", {}, "Click the middle  /  move the mouse", "Show the bar (focus mode)"},
        {"Reading", "win.contents",      {"F9"}, "", "Contents -- jump to a chapter"},   // s008
        {"Reading", "win.bookmark",      {"<Ctrl>b"}, "", "Bookmark this page (again: remove it)"},
        {"Reading", "win.bookmarks",     {"<Ctrl><Shift>b"}, "", "Bookmarks -- the list, jump to one"},
        {"Reading", "win.chapter-next",  {"<Ctrl>Page_Down"}, "", "Next chapter"},
        {"Reading", "win.chapter-prev",  {"<Ctrl>Page_Up"},   "", "Previous chapter"},
        // s016 -- PDFs: shown as designed. Doc-only: plain letters are the Reader page's.
        {"Reading", "", {}, "S  /  Shift+S", "PDF: shift the left / right page to the other side (again: back)"},
        {"Reading", "", {}, "Right-click a page", "PDF: shift that page to the other side"},
        {"Reading", "", {}, "Ctrl+plus  /  Ctrl+minus  /  Ctrl+0", "PDF: zoom in / out / the whole page"},
        {"Reading", "", {}, "Click a link", "Follow it -- inside the book, or out to your browser"},

    };
    return kReg;
}

// ─────────────────────────────────────────────────────────────────────────────
// Collision detection
// ─────────────────────────────────────────────────────────────────────────────
std::vector<std::string> find_accel_collisions() {
    std::map<std::string, std::pair<int, bool>> seen;  // accel -> {count, any_action}
    for (const auto& s : shortcut_registry())
        for (const auto& a : s.accels) {
            auto& e = seen[a];
            e.first += 1;
            if (!s.action.empty()) e.second = true;
        }
    std::vector<std::string> out;
    for (const auto& [accel, e] : seen)
        if (e.first >= 2 && e.second) out.push_back(accel);  // std::map keeps it sorted+unique
    return out;
}

}  // namespace kaflip::core
