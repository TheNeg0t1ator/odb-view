// Read an ODB++ job from a folder, .tgz/.tar/.tar.gz or .zip archive.
// Lookups are case-insensitive and relative to the job root (the folder that
// contains matrix/matrix). "foo" resolves to "foo.Z" / "foo.gz" when only the
// compressed variant exists.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace odb {

struct SourceError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string lzwDecompress(const std::string &data);       // Unix compress (.Z)
std::string lzwCompress(const std::string &data, int maxbits = 16);  // for tests
std::string gunzip(const std::string &data);              // gzip stream
std::string inflateRaw(const char *data, size_t n, size_t expected);  // raw deflate

class JobFS {
public:
    static JobFS open(const std::filesystem::path &p);

    std::optional<std::string> resolve(const std::string &rel) const;
    bool exists(const std::string &rel) const { return resolve(rel).has_value(); }
    std::optional<std::string> read(const std::string &rel) const;  // decompressed
    bool isCompressed(const std::string &rel) const;
    std::vector<std::string> subdirs(const std::string &rel) const;

    std::string kind, name;
    uint64_t sourceSize = 0;

private:
    std::map<std::string, std::variant<std::string, std::filesystem::path>> entries_;
    static std::string findRoot(const std::vector<std::string> &keys);
    void setEntries(std::map<std::string, std::variant<std::string, std::filesystem::path>> all);
};

}  // namespace odb
