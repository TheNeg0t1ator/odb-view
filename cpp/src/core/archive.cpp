#include "archive.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>

#include "util.hpp"

namespace fs = std::filesystem;

namespace odb {

// ------------------------------------------------------------------- LZW (.Z)
// Mirrors ncompress' decompress(): codes are read in groups of n_bits bytes and
// the rest of a group is discarded when the code width changes or on CLEAR.
std::string lzwDecompress(const std::string &data) {
    const auto *d = reinterpret_cast<const unsigned char *>(data.data());
    size_t end = data.size();
    if (end < 3 || d[0] != 0x1f || d[1] != 0x9d) throw SourceError("not Unix-compress (.Z) data");
    int maxbits = d[2] & 0x1f;
    bool block = d[2] & 0x80;
    if (maxbits < 9 || maxbits > 16) throw SourceError("unsupported .Z code width");
    const int maxmaxcode = 1 << maxbits;
    int nbits = 9, maxcode = (1 << nbits) - 1;
    int freeEnt = block ? 257 : 256;
    bool clear = false;
    std::vector<int32_t> prefix(maxmaxcode + 1, -1);
    std::vector<uint8_t> suffix(maxmaxcode + 1, 0);
    for (int i = 0; i < 256; ++i) suffix[i] = uint8_t(i);
    std::string out;
    out.reserve(end * 3);
    std::vector<uint8_t> stack;
    size_t pos = 3;
    int offset = 0, size = 0;
    unsigned char chunk[24];
    int oldcode = -1;
    uint8_t finchar = 0;
    bool first = true;
    while (true) {
        if (clear || offset >= size || freeEnt > maxcode) {
            if (freeEnt > maxcode) {
                ++nbits;
                maxcode = nbits == maxbits ? maxmaxcode : (1 << nbits) - 1;
            }
            if (clear) {
                nbits = 9;
                maxcode = (1 << nbits) - 1;
                clear = false;
            }
            if (pos >= end) break;
            size_t take = std::min<size_t>(nbits, end - pos);
            std::memset(chunk, 0, sizeof chunk);
            std::memcpy(chunk, d + pos, take);
            pos += take;
            offset = 0;
            size = int(take) * 8 - (nbits - 1);
            if (size <= 0) break;
        }
        // read nbits starting at bit `offset` of the chunk (LSB first)
        int byte = offset >> 3, bit = offset & 7;
        uint32_t v = uint32_t(chunk[byte]) | (uint32_t(chunk[byte + 1]) << 8) | (uint32_t(chunk[byte + 2]) << 16);
        int code = int((v >> bit) & ((1u << nbits) - 1));
        offset += nbits;

        if (first) {
            if (code > 255) throw SourceError("corrupt .Z data");
            out.push_back(char(code));
            oldcode = code;
            finchar = uint8_t(code);
            first = false;
            continue;
        }
        if (code == 256 && block) {
            clear = true;
            freeEnt = 256;
            continue;
        }
        int incode = code;
        stack.clear();
        if (code >= freeEnt) {
            if (code > freeEnt) throw SourceError("corrupt .Z data");
            stack.push_back(finchar);
            code = oldcode;
        }
        while (code >= 256) {
            stack.push_back(suffix[code]);
            code = prefix[code];
            if (code < 0) throw SourceError("corrupt .Z data");
        }
        finchar = suffix[code];
        stack.push_back(finchar);
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) out.push_back(char(*it));
        if (freeEnt < maxmaxcode) {
            prefix[freeEnt] = oldcode;
            suffix[freeEnt] = finchar;
            ++freeEnt;
        }
        oldcode = incode;
    }
    return out;
}

std::string lzwCompress(const std::string &data, int maxbits) {
    std::string out = {char(0x1f), char(0x9d), char(maxbits | 0x80)};
    if (data.empty()) return out;
    const int maxmaxcode = 1 << maxbits;
    int nbits = 9, maxcode = 511, freeEnt = 257;
    unsigned char buf[24] = {};  // one group: nbits bytes = 8 codes
    int offset = 0;
    std::unordered_map<uint32_t, int> codes;
    auto flush = [&](int nbytes) {
        out.append(reinterpret_cast<const char *>(buf), nbytes);
        std::memset(buf, 0, sizeof buf);
        offset = 0;
    };
    auto output = [&](int code) {
        for (int b = 0; b < nbits; ++b)
            if (code & (1 << b)) buf[(offset + b) >> 3] |= uint8_t(1u << ((offset + b) & 7));
        offset += nbits;
        if (offset == nbits * 8) flush(nbits);
        if (freeEnt > maxcode) {
            if (offset > 0) flush(nbits);
            ++nbits;
            maxcode = nbits == maxbits ? maxmaxcode : (1 << nbits) - 1;
        }
    };
    int ent = uint8_t(data[0]);
    for (size_t i = 1; i < data.size(); ++i) {
        int c = uint8_t(data[i]);
        uint32_t key = (uint32_t(ent) << 8) | uint32_t(c);
        auto it = codes.find(key);
        if (it != codes.end()) {
            ent = it->second;
            continue;
        }
        output(ent);
        ent = c;
        if (freeEnt < maxmaxcode) codes[key] = freeEnt++;
    }
    output(ent);
    if (offset > 0) flush((offset + 7) / 8);
    return out;
}

