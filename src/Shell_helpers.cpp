#include "Shell.hpp"
#include "core/Recents.hpp"
#include "Log.hpp"

#include <gtkmm/label.h>
#include <gtkmm/alertdialog.h>
#include <gtkmm/editable.h>
#include <gtkmm/textview.h>
#include <glibmm/main.h>
#include <cmath>
#include <giomm/menuitem.h>
#include <glibmm/miscutils.h>
#include <glibmm/variant.h>

#include <ctime>
#include <filesystem>
#include <gtkmm/image.h>
#include <gtkmm/listboxrow.h>
#include "core/Tabs.hpp"
#include "Covers.hpp"
#include "StyleDialog.hpp"
#include "core/Progress.hpp"   // s009
#include <gtkmm/drawingarea.h>
#include <cairomm/context.h>
#include <cairomm/surface.h>
#include <cmath>
#include <gtkmm/flowboxchild.h>
#include <gtkmm/gestureclick.h>

// Shell_helpers.cpp -- HELPERS. Reusable orchestration called from zones,
// bindings, and handlers: the recents seam (path resolution, persist, and the
// two-surface repaint).

namespace kaflip {

std::string Shell::recents_file() const {  // helper: XDG path (UI-side resolution)
    // The UI resolves the XDG dir (Glib here) and hands the core a plain path --
    // the core stays GTK-free (docs/two-layer-seam.md).
    return (std::filesystem::path(Glib::get_user_data_dir()) / "kaflip" / "recent.json")
        .string();
}

void Shell::note_recent(const std::string& path) {  // helper: push + persist + repaint
    if (path.empty()) return;
    core::recents_add(m_recents, path);
    core::save_recents(m_recents_file, m_recents);
    rebuild_recents_menu();
    rebuild_recents_page();
}

void Shell::rebuild_recents_menu() {  // helper: repaint the submenu
    if (!m_recents_menu) return;
    m_recents_menu->remove_all();

    // Display name = folder basename; identical basenames get their parent dir
    // appended so they're distinguishable (Curvz's disambiguation).
    std::vector<std::string> names(m_recents.size());
    for (std::size_t i = 0; i < m_recents.size(); ++i)
        names[i] = std::filesystem::path(m_recents[i]).filename().string();
    for (std::size_t i = 0; i < names.size(); ++i)
        for (std::size_t j = i + 1; j < names.size(); ++j)
            if (names[i] == names[j]) {
                const std::string pi =
                    std::filesystem::path(m_recents[i]).parent_path().filename().string();
                const std::string pj =
                    std::filesystem::path(m_recents[j]).parent_path().filename().string();
                if (!pi.empty()) names[i] += "  (" + pi + ")";
                if (!pj.empty()) names[j] += "  (" + pj + ")";
            }

    for (std::size_t i = 0; i < m_recents.size(); ++i) {
        auto item = Gio::MenuItem::create(names[i], "");
        item->set_action_and_target(
            "recents.open", Glib::Variant<Glib::ustring>::create(m_recents[i]));
        m_recents_menu->append_item(item);
    }

    auto clear_section = Gio::Menu::create();
    clear_section->append("Clear recent", "recents.clear");
    m_recents_menu->append_section("", clear_section);
    if (m_recents_clear) m_recents_clear->set_enabled(!m_recents.empty());
}

void Shell::rebuild_recents_page() {  // helper: repaint the live list page
    // Clear existing rows.
    while (auto* row = m_recents_list.get_row_at_index(0))
        m_recents_list.remove(*row);

    if (m_recents.empty()) {
        auto* empty = Gtk::make_managed<Gtk::Label>("No books yet -- open one and it appears here.");
        empty->set_xalign(0.0f);
        empty->set_margin(16);
        empty->add_css_class("dim-label");
        m_recents_list.append(*empty);
        return;
    }
    // s004: a row per book -- glyph, title (the file's stem), where it lives.
    // The row's index is its place in m_recents (row_activated reads it).
    for (const auto& p : m_recents) {
        const std::filesystem::path fp(p);
        std::error_code ec;
        const bool is_book = std::filesystem::is_regular_file(fp, ec);
        auto* row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 14);
        row->add_css_class("recent-row");
        auto* icon = Gtk::make_managed<Gtk::Image>();
        icon->set_from_icon_name(is_book ? "kaflip-tab-reader-symbolic" : "folder-symbolic");
        icon->set_pixel_size(32);
        auto* text = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 2);
        auto* title = Gtk::make_managed<Gtk::Label>(is_book ? fp.stem().string() : fp.filename().string());
        title->set_xalign(0.0f);
        title->add_css_class("recent-title");
        title->set_ellipsize(Pango::EllipsizeMode::END);
        auto* where = Gtk::make_managed<Gtk::Label>(fp.parent_path().string());
        where->set_xalign(0.0f);
        where->add_css_class("recent-where");
        where->set_ellipsize(Pango::EllipsizeMode::MIDDLE);
        text->append(*title);
        text->append(*where);
        row->append(*icon);
        row->append(*text);
        m_recents_list.append(*row);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// s046 -- Undo / Redo.
// ─────────────────────────────────────────────────────────────────────────────

// Undo / Redo say what they would do, and grey when there is nothing: the
// actions (so buttons and menu items follow), the button tooltips, and the
// menu's labels -- "Undo Delete “Jade”" names the step before you take it.
void Shell::update_undo_ui() {  // helper
    // s010: one journal behind the window's Ctrl+Z -- the library's (the
    // style window keeps its own).
    if (m_act_undo) m_act_undo->set_enabled(m_lib_journal.can_undo());
    if (m_act_redo) m_act_redo->set_enabled(m_lib_journal.can_redo());
    const std::string u = m_lib_journal.undo_label();
    const std::string r = m_lib_journal.redo_label();
    if (m_edit_menu) {
        m_edit_menu->remove_all();
        m_edit_menu->append(u.empty() ? "Undo" : "Undo " + u, "win.undo");
        m_edit_menu->append(r.empty() ? "Redo" : "Redo " + r, "win.redo");
    }
}

// Is the keyboard in something that types? Then Ctrl+Z is that box's own,
// whether or not it had anything to undo.
bool Shell::focus_is_text() const {  // helper
    for (const Gtk::Widget* w = get_focus(); w; w = w->get_parent())
        if (dynamic_cast<const Gtk::TextView*>(w) || dynamic_cast<const Gtk::Editable*>(w)) return true;
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// s002 -- the reader
// ─────────────────────────────────────────────────────────────────────────────
bool Shell::open_book(const std::string& path) {  // helper: open + remember + repaint
    std::string error;
    save_library_now();   // s008: the book we are leaving keeps its place
    // s010: the sheet first, so the new book's first page lays out in its style.
    const std::string was = m_style_book;
    m_style_book = path;
    apply_style();
    if (!m_reader.open(path, error, m_library.place(path), saved_shifts(path))) {   // s008: where you left off
        m_style_book = was;
        apply_style();
        auto alert = Gtk::AlertDialog::create("Could not open this book");
        alert->set_detail(std::filesystem::path(path).filename().string() + "\n\n" + error);
        alert->show(*this);
        return false;
    }
    apply_style();   // s016: the slider is a PDF's zoom, or the text size
    note_recent(path);
    // s006: an opened book joins the library (a side effect, like recents --
    // not an undo step), with its cover thumbnail made now if it is new.
    if (const core::Book* b = m_reader.book())
        core::library::note_opened(m_library, covers::describe(*b, path));
    m_library.set_opened(path, static_cast<std::int64_t>(std::time(nullptr)));   // s011: "Recently read"
    if (m_library.sort() == core::SortBy::Recent) m_lib_tiles_stale = true;     // re-order on the way back
    if (m_style_dialog && m_reader.book() && !m_reader.is_pdf()) {   // s010: the style window follows the book
        const std::string& t = m_reader.book()->meta().title;
        m_style_dialog->set_book(path, t.empty() ? std::filesystem::path(path).stem().string() : t);
    }
    m_hero.set_visible(false);         // s004: the card replaces the hero
    m_reader.set_visible(true);
    m_reader_nav.set_visible(true);
    select_tab("reader");
    return true;
}

void Shell::update_reader_ui() {  // helper: title, "3 of 12", grey prev/next
    if (m_act_next) m_act_next->set_enabled(m_reader.can_next());
    if (m_act_prev) m_act_prev->set_enabled(m_reader.can_prev());
    if (m_act_page_next) m_act_page_next->set_enabled(m_reader.can_turn_forward());   // s003
    if (m_act_page_prev) m_act_page_prev->set_enabled(m_reader.can_turn_back());
    if (m_act_focus) m_act_focus->set_enabled(m_reader.has_book());   // s005
    if (m_act_toc) m_act_toc->set_enabled(m_reader.has_book());   // s008
    if (m_act_marks) m_act_marks->set_enabled(m_reader.has_book());
    const bool reading_pdf = m_reader.is_pdf() && m_stack.get_visible_child_name() == "reader";   // s016
    if (m_act_style) m_act_style->set_enabled(!reading_pdf);
    if (m_act_convert) m_act_convert->set_enabled(!reading_pdf);
    m_style_button.set_tooltip_text(reading_pdf ? "A PDF is shown as it was designed" : "Reading style (Ctrl+,)");
    note_place();
    update_bookmark_ui();
    const core::Book* b = m_reader.book();
    if (!b) {
        set_title("Ka-flip");
        m_chapter_label.set_text("");
        return;
    }
    const std::string title = b->meta().title.empty()
        ? std::filesystem::path(b->file()).stem().string()
        : b->meta().title;
    set_title(title + " \u2014 Ka-flip");
    // s003: "Chapter 3 of 12  ·  page 4 of 11" (the page part once it reports).
    // s008: the TOC's title for the chapter when the book has one.
    std::string where = where_title();
    if (where.empty())
        where = "Chapter " + std::to_string(m_reader.chapter() + 1) + " of " +
                std::to_string(m_reader.chapter_count());
    if (m_reader.is_pdf()) {   // s016: "The Red Door · pages 46-47"
        where = where_title();
        where += (where.empty() ? "" : "  \u00b7  ") + m_reader.pdf().where();
    } else if (m_reader.page_count() > 0)
        where += "  \u00b7  page " + std::to_string(m_reader.page() + 1) + " of " +
                 std::to_string(m_reader.page_count());
    if (m_reader.progress() >= 0)   // s009: the whole book
        where += "  \u00b7  " + core::percent_text(m_reader.progress());
    if (!b->meta().creators.empty()) where = b->meta().creators.front() + "  \u00b7  " + where;
    m_chapter_label.set_text(where);
    m_hud_label.set_text(where);   // s005: the focus HUD says the same
}

// s008: the reading position follows every report; it is written to disk
// after a second and a half of quiet (and on leaving the book or the app),
// not on every page.
void Shell::note_place() {  // helper
    const core::Book* b = m_reader.book();
    const auto at = m_reader.place();
    if (!b || !at || b->file().empty()) return;
    // s009: and how far through the book (through the end of the page on screen).
    if (m_reader.progress() >= 0) {
        const double p = m_reader.progress();
        if (m_library.progress(b->file()) != p) {
            m_library.set_progress(b->file(), p);
            m_lib_tiles_stale = true;
        }
    }
    if (m_library.place(b->file()) == at) return;
    m_library.set_place(b->file(), *at);
    m_place_timer.disconnect();
    m_place_timer = Glib::signal_timeout().connect([this] {
        save_library_now();
        return false;
    }, 1500);
}

void Shell::save_library_now() {  // helper
    m_place_timer.disconnect();
    if (m_library_file.empty()) return;
    if (!m_library.save(m_library_file))
        if (auto lg = log::get(log::Area::Library)) lg->warn("could not save {}", m_library_file);
}

void Shell::update_bookmark_ui() {  // helper
    const core::Book* b = m_reader.book();
    const auto at = m_reader.place();
    const bool ready = b && at && m_reader.page_start() >= 0;
    if (m_act_mark) m_act_mark->set_enabled(ready);
    bool marked = false;
    if (ready)
        if (auto item = m_library.get(core::Library::book_id(b->file()))) {
            marked = !marks_here(*item).empty();
        }
    m_mark_button.set_icon_name(marked ? "kaflip-bookmarked-symbolic" : "kaflip-bookmark-symbolic");
    m_mark_button.set_tooltip_text(marked ? "Remove this page's bookmark (Ctrl+B)" : "Bookmark this page (Ctrl+B)");
    if (marked) m_mark_button.add_css_class("marked");
    else        m_mark_button.remove_css_class("marked");
}

// s008: "The Red Door" -- the TOC entry the reader is in, or "" (no TOC, or
// the cover before the first entry). Long titles are cut to keep the bar sane.
std::string Shell::where_title() const {  // helper
    const core::Book* b = m_reader.book();
    if (!b) return {};
    const int i = core::toc_index_for(b->toc(), m_reader.toc_spot());
    if (i < 0) return {};
    std::string t = b->toc()[static_cast<std::size_t>(i)].title;
    if (g_utf8_strlen(t.c_str(), -1) > 60) {
        gchar* cut = g_utf8_substring(t.c_str(), 0, 58);
        t = std::string(cut) + "\u2026";
        g_free(cut);
    }
    return t;
}

// s004: one place moves between pages -- the stack, the rail's selection and
// the window's tint class (.page-<id>) always agree.
void Shell::select_tab(const std::string& id) {  // helper
    if (!core::find_tab(id)) return;
    if (id == "library" && m_lib_tiles_stale) rebuild_library();   // s009: progress moved while reading
    m_stack.set_visible_child(id);
    for (const auto& t : core::tab_registry()) remove_css_class("page-" + std::string(t.id));
    add_css_class("page-" + id);
    m_syncing = true;
    for (auto* w = m_rail.get_first_child(); w; w = w->get_next_sibling())
        if (auto* row = dynamic_cast<Gtk::ListBoxRow*>(w); row && std::string(row->get_name()) == id)
            m_rail.select_row(*row);
    m_syncing = false;
    update_undo_ui();   // s006: the page decides which journal Ctrl+Z means
    update_reader_ui();   // s016: Reading style and Convert are off while a PDF shows
}

// ─────────────────────────────────────────────────────────────────────────────
// s006 -- the library
// ─────────────────────────────────────────────────────────────────────────────
std::string Shell::library_file() const {  // helper: the XDG path (UI-side resolution)
    return (std::filesystem::path(Glib::get_user_data_dir()) / "kaflip" / "library.json").string();
}

// One save + one repaint per idle, AFTER the writes (a folder is many puts).
void Shell::queue_library_repaint() {  // helper
    if (m_lib_repaint_queued) return;
    m_lib_repaint_queued = true;
    Glib::signal_idle().connect_once([this] {
        m_lib_repaint_queued = false;
        if (!m_library.save(m_library_file))
            if (auto lg = log::get(log::Area::Library)) lg->warn("could not save {}", m_library_file);
        rebuild_library();
    });
}

namespace {
// A cover is a fixed 150 x 225 DrawingArea that paints the cached PNG with
// Cairo (cover-fit, rounded corners). Not a Gtk::Picture: a Picture asks for
// its image's natural size and every tile filled its grid column, and a
// measure() override stopped it drawing at all (two failures, s006 -- so the
// route changed rather than a third variation). Thumbnails are 300 x 450, so
// at 2x the cover is drawn pixel for pixel.
Gtk::Widget* make_cover(const std::string& png) {
    auto area = Gtk::make_managed<Gtk::DrawingArea>();
    area->set_content_width(150);
    area->set_content_height(225);
    area->add_css_class("cover");
    Cairo::RefPtr<Cairo::ImageSurface> img;
    try { img = Cairo::ImageSurface::create_from_png(png); } catch (...) {}
    area->set_draw_func([img](const Cairo::RefPtr<Cairo::Context>& cr, int w, int h) {
        const double r = 8.0;
        cr->begin_new_sub_path();
        cr->arc(w - r, r, r, -M_PI / 2, 0);
        cr->arc(w - r, h - r, r, 0, M_PI / 2);
        cr->arc(r, h - r, r, M_PI / 2, M_PI);
        cr->arc(r, r, r, M_PI, 3 * M_PI / 2);
        cr->close_path();
        cr->clip();
        if (!img || img->get_width() <= 0 || img->get_height() <= 0) {
            cr->set_source_rgba(1, 1, 1, 0.08);
            cr->paint();
            return;
        }
        const double k = std::max(double(w) / img->get_width(), double(h) / img->get_height());
        cr->translate((w - img->get_width() * k) / 2, (h - img->get_height() * k) / 2);
        cr->scale(k, k);
        cr->set_source(img, 0, 0);
        cr->paint();
    });
    return area;
}

// A cover tile: the thumbnail, or a tinted card with the title on it.
Gtk::Widget* make_tile(const core::LibItem& b, std::optional<double> progress) {
    auto tile = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 6);
    tile->add_css_class("book-tile");
    tile->set_halign(Gtk::Align::CENTER);
    tile->set_valign(Gtk::Align::START);
    std::error_code ec;
    if (!b.cover.empty() && std::filesystem::exists(b.cover, ec)) {
        tile->append(*make_cover(b.cover));
    } else {
        auto blank = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 8);
        blank->set_size_request(150, 225);
        blank->add_css_class("cover");
        blank->add_css_class("cover-blank");
        std::size_t h = std::hash<std::string>{}(b.title);
        blank->add_css_class("tint-" + std::to_string(h % 5));
        auto t = Gtk::make_managed<Gtk::Label>(b.title);
        t->set_wrap(true);
        t->set_wrap_mode(Pango::WrapMode::WORD_CHAR);
        t->set_justify(Gtk::Justification::CENTER);
        t->set_max_width_chars(12);
        t->set_lines(5);
        t->set_ellipsize(Pango::EllipsizeMode::END);
        t->set_vexpand(true);
        t->set_valign(Gtk::Align::CENTER);
        t->add_css_class("cover-blank-title");
        blank->append(*t);
        tile->append(*blank);
    }
    auto title = Gtk::make_managed<Gtk::Label>(b.title);
    title->set_xalign(0.0f);
    title->set_ellipsize(Pango::EllipsizeMode::END);
    title->set_max_width_chars(16);
    title->set_size_request(150, -1);
    title->add_css_class("tile-title");
    // s009: how far you are -- a thin bar under the cover once you have begun.
    if (progress && *progress > 0.0) {
        auto bar = Gtk::make_managed<Gtk::ProgressBar>();
        bar->set_fraction(*progress);
        bar->add_css_class("tile-progress");
        bar->set_size_request(150, -1);
        bar->set_tooltip_text(*progress >= 1.0 ? "Finished" : core::percent_text(*progress) + " read");
        tile->append(*bar);
    }
    tile->append(*title);
    if (!b.author.empty()) {
        auto author = Gtk::make_managed<Gtk::Label>(b.author);
        author->set_xalign(0.0f);
        author->set_ellipsize(Pango::EllipsizeMode::END);
        author->set_max_width_chars(16);
        author->add_css_class("tile-author");
        tile->append(*author);
    }
    tile->set_tooltip_text(b.title + (b.author.empty() ? "" : "\n" + b.author) + "\n" + b.path);
    return tile;
}
}  // namespace

