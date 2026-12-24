# Ka-flip

An EPUB and PDF reader for GNOME, written in C++23 with gtkmm 4. It has the same
colourful, big-icon look as its sibling utility apps.

Planned:

- A library shelf with a cover grid.
- **Immersion mode**: full-screen, the chrome fades away, and you turn pages
  with a key or a click.
- **Your reading style**: heading and body fonts, size, line height, margins,
  and background and text colours. You can keep named presets (Day, Sepia,
  Night, Paper) and override the style for a single book.
- A **blurb** for each book, looked up online (Open Library, then Google
  Books) and cached.
- A table of contents, bookmarks, highlights and notes, and reading progress.

Status: early. The app is currently the bare Cairn starter, renamed.

## Build, install, uninstall

```
./build.sh                 # build/kaflip and build/kaflip_selftest
./build/kaflip_selftest    # headless core tests
./install.sh               # to ~/.local   (--system for /usr/local, --prefix DIR)
./uninstall.sh             # removes exactly what install.sh put down (--purge for settings)
```

Dependencies on Fedora: `gtkmm4.0-devel spdlog-devel webkitgtk6.0-devel zlib-ng-compat-devel poppler-glib-devel cmake gcc-c++ ninja-build`

Dependencies on Ubuntu: `libgtkmm-4.0-dev libspdlog-dev libwebkitgtk-6.0-dev zlib1g-dev libpoppler-glib-dev cmake g++ ninja-build`

## PDFs

A PDF is shown **as it was designed**: no restyling, two facing pages, the
whole page in view (Ctrl+plus zooms). Odd page numbers go on the right. When a
PDF has lost a blank page, Ka-flip notices from the printed page numbers (or
the PDF's labels, or its margins) and supplies the blank on screen; the file
is never changed. When it guesses wrong, right-click the odd page out and
**Shift this page to the other side** (S for the left page, Shift+S for the
right): the rest of the book follows, and Ka-flip remembers.

## Converting books

Ka-flip converts EPUBs to **ODT**, **RTF** and **DOCX** -- a plain manuscript
in named styles (Text Body, Heading 1-6, Scene Break...), a page break per
chapter, the cover and pictures, a Contents index, and every scene break as
`* * *`. In the app: **Convert...** in the menu or **Ctrl+E** (the open book,
or the whole library), or right-click a cover. From a shell (no GUI needed):

```bash
kaflip-convert -t odt,docx -o ~/Converted ~/Books   # folders recurse; up-to-date books are skipped
kaflip-convert -a book.epub                         # American punctuation
kaflip-convert --help
```

## License

MIT.
