#pragma once

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <string>
#ifdef __APPLE__
#include <unistd.h>  // mkdtemp
#endif

// Each test owns a unique directory. Use the runner's sandbox on both Linux
// and Android, and clean up simulated partitions and plugin files on exit.
class TestDirectory {
public:
    explicit TestDirectory(const char* prefix) {
        const char* base = std::getenv("TMPDIR");
        auto parent = base && *base ? std::filesystem::absolute(base) : std::filesystem::current_path();
        path_ = (parent / (std::string(prefix) + "_XXXXXX")).string();
        if (!::mkdtemp(path_.data())) std::abort();
    }
    TestDirectory(const TestDirectory&) = delete;
    TestDirectory& operator=(const TestDirectory&) = delete;
    ~TestDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        assert(!ec);
    }
    const std::string& path() const { return path_; }
private:
    std::string path_;
};