void Shell::rebuild_library() {  // helper: the grid from the store
    m_lib_tiles_stale = false;   // s009
    while (auto* c = m_lib_grid.get_child_at_index(0)) m_lib_grid.remove(*c);
    m_lib_paths.clear();
    m_lib_books.clear();   // s011
    const auto books = m_library.books(m_library.sort());   // s011
    {   // s011: the dropdown shows the store's order (loaded, or just chosen)
        const auto& orders = core::sort_orders();
        for (std::size_t i = 0; i < orders.size(); ++i)
            if (orders[i] == m_library.sort() && m_lib_sort.get_selected() != i) {
                m_lib_sort_painting = true;
                m_lib_sort.set_selected(static_cast<guint>(i));
                m_lib_sort_painting = false;
            }
    }
    for (const auto& b : books) {
        auto* tile = make_tile(b, m_library.progress(b.path));
        m_lib_grid.append(*tile);
        m_lib_paths.push_back(b.path);
        m_lib_books.push_back(b);   // s011
        // Right-click (or a long press on a touch screen) -> Read / Remove.
        if (auto* child = m_lib_grid.get_child_at_index(static_cast<int>(m_lib_paths.size() - 1))) {
            auto click = Gtk::GestureClick::create();
            click->set_button(GDK_BUTTON_SECONDARY);
            const std::string path = b.path;
            click->signal_pressed().connect([this, child, path](int, double x, double y) {
                on_library_menu(*child, path, x, y);
            });
            child->add_controller(click);
        }
    }
    refilter_library();   // s011: the count, the empty / no-match states
}

