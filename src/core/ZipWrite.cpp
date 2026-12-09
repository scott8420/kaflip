#include "core/ZipWrite.hpp"

#include <zlib.h>

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace kaflip::core {

namespace {
void put16(std::string& o, unsigned v) {
    o += char(v & 0xff);
    o += char((v >> 8) & 0xff);
}
void put32(std::string& o, std::uint32_t v) {
    put16(o, v & 0xffff);
    put16(o, (v >> 16) & 0xffff);
}
bool deflate_raw(const std::string& in, std::string& out) {
    z_stream zs{};
    if (deflateInit2(&zs, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return false;
    out.assign(deflateBound(&zs, static_cast<uLong>(in.size())), '\0');
    zs.next_in   = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    zs.avail_in  = static_cast<uInt>(in.size());
    zs.next_out  = reinterpret_cast<Bytef*>(out.data());
    zs.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return rc == Z_STREAM_END;
}
}  // namespace

void ZipWriter::set_time(int year, int month, int day, int hour, int minute, int second) {
    if (year < 1980) year = 1980;
    m_dos_date = static_cast<std::uint16_t>(((year - 1980) << 9) | (month << 5) | day);
    m_dos_time = static_cast<std::uint16_t>((hour << 11) | (minute << 5) | (second / 2));
}

bool ZipWriter::add(const std::string& name, const std::string& data, bool deflate) {
    if (m_done) { m_error = "zip already finished"; return false; }
    if (name.empty()) { m_error = "empty entry name"; return false; }
    if (!m_names.insert(name).second) { m_error = "duplicate entry '" + name + "'"; return false; }
    if (data.size() > 0xFFFFFFF0u || m_body.size() > 0xFFFFFFF0u) {
        m_error = "entry too large (no zip64)";
        return false;
    }
    const std::uint32_t crc = static_cast<std::uint32_t>(
        crc32(0L, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
    std::string packed;
    unsigned method = 0;
    if (deflate && !data.empty()) {
        if (!deflate_raw(data, packed)) { m_error = "deflate failed on '" + name + "'"; return false; }
        if (packed.size() < data.size()) method = 8;   // keep it only when it pays
    }
    const std::string& payload = method == 8 ? packed : data;
    const std::uint32_t off = static_cast<std::uint32_t>(m_body.size());

    // Local file header. Bit 11 = names are UTF-8.
    put32(m_body, 0x04034b50);
    put16(m_body, 20);  put16(m_body, 0x0800); put16(m_body, method);
    put16(m_body, m_dos_time); put16(m_body, m_dos_date);
    put32(m_body, crc);
    put32(m_body, static_cast<std::uint32_t>(payload.size()));
    put32(m_body, static_cast<std::uint32_t>(data.size()));
    put16(m_body, static_cast<unsigned>(name.size())); put16(m_body, 0);
    m_body += name;
    m_body += payload;

    // Central directory entry.
    put32(m_cd, 0x02014b50);
    put16(m_cd, 20); put16(m_cd, 20); put16(m_cd, 0x0800); put16(m_cd, method);
    put16(m_cd, m_dos_time); put16(m_cd, m_dos_date);
    put32(m_cd, crc);
    put32(m_cd, static_cast<std::uint32_t>(payload.size()));
    put32(m_cd, static_cast<std::uint32_t>(data.size()));
    put16(m_cd, static_cast<unsigned>(name.size()));
    put16(m_cd, 0); put16(m_cd, 0); put16(m_cd, 0); put16(m_cd, 0);
    put32(m_cd, 0); put32(m_cd, off);
    m_cd += name;
    ++m_count;
    return true;
}

std::string ZipWriter::finish() {
    std::string out;
    if (m_done) return out;
    m_done = true;
    out.reserve(m_body.size() + m_cd.size() + 22);
    out = std::move(m_body);
    const std::uint32_t cd_off = static_cast<std::uint32_t>(out.size());
    out += m_cd;
    put32(out, 0x06054b50);
    put16(out, 0); put16(out, 0);
    put16(out, static_cast<unsigned>(m_count)); put16(out, static_cast<unsigned>(m_count));
    put32(out, static_cast<std::uint32_t>(m_cd.size()));
    put32(out, cd_off);
    put16(out, 0);
    m_body.clear();
    m_cd.clear();
    return out;
}

bool ZipWriter::write_file(const std::string& path) {
    const std::string bytes = finish();
    if (bytes.empty()) { m_error = "zip already finished"; return false; }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) { m_error = "cannot write '" + tmp + "'"; return false; }
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) { m_error = "write failed on '" + tmp + "'"; std::remove(tmp.c_str()); return false; }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) { m_error = "cannot rename to '" + path + "': " + ec.message(); std::remove(tmp.c_str()); return false; }
    return true;
}

}  // namespace kaflip::core
