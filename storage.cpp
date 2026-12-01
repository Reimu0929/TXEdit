#include "storage.hpp"
#include "document.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
[[noreturn]] void io_error(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

struct Descriptor {
    int fd;
    ~Descriptor() { if (fd >= 0) close(fd); }
};

std::string read_file(const fs::path& path, size_t limit) {
    Descriptor file{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW)};
    if (file.fd < 0) io_error("open");
    struct stat info{};
    if (fstat(file.fd, &info) < 0) io_error("stat");
    if (!S_ISREG(info.st_mode)) throw std::runtime_error("Expected a regular file");
    if (info.st_size < 0 || static_cast<uintmax_t>(info.st_size) > limit)
        throw std::runtime_error("File exceeds size limit");
    std::string output;
    char buffer[16384];
    for (;;) {
        const auto count = read(file.fd, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) io_error("read");
        if (count == 0) return output;
        if (output.size() + count > limit) throw std::runtime_error("File exceeds size limit");
        output.append(buffer, count);
    }
}

FileVersion atomic_write(const fs::path& path, std::string_view bytes,
                         const std::optional<FileVersion>& expected) {
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    Descriptor directory{open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (directory.fd < 0) io_error("open parent directory");
    const auto verify = [&] {
        if (expected && !(file_version(path) == *expected))
            throw std::runtime_error("File changed outside TXEdit");
    };
    verify();

    const auto name = (parent / ".txedit-XXXXXX").string();
    std::vector<char> temporary(name.begin(), name.end());
    temporary.push_back(0);
    Descriptor file{mkostemp(temporary.data(), O_CLOEXEC)};
    if (file.fd < 0) io_error("create temporary file");
    try {
        if (expected && expected->exists &&
            fchmod(file.fd, expected->info.st_mode & 0777) < 0) io_error("preserve permissions");
        while (!bytes.empty()) {
            const auto count = write(file.fd, bytes.data(), bytes.size());
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) io_error("write");
            if (count == 0) throw std::runtime_error("Incomplete write");
            bytes.remove_prefix(count);
        }
        if (fsync(file.fd) < 0) io_error("sync file");
        struct stat info{};
        if (fstat(file.fd, &info) < 0) io_error("stat temporary file");
        verify();
        if (expected && !expected->exists) {
            if (renameat2(AT_FDCWD, temporary.data(), AT_FDCWD, path.c_str(), RENAME_NOREPLACE) < 0) {
                if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
                    io_error("create destination");
                if (link(temporary.data(), path.c_str()) < 0) io_error("create destination");
                if (unlink(temporary.data()) < 0) io_error("remove temporary link");
            }
        } else if (rename(temporary.data(), path.c_str()) < 0) {
            io_error("replace destination");
        }
        if (fsync(directory.fd) < 0) io_error("sync parent directory after publishing");
        if (fstat(file.fd, &info) < 0) io_error("stat saved file");
        return {info, true};
    } catch (...) {
        unlink(temporary.data());
        throw;
    }
}
}

bool FileVersion::operator==(const FileVersion& other) const {
    const auto& a = info;
    const auto& b = other.info;
    return exists == other.exists && (!exists ||
        (a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
         a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
         a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec));
}

FileVersion file_version(const fs::path& path) {
    FileVersion version;
    if (lstat(path.c_str(), &version.info) < 0) {
        if (errno != ENOENT) io_error("stat destination");
    } else {
        if (!S_ISREG(version.info.st_mode))
            throw std::runtime_error("Destination is not a regular file");
        version.exists = true;
    }
    return version;
}

std::string read_text(const fs::path& path) {
    auto value = read_file(path, document_limit);
    if (!valid_text(value)) throw std::runtime_error("Invalid UTF-8 document");
    return value;
}

FileVersion save_document(const Snapshot& snapshot) {
    return atomic_write(snapshot.path, snapshot.text, snapshot.version);
}

void save_recovery(const fs::path& destination, const Snapshot& snapshot) {
    std::ostringstream header;
    const auto& info = snapshot.version.info;
    header << "TXEdit 1\n" << snapshot.path.native().size() << ' ' << snapshot.cursor << ' '
           << snapshot.top << ' ' << snapshot.horizontal << ' ' << snapshot.version.exists << ' '
           << info.st_dev << ' ' << info.st_ino << ' ' << info.st_size << ' '
           << info.st_mtim.tv_sec << ' ' << info.st_mtim.tv_nsec << ' '
           << info.st_ctim.tv_sec << ' ' << info.st_ctim.tv_nsec << '\n';
    auto bytes = header.str();
    bytes += snapshot.path.native();
    bytes += snapshot.text;
    atomic_write(destination, bytes, std::nullopt);
}

std::optional<Snapshot> load_recovery(const fs::path& path) {
    if (!file_version(path).exists) return std::nullopt;
    auto bytes = read_file(path, document_limit + 8192);
    const auto end = bytes.find('\n', 9);
    if (bytes.compare(0, 9, "TXEdit 1\n") != 0 || end == std::string::npos)
        throw std::runtime_error("Invalid recovery header");
    Snapshot value;
    size_t path_length = 0;
    auto& info = value.version.info;
    std::istringstream header(bytes.substr(9, end - 9));
    if (!(header >> path_length >> value.cursor >> value.top >> value.horizontal
                 >> value.version.exists >> info.st_dev >> info.st_ino >> info.st_size
                 >> info.st_mtim.tv_sec >> info.st_mtim.tv_nsec
                 >> info.st_ctim.tv_sec >> info.st_ctim.tv_nsec) ||
        path_length > bytes.size() - end - 1)
        throw std::runtime_error("Invalid recovery metadata");
    value.path = bytes.substr(end + 1, path_length);
    value.text = bytes.substr(end + 1 + path_length);
    if (!valid_text(value.text) || value.text.size() > document_limit ||
        value.path.native().find('\0') != std::string::npos)
        throw std::runtime_error("Invalid recovery data");
    value.cursor = std::min(value.cursor, value.text.size());
    while (value.cursor < value.text.size() &&
           (static_cast<unsigned char>(value.text[value.cursor]) & 0xc0) == 0x80)
        --value.cursor;
    return value;
}