// s011 -- the search box -> the grid's filter, the count ("3 of 120 books"),
// and which of grid / "your library is empty" / "no books match" shows.
void Shell::refilter_library() {  // helper
    m_lib_grid.invalidate_filter();
    const auto n = m_lib_books.size();
    std::size_t shown = 0;
    for (const auto& b : m_lib_books) shown += core::library::matches(b, m_lib_query) ? 1 : 0;
    const std::string all = n == 1 ? "1 book" : std::to_string(n) + " books";
    m_lib_count.set_text(shown == n ? all : std::to_string(shown) + " of " + all);
    m_lib_scroll.set_visible(shown > 0);
    m_lib_empty.set_visible(n == 0);
    m_lib_search.set_sensitive(n > 0 || !m_lib_query.empty());
    m_lib_nomatch.set_text("No books match \u201c" + m_lib_query + "\u201d  (Esc clears)");
    m_lib_nomatch.set_visible(n > 0 && shown == 0);
    if (auto lg = log::get(log::Area::Shell); lg && !m_lib_query.empty())
        lg->info("library search \"{}\": {} of {}", m_lib_query, shown, n);
}

// ─────────────────────────────────────────────────────────────────────────────
// s005 -- focus mode: fullscreen, the rail, header and nav bar away, the page
// alone on near-black (.focus in kaflip.css). The HUD fades in on mouse
// movement or a centre tap and away after a pause. A view state, not an undo
// step.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::set_focus_mode(bool on) {  // helper
    if (on == m_focus) return;
    if (on && !m_reader.has_book()) return;
    m_focus = on;
    if (auto lg = log::get(log::Area::Shell)) lg->info("focus mode {}", on ? "on" : "off");
    if (on) {
        select_tab("reader");
        add_css_class("focus");
        m_rail_scroll.set_visible(false);
        if (m_header) m_header->set_visible(false);
        m_reader_nav.set_visible(false);
        apply_style();   // s007: focus mode reads in its own style (Night by default)
        fullscreen();
        poke_hud();   // show where the controls are, then fade
    } else {
        m_hud_timer.disconnect();
        show_hud(false);
        remove_css_class("focus");
        m_rail_scroll.set_visible(true);
        if (m_header) m_header->set_visible(true);
        m_reader_nav.set_visible(m_reader.has_book());
        apply_style();
        unfullscreen();
    }
    m_focus_button.set_icon_name(on ? "view-restore-symbolic" : "view-fullscreen-symbolic");
}