// --------------------------------------------------------------------- zlib
static std::string inflateWith(const char *data, size_t n, int windowBits, size_t hint) {
    z_stream zs{};
    if (inflateInit2(&zs, windowBits) != Z_OK) throw SourceError("zlib init failed");
    std::string out;
    out.resize(std::max<size_t>(hint, n * 4 + 1024));
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data));
    zs.avail_in = uInt(n);
    size_t total = 0;
    int ret = Z_OK;
    while (ret == Z_OK) {
        if (total == out.size()) out.resize(out.size() * 2);
        size_t room = std::min<size_t>(out.size() - total, 1u << 30);
        zs.next_out = reinterpret_cast<Bytef *>(&out[total]);
        zs.avail_out = uInt(room);
        ret = inflate(&zs, Z_NO_FLUSH);
        total += room - zs.avail_out;
        if (ret == Z_BUF_ERROR && zs.avail_out == 0) ret = Z_OK;  // needs more room
        // concatenated gzip members (total_out restarts, so it is tracked separately)
        if (ret == Z_STREAM_END && windowBits >= 32 && zs.avail_in > 2 && zs.next_in[0] == 0x1f && zs.next_in[1] == 0x8b)
            ret = inflateReset(&zs);
    }
    inflateEnd(&zs);
    if (ret != Z_STREAM_END) throw SourceError("corrupt compressed data");
    out.resize(total);
    return out;
}

std::string gunzip(const std::string &data) { return inflateWith(data.data(), data.size(), 15 + 32, 0); }

std::string inflateRaw(const char *data, size_t n, size_t expected) { return inflateWith(data, n, -15, expected); }

// ---------------------------------------------------------------- archives
static std::string norm(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    while (name.rfind("./", 0) == 0) name.erase(0, 2);
    while (!name.empty() && name.front() == '/') name.erase(0, 1);
    return name;
}

static std::string readFile(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw SourceError("cannot read file");
    return std::string(std::istreambuf_iterator<char>(f), {});
}

static uint32_t le32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
static uint16_t le16(const unsigned char *p) { return uint16_t(p[0] | (p[1] << 8)); }

