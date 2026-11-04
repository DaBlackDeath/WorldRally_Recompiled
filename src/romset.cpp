#include "romset.h"

#include <cstdio>
#include <cstring>
#include <memory>

#include "miniz.h"

namespace {

struct RomEntry {
    const char* name;
    uint32_t crc;
    size_t size;
};

const char* const kSetName = "wrally";
const char* const kSetDescription = "World Rally (version 1.0, checksum DE0D)";

const RomEntry kMainEven{"invers_taula_c23_coche_8-11-93_e.bin", 0x593189bf, 0x80000};  // even (high) bytes
const RomEntry kMainOdd{"invers_taula_c22_coche_8-11-93_o.bin", 0xaf91579b, 0x80000};   // odd (low) bytes
const RomEntry kMcu{"wrdallas.bin", 0x547d1768, 0x8000};
const RomEntry kGfx[4] = {
    {"worldr21.i13", 0xb7fddb12, 0x80000},   // 0x000000 even
    {"worldr20.i11", 0x58b2809a, 0x80000},   // 0x000000 odd
    {"worldr19.i09", 0x018b35bb, 0x80000},   // 0x100000 even
    {"worldr18.i07", 0xb37c807e, 0x80000},   // 0x100000 odd
};
const RomEntry kOki0{"worldr14.c01", 0xe931c2ee, 0x80000};
const RomEntry kOki1{"worldr15.c03", 0x11f0fe2c, 0x80000};

// One searchable location: a zip file or a directory.
struct Source {
    std::string path;
    bool is_zip = false;
    mz_zip_archive zip{};
    bool zip_open = false;

    ~Source() {
        if (zip_open) mz_zip_reader_end(&zip);
    }
};

bool read_file(const std::string& fn, std::vector<uint8_t>& data) {
    FILE* f = std::fopen(fn.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 0) {
        std::fclose(f);
        return false;
    }
    data.resize((size_t)n);
    size_t got = n ? std::fread(data.data(), 1, (size_t)n, f) : 0;
    std::fclose(f);
    return got == (size_t)n;
}

bool find_in_source(Source& src, const std::string& set, const std::string& name,
                    std::vector<uint8_t>& data) {
    const std::string candidates[2] = {name, set + "/" + name};
    for (const std::string& c : candidates) {
        if (src.is_zip) {
            int idx = mz_zip_reader_locate_file(&src.zip, c.c_str(), nullptr, 0);
            if (idx < 0) continue;
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&src.zip, (mz_uint)idx, &st)) continue;
            data.resize((size_t)st.m_uncomp_size);
            if (!mz_zip_reader_extract_to_mem(&src.zip, (mz_uint)idx, data.data(), data.size(), 0))
                continue;
            return true;
        } else {
            if (read_file(src.path + "/" + c, data)) return true;
        }
    }
    return false;
}

bool fetch(std::vector<std::unique_ptr<Source>>& sources, const std::string& set,
           const RomEntry& e, std::vector<uint8_t>& data, std::string& error,
           std::string& warnings) {
    for (auto& s : sources) {
        if (find_in_source(*s, set, e.name, data)) {
            uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, data.data(), data.size());
            char buf[256];
            if (data.size() != e.size) {
                std::snprintf(buf, sizeof buf, "warning: %s has size 0x%zx, expected 0x%zx\n",
                              e.name, data.size(), e.size);
                warnings += buf;
            } else if (crc != e.crc) {
                std::snprintf(buf, sizeof buf, "warning: %s has CRC %08x, expected %08x\n", e.name,
                              crc, e.crc);
                warnings += buf;
            }
            if (data.size() < e.size) data.resize(e.size, 0);
            if (data.size() > e.size) data.resize(e.size);
            return true;
        }
    }
    error = std::string("ROM file not found: ") + e.name;
    return false;
}

void interleave(std::vector<uint8_t>& dst, size_t base, size_t lane, const std::vector<uint8_t>& src) {
    for (size_t i = 0; i < src.size(); i++) dst[base + 2 * i + lane] = src[i];
}

}  // namespace

bool load_romset(const std::vector<std::string>& paths, RomSet& out, std::string& error, std::string& warnings) {
    const std::string set = kSetName;
    std::vector<std::unique_ptr<Source>> sources;
    for (const std::string& p : paths) {
        auto s = std::make_unique<Source>();
        s->path = p;
        size_t n = p.size();
        s->is_zip = n > 4 && (p.compare(n - 4, 4, ".zip") == 0 || p.compare(n - 4, 4, ".ZIP") == 0);
        if (s->is_zip) {
            std::memset(&s->zip, 0, sizeof s->zip);
            if (!mz_zip_reader_init_file(&s->zip, p.c_str(), 0)) {
                error = "cannot open zip file: " + p;
                return false;
            }
            s->zip_open = true;
        }
        sources.push_back(std::move(s));
    }

    out = RomSet{};
    out.set_name = kSetName;
    out.description = kSetDescription;
    out.maincpu.assign(0x100000, 0);
    out.gfx.assign(0x200000, 0);
    out.oki.assign(0x100000, 0);

    std::vector<uint8_t> d;
    // 68000 program: ROM_LOAD16_BYTE, "even" file at offset 0 (high byte), "odd" file at offset 1
    if (!fetch(sources, set, kMainEven, d, error, warnings)) return false;
    interleave(out.maincpu, 0, 0, d);
    if (!fetch(sources, set, kMainOdd, d, error, warnings)) return false;
    interleave(out.maincpu, 0, 1, d);

    if (!fetch(sources, set, kMcu, out.mcu, error, warnings)) return false;

    // graphics: ROM_LOAD16_BYTE pairs at 0x000000 and 0x100000
    for (int i = 0; i < 4; i++) {
        if (!fetch(sources, set, kGfx[i], d, error, warnings)) return false;
        interleave(out.gfx, (size_t)(i / 2) * 0x100000, (size_t)(i & 1), d);
    }

    if (!fetch(sources, set, kOki0, d, error, warnings)) return false;
    std::memcpy(&out.oki[0x00000], d.data(), 0x80000);
    if (!fetch(sources, set, kOki1, d, error, warnings)) return false;
    std::memcpy(&out.oki[0x80000], d.data(), 0x80000);
    return true;
}