void Shell::show_hud(bool on) {  // helper
    m_hud_revealer.set_reveal_child(on);
    m_hud_revealer.set_can_target(on);   // s014 fix: hidden, it lets clicks through
}

void Shell::poke_hud() {  // helper: show, then hide after a pause
    show_hud(true);
    m_hud_timer.disconnect();
    if (m_toc_open) return;   // s008: the Contents list hangs off the HUD
    m_hud_timer = Glib::signal_timeout().connect([this] {
        show_hud(false);
        return false;
    }, 2200);
}

// ─────────────────────────────────────────────────────────────────────────────
// s007 -- reading style
// ─────────────────────────────────────────────────────────────────────────────
void Shell::apply_style() {  // helper: the book sheet from the active style
    // s008a: focus mode = the Reading style with focus mode's colours.
    // s010: the open book's own style when it keeps one, else yours.
    const core::ReadingStyle& r = m_styles.at(reading_id());
    const core::ReadingStyle s = m_focus ? core::focus_effective(r, m_styles.at(core::Styles::kFocus)) : r;
    m_reader.set_book_css(core::book_css(s), s.page);
    // The size sliders show the Reading size (the one both modes use) -- or,
    // on a PDF, its zoom: 100 is the whole page (s016).
    m_size_painting = true;
    const bool pdf = m_reader.is_pdf();
    for (auto* sc : {&m_size_scale, &m_hud_size}) {
        sc->set_range(pdf ? 100 : 60, pdf ? 400 : 220);
        sc->set_value(pdf ? m_reader.pdf().zoom() * 100 : r.size_pct);
        sc->set_tooltip_text(std::string(pdf ? "Zoom" : "Text size") + " (Ctrl+plus / Ctrl+minus / Ctrl+0)");
    }
    m_size_painting = false;
}

