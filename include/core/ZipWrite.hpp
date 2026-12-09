#pragma once
// core::ZipWriter -- a small zip WRITER (s014). GTK-free; zlib only. The pair
// of core::Zip (which only reads), for the converters' output: ODT and DOCX are
// zips of XML.
//
//   * methods 0 (stored) and 8 (deflate), chosen per entry. ODF wants its
//     `mimetype` first and stored -- the caller adds it first with
//     deflate = false; the writer keeps entries in the order added.
//   * CRC-32 and sizes go in the local header (no data descriptors), so any
//     reader -- ours, LibreOffice's, Word's -- takes it without a second pass.
//   * no zip64 (entries and the archive stay under 4 GiB -- a book), no
//     encryption. A duplicate name is refused, not written twice.
//   * one fixed timestamp for every entry (set_time), so the same book
//     converts to the same bytes -- the selftest can compare.
#include <cstdint>
#include <set>
#include <string>

namespace kaflip::core {

class ZipWriter {
public:
    // DOS date/time for every entry; default 1980-01-01 00:00 (the zip epoch).
    void set_time(int year, int month, int day, int hour = 0, int minute = 0, int second = 0);

    // Add one entry. False + error() for a duplicate or empty name.
    bool add(const std::string& name, const std::string& data, bool deflate = true);

    std::size_t count() const { return m_count; }
    const std::string& error() const { return m_error; }

    // The whole archive (central directory + end record appended). The writer
    // can be finished once; later adds are refused.
    std::string finish();

    // finish() and write to `path` through `path`.tmp + rename (never half a
    // file on disk). False + error().
    bool write_file(const std::string& path);

private:
    std::string           m_body, m_cd, m_error;
    std::set<std::string> m_names;
    std::size_t           m_count = 0;
    std::uint16_t         m_dos_time = 0, m_dos_date = (0 << 9) | (1 << 5) | 1;
    bool                  m_done = false;
};

}  // namespace kaflip::core