static std::map<std::string, std::string> readZip(const std::string &z) {
    const auto *b = reinterpret_cast<const unsigned char *>(z.data());
    size_t n = z.size();
    if (n < 22) throw SourceError("bad zip");
    size_t eocd = std::string::npos;
    for (size_t i = n - 22 + 1; i-- > (n > 65557 ? n - 65557 : 0);)
        if (le32(b + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    if (eocd == std::string::npos) throw SourceError("bad zip (no directory)");
    uint16_t count = le16(b + eocd + 10);
    uint32_t cdOff = le32(b + eocd + 16);
    std::map<std::string, std::string> out;
    size_t p = cdOff;
    for (int i = 0; i < count; ++i) {
        if (p + 46 > n || le32(b + p) != 0x02014b50) throw SourceError("bad zip directory");
        uint16_t method = le16(b + p + 10);
        uint32_t csize = le32(b + p + 20), usize = le32(b + p + 24);
        uint16_t fnl = le16(b + p + 28), exl = le16(b + p + 30), cml = le16(b + p + 32);
        uint32_t lho = le32(b + p + 42);
        std::string name(reinterpret_cast<const char *>(b + p + 46), fnl);
        p += 46 + fnl + exl + cml;
        if (name.empty() || name.back() == '/') continue;
        if (lho + 30 > n) throw SourceError("bad zip entry");
        size_t data = lho + 30 + le16(b + lho + 26) + le16(b + lho + 28);
        if (data + csize > n) throw SourceError("bad zip entry");
        if (method == 0)
            out[norm(name)] = z.substr(data, csize);
        else if (method == 8)
            out[norm(name)] = inflateRaw(z.data() + data, csize, usize);
        else
            throw SourceError("unsupported zip compression");
    }
    return out;
}

static std::map<std::string, std::string> readTar(const std::string &t) {
    std::map<std::string, std::string> out;
    size_t p = 0, n = t.size();
    std::string longName;
    while (p + 512 <= n) {
        const char *h = t.data() + p;
        if (h[0] == 0) break;
        auto field = [&](int off, int len) {
            std::string s(h + off, len);
            return s.substr(0, s.find('\0'));
        };
        std::string name = field(0, 100), prefix = field(345, 155);
        std::string sz = field(124, 12);
        uint64_t size = 0;
        if (uint8_t(h[124]) & 0x80) {  // base-256
            for (int i = 1; i < 12; ++i) size = (size << 8) | uint8_t(h[124 + i]);
        } else {
            for (char c : sz)
                if (c >= '0' && c <= '7') size = size * 8 + (c - '0');
        }
        char type = h[156];
        size_t dataPos = p + 512;
        if (dataPos + size > n) throw SourceError("truncated tar archive");
        if (type == 'L') {
            longName = t.substr(dataPos, size);
            longName = longName.substr(0, longName.find('\0'));
        } else if (type == '0' || type == '\0' || type == '7') {
            std::string full = !longName.empty() ? longName : (prefix.empty() ? name : prefix + "/" + name);
            out[norm(full)] = t.substr(dataPos, size);
            longName.clear();
        } else if (type != 'x' && type != 'g') {
            longName.clear();
        }
        p = dataPos + ((size + 511) / 512) * 512;
    }
    return out;
}

std::string JobFS::findRoot(const std::vector<std::string> &keys) {
    std::string best;
    bool found = false;
    for (const auto &k : keys)
        for (const char *suffix : {"matrix/matrix", "matrix/matrix.z", "matrix/matrix.gz"}) {
            std::string s(suffix);
            if (k == s || (k.size() > s.size() && k.compare(k.size() - s.size() - 1, s.size() + 1, "/" + s) == 0)) {
                std::string root = k.substr(0, k.size() - s.size());
                if (!found || root.size() < best.size()) best = root;
                found = true;
            }
        }
    if (!found) throw SourceError("no matrix/matrix found - not an ODB++ job");
    return best;
}

void JobFS::setEntries(std::map<std::string, std::variant<std::string, fs::path>> all) {
    std::vector<std::string> keys;
    for (auto &kv : all) keys.push_back(kv.first);
    std::string root = findRoot(keys);
    for (auto &kv : all)
        if (kv.first.rfind(root, 0) == 0) entries_[kv.first.substr(root.size())] = std::move(kv.second);
    if (!root.empty()) {
        std::string r = root.substr(0, root.size() - 1);
        name = r.substr(r.rfind('/') == std::string::npos ? 0 : r.rfind('/') + 1);
    }
}

JobFS JobFS::open(const fs::path &p) {
    JobFS j;
    std::error_code ec;
    if (fs::is_directory(p, ec)) {
        j.kind = "folder";
        j.name = p.filename().string();
        std::map<std::string, std::variant<std::string, fs::path>> all;
        for (auto &e : fs::recursive_directory_iterator(p, ec)) {
            if (!e.is_regular_file()) continue;
            j.sourceSize += e.file_size();
            all[lower(norm(fs::relative(e.path(), p).generic_string()))] = e.path();
        }
        j.setEntries(std::move(all));
        return j;
    }
    if (!fs::is_regular_file(p, ec)) throw SourceError("path does not exist");
    std::string raw = readFile(p);
    j.sourceSize = raw.size();
    j.name = p.stem().string();
    std::map<std::string, std::string> members;
    if (raw.size() >= 4 && raw.compare(0, 4, "PK\x03\x04", 4) == 0) {
        j.kind = "zip archive";
        members = readZip(raw);
    } else if (raw.size() >= 2 && uint8_t(raw[0]) == 0x1f && uint8_t(raw[1]) == 0x8b) {
        j.kind = "tgz archive";
        members = readTar(gunzip(raw));
    } else if (raw.size() > 262 && raw.compare(257, 5, "ustar") == 0) {
        j.kind = "tar archive";
        members = readTar(raw);
    } else {
        throw SourceError("not a tar/tgz/zip archive or ODB++ folder");
    }
    std::map<std::string, std::variant<std::string, fs::path>> all;
    for (auto &kv : members) all[lower(kv.first)] = std::move(kv.second);
    j.setEntries(std::move(all));
    return j;
}

std::optional<std::string> JobFS::resolve(const std::string &rel) const {
    std::string key = lower(norm(rel));
    for (const std::string &k : {key, key + ".z", key + ".gz"})
        if (entries_.count(k)) return k;
    return std::nullopt;
}

std::optional<std::string> JobFS::read(const std::string &rel) const {
    auto key = resolve(rel);
    if (!key) return std::nullopt;
    const auto &v = entries_.at(*key);
    std::string data = std::holds_alternative<std::string>(v) ? std::get<std::string>(v)
                                                              : readFile(std::get<fs::path>(v));
    if (data.size() >= 2 && uint8_t(data[0]) == 0x1f && uint8_t(data[1]) == 0x9d) return lzwDecompress(data);
    if (data.size() >= 2 && uint8_t(data[0]) == 0x1f && uint8_t(data[1]) == 0x8b) return gunzip(data);
    return data;
}

bool JobFS::isCompressed(const std::string &rel) const {
    auto key = resolve(rel);
    return key && (key->size() > 2 && (key->compare(key->size() - 2, 2, ".z") == 0 ||
                                       (key->size() > 3 && key->compare(key->size() - 3, 3, ".gz") == 0)));
}

std::vector<std::string> JobFS::subdirs(const std::string &rel) const {
    std::string prefix = lower(norm(rel));
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    prefix += "/";
    std::vector<std::string> out;
    for (auto &kv : entries_) {
        if (kv.first.rfind(prefix, 0) != 0) continue;
        std::string rest = kv.first.substr(prefix.size());
        auto slash = rest.find('/');
        if (slash != std::string::npos) {
            std::string d = rest.substr(0, slash);
            if (std::find(out.begin(), out.end(), d) == out.end()) out.push_back(d);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace odb
