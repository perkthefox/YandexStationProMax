// Standalone, synthetic-only compatibility experiment. A score does NOT select
// the answering speaker. No coordinator, transport, account or capture client.
#include "profile.hpp"
#include "approval_check.hpp"
#include "hybrid_replay.hpp"

#if !defined(__aarch64__) || !defined(__ANDROID__)
#error Use the Android arm64 NDK for this program. profile_test.cpp runs on the host.
#endif

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace scorer {
namespace {
using Ptr = void*;
alignas(16) std::int16_t fixture[2 * blocks_per_trial * samples_per_block];

// Accept a bounded regular fixture only, never a microphone, pipe or live stream.
// Validate the entire input before loading the SDK or emitting any result.
int read_fixture() {
    struct stat s{};
    if (fstat(STDIN_FILENO, &s) || !S_ISREG(s.st_mode) ||
        (s.st_size != trial_bytes && s.st_size != 2 * trial_bytes)) return 0;
    const auto size = static_cast<std::size_t>(s.st_size);
    std::size_t used = 0;
    while (used < size) {
        const auto n = pread(STDIN_FILENO, reinterpret_cast<unsigned char*>(fixture) + used,
                             size - used, static_cast<off_t>(used));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        used += static_cast<std::size_t>(n);
    }
    return valid_fixture(fixture, size) ? static_cast<int>(size / trial_bytes) : 0;
}

bool isolate() {
    // Drop inherited descriptors except for the two diagnostic streams.
    close(STDIN_FILENO);
    auto* directory = opendir("/proc/self/fd");
    if (!directory) return false;
    while (auto* entry = readdir(directory)) {
        int fd = -1;
        if (std::sscanf(entry->d_name, "%d", &fd) == 1 && fd > 2 && fd != dirfd(directory))
            close(fd);
    }
    closedir(directory);
    const rlimit no_core{0, 0};
    if (setrlimit(RLIMIT_CORE, &no_core) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return false;
#define DENY(n) BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, SYS_##n, 0, 1), BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ERRNO|EPERM)
    sock_filter code[] = {
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(seccomp_data, nr)),
        DENY(socket), DENY(socketpair), DENY(connect), DENY(bind), DENY(listen),
        DENY(sendto), DENY(sendmsg), DENY(sendmmsg), DENY(accept), DENY(accept4),
        DENY(ioctl), DENY(execve), DENY(execveat), DENY(ptrace),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ALLOW)
    };
#undef DENY
    sock_fprog program{static_cast<unsigned short>(sizeof(code)/sizeof(code[0])), code};
    return !prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) && prctl(PR_GET_SECCOMP) == 2;
}