std::string Shell::style_file() const {  // helper: XDG config (a setting, not data)
    return (std::filesystem::path(Glib::get_user_config_dir()) / "kaflip" / "style.json").string();
}

void Shell::nudge_size(int dir) {  // helper
    if (dir == 0) return set_text_size(100, false);
    if (m_reader.is_pdf()) return set_text_size(int(std::lround(m_reader.pdf().zoom() * 100)) + 25 * dir, false);
    set_text_size(std::clamp(m_styles.at(reading_id()).size_pct + 10 * dir, 60, 220), false);
}

std::vector<int> Shell::saved_shifts(const std::string& path) const {  // helper
    const auto item = m_library.get(core::Library::book_id(path));
    return item ? item->shifts : std::vector<int>{};
}

// The bookmarks on the page on screen; on a PDF, on either facing page.
std::vector<int> Shell::marks_here(const core::LibItem& item) const {  // helper
    if (m_reader.is_pdf()) {
        std::vector<int> ids;
        for (int p = m_reader.pdf().first(); p >= 0 && p <= m_reader.pdf().last(); ++p)
            for (int id : core::library::marks_between(item, core::page_path(p), 0, -1)) ids.push_back(id);
        return ids;
    }
    const auto at = m_reader.place();
    if (!at) return {};
    const bool last = m_reader.page() + 1 >= m_reader.page_count();
    return core::library::marks_between(item, at->href, m_reader.page_start(), last ? -1 : m_reader.page_end());
}

// s008a -- text size from the bar, the HUD or Ctrl +/-/0: the Reading
// style's size, one undo step per drag (merged), in the style journal.
void Shell::set_text_size(int pct, bool merge) {  // helper
    if (m_reader.is_pdf()) {   // s016: a zoom is a view, not a choice to undo
        m_reader.pdf().set_zoom(pct / 100.0);
        apply_style();
        return;
    }
    const core::Styles::Id id = reading_id();   // s010: the book's own, or yours
    core::ReadingStyle n = m_styles.at(id);
    n.size_pct = pct;
    core::styles::set(m_style_journal, m_styles, id, n, "Text size",
                      merge ? "size" : "");
}

}  // namespace kaflip