bool installed_profile() {
    int fd = open(apk, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat s{};
    BuildId id{};
    const bool match = !fstat(fd, &s) && S_ISREG(s.st_mode) &&
        pread(fd, id.data(), id.size(), library_offset + build_offset) == static_cast<ssize_t>(id.size()) &&
        supported(static_cast<std::size_t>(s.st_size), id);
    close(fd);
    return match;
}

std::uintptr_t load_library() {
    if (!installed_profile()) return 0;
    auto* so = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (!so) return 0;
    const auto anchor = dlsym(so, "Java_ru_yandex_io_sdk_plugins_counteractivation_jni_CounterActivationPluginNativeMethods_create");
    Dl_info info{};
    if (!anchor || !dladdr(anchor, &info) || !info.dli_fbase) return 0;
    const auto base = reinterpret_cast<std::uintptr_t>(info.dli_fbase);
    if (reinterpret_cast<std::uintptr_t>(anchor) - base != anchor_offset ||
        std::memcmp(reinterpret_cast<const void*>(base + build_offset),
                    expected_build.data(), expected_build.size())) return 0;
    return base;
}

// The function offsets apply only to IO SDK 3.367.25 on the tested Max.
// Verify the installed image and the loaded anchor before any relative call.
class Runner {
    std::uintptr_t base_ = 0;
    Ptr config_ = nullptr, handle_ = nullptr, error_ = nullptr;
    template<class T> T call(std::uintptr_t offset) const { return reinterpret_cast<T>(base_ + offset); }
    bool ok(const char* step) {
        if (!error_) return true;
        const int code = call<int(*)(Ptr)>(0x37a6730)(error_);
        std::fprintf(stderr, "SDK_ERROR %s %d\n", step, code);
        call<void(*)(Ptr*)>(0x37a673c)(&error_);
        error_ = nullptr;
        return false;
    }
    bool attach(const char* path, bool activation) {
        const int* channels = nullptr;
        call<void(*)(const char*, const int**, Ptr*)>(0x37a171c)(path, &channels, &error_);
        if (!ok("channels") || !required_channels(channels, activation)) return false;
        auto conf = call<Ptr(*)(const char*, Ptr*)>(0x37a0f24)(path, &error_);
        if (!ok("read") || !conf) return false;
        const int hz = call<int(*)(Ptr, Ptr*)>(0x37a1190)(conf, &error_);
        if (!ok("rate") || hz != rate) return false;
        // The native API consumes each configuration on attach.
        call<std::uintptr_t(*)(Ptr, Ptr, Ptr*)>(0x37a4190)(config_, conf, &error_);
        return ok("attach");
    }
    bool has_model() {
        const int n = call<int(*)(Ptr, Ptr*)>(0x37a441c)(config_, &error_);
        if (!ok("count") || n < 1 || n > 32) return false;
        for (int i = 0; i < n; ++i) {
            const char* name = call<const char*(*)(Ptr, int, Ptr*)>(0x37a4614)(config_, i, &error_);
            if (!ok("name") || !name) return false;
            if (!std::strcmp(name, model)) return true;
        }
        return false;
    }
public:
    int detections = 0;
    Runner() = default;
    Runner(const Runner&) = delete;
    ~Runner() {
        if (handle_) {
            call<void(*)(Ptr, Ptr*)>(0x37a1f08)(handle_, &error_);
            ok("destroy");
        }
        if (config_) call<void(*)(Ptr)>(0x37a40ec)(config_);
    }
    bool load() {
        base_ = load_library();
        if (!base_) return false;
        config_ = call<Ptr(*)(const char*, bool, Ptr*)>(0x37a3e88)("Yandex Station_2", true, &error_);
        if (!ok("config") || !config_ || !attach("models/alisa", true) ||
            !attach("models/ca", false) || !has_model()) return false;
        auto* handle = call<Ptr(*)(Ptr, int, int, const int*, bool, int, Ptr*)>(0x37a4aa8)
            (config_, rate, 3, ids, true, 0, &error_);
        if (!ok("start") || !handle) return false;
        handle_ = handle;
        return true;
    }
    bool feed(const std::int16_t* block, std::size_t index) {
        call<void(*)(Ptr, const std::int16_t*, int, Ptr*)>(0x37a36c0)
            (handle_, block, samples_per_block * sizeof(*block), &error_);
        if (!ok("feed")) return false;
        for (int event_no = 0; event_no < 8; ++event_no) {
            int event = call<int(*)(Ptr, Ptr*)>(0x37a3a90)(handle_, &error_);
            if (!ok("event")) return false;
            if (!event) return true;
            if (event != 2) continue;
            const int phrase = call<int(*)(Ptr, Ptr*)>(0x37a2338)(handle_, &error_);
            if (!ok("phrase")) return false;
            if (phrase != 1) continue;
            const float score = call<float(*)(Ptr, const char*, const void*, int, Ptr*)>(0x37a5468)
                (handle_, model, nullptr, 0, &error_);
            if (!ok("score") || !std::isfinite(score)) return false;
            ++detections;
            if (std::printf("RESULT block=%zu score=%.9g\n", index, score) < 0) return false;
        }
        return false;
    }
};

int run(Mode mode) {
    if (mode == Mode::invalid) return 11;
    const int trials = mode == Mode::synthetic ? read_fixture() : 0;
    if (mode == Mode::synthetic && !trials) return 16;
    if (!isolate()) return 12;
    if (mode == Mode::hybrid || mode == Mode::approval) {
        const auto base = load_library();
        if (!base) return 13;
        if (mode == Mode::approval) return approval::check(base) ? 0 : 20;
        return hybrid::check(base) ? 0 : 19;
    }
    Runner runner;
    if (!runner.load()) return 13;
    std::puts("READY local score only; no speaker arbitration");
    if (mode == Mode::check) {
        // Four seconds of silence followed by four seconds of generated noise.
        std::uint32_t seed = 0x44aa;
        for (std::size_t i = trial_bytes / 2; i < sizeof(fixture) / 2; i += 3) {
            const int x = 75 * noise(seed);
            fixture[i] = fixture[i+1] = static_cast<std::int16_t>(x);
            fixture[i+2] = static_cast<std::int16_t>(2*x);
        }
    }
    const auto blocks = blocks_per_trial * (trials ? trials : 2);
    for (std::size_t i = 0; i < blocks; ++i)
        if (!runner.feed(fixture + samples_per_block * i, i)) return 17;
    rusage resources{};
    if (!getrusage(RUSAGE_SELF, &resources))
        std::printf("SUMMARY blocks=%zu detections=%d peak_rss_kib=%ld\n",
                    blocks, runner.detections, resources.ru_maxrss);
    return runner.detections == trials ? 0 : 18;
}
} // namespace
} // namespace scorer

int main(int argc, char** argv) {
    std::setbuf(stdout, nullptr);
    std::setbuf(stderr, nullptr);
    const int status = scorer::run(scorer::parse(argc, argv));
    if (status) std::fprintf(stderr, "CA_ERROR %d\n", status);
    _exit(status);
}
