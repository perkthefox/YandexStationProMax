#include "assistant/live_helper.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#if defined(__ANDROID__) && defined(__aarch64__) && __ANDROID_API__ >= 28
#define LIVE_ANDROID 1
#include <elf.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#elif !defined(__ANDROID__) && defined(OPENSTATION_LIVE_HELPER_TEST)
#define LIVE_FAKE 1
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace openstation {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kLineLimit = 512 * 1024 - 1; // rt-pcm readCommands scanner
constexpr size_t kBufferLimit = 1024 * 1024;

int remaining(Clock::time_point deadline) {
    auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return static_cast<int>(std::clamp<int64_t>(left, 0, INT_MAX));
}

bool valid_line(const std::string& line) {
    json::Value object;
    return !line.empty() && line.size() <= kLineLimit &&
           line.find_first_of("\r\n\0", 0, 3) == std::string::npos &&
           json::Parser::parse(line, object) && object.is_obj();
}

struct Fd {
    int fd;
    explicit Fd(int value = -1) : fd(value) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    void reset(int value = -1) { if (fd >= 0) ::close(fd); fd = value; }
    int release() { const int result = fd; fd = -1; return result; }
};

#if defined(LIVE_ANDROID) || defined(LIVE_FAKE)
constexpr char kHelper[] = "/data/local/openstation/live/rt-pcm";
constexpr char kProfile[] = "/data/user/0/com.perkthefox.station.live/no_backup/codex";
constexpr int kDirectory = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;

bool owned_directory(int fd, uid_t owner, bool root) {
    struct stat s{};
    return ::fstat(fd, &s) == 0 && S_ISDIR(s.st_mode) && s.st_uid == owner &&
           (!(s.st_mode & S_IWGRP) || s.st_gid == owner) && !(s.st_mode & (root ? 0022 : 0002));
}

// The TV changes modes by deleting the marker or atomically replacing it.
// Retain the verified descriptor to prevent inode reuse. Check metadata
// without reopening files, reading their contents or blocking on a lock.
struct Selection {
    Fd file, directory;
    struct stat expected{};
    std::atomic<bool> revoked{false};

    bool current() {
        if (revoked.load()) return false;
        struct stat now{};
        if (::fstatat(directory.fd,"live-primary",&now,AT_SYMLINK_NOFOLLOW)!=0 ||
            now.st_dev!=expected.st_dev || now.st_ino!=expected.st_ino ||
            now.st_uid!=expected.st_uid || now.st_mode!=expected.st_mode ||
            now.st_size!=expected.st_size || now.st_nlink!=1 ||
#if defined(__APPLE__)
            now.st_ctimespec.tv_sec!=expected.st_ctimespec.tv_sec ||
            now.st_ctimespec.tv_nsec!=expected.st_ctimespec.tv_nsec
#else
            now.st_ctim.tv_sec!=expected.st_ctim.tv_sec ||
            now.st_ctim.tv_nsec!=expected.st_ctim.tv_nsec
#endif
            ) revoked.store(true);
        return !revoked.load();
    }
};

int64_t preference_at(int app, uid_t uid, bool take, bool primary=false, Selection* selection=nullptr) {
    Fd dir(::openat(app, "no_backup", kDirectory));
    if (!owned_directory(dir.fd, uid, false)) return false;
    if (primary && take) return 0;
    const auto* marker = primary ? "live-primary" : "live-once";
    constexpr char expected[] = "gpt-live-1.2";
    Fd file(::openat(dir.fd, marker, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat s{}, path{};
    if ((take && ::flock(file.fd, LOCK_EX|LOCK_NB)) || ::fstat(file.fd, &s) != 0 ||
        !S_ISREG(s.st_mode) || s.st_uid != uid ||
        s.st_nlink != 1 || (s.st_mode & 07777) != 0600 || s.st_size != sizeof(expected)-1) return false;
    char data[sizeof(expected)]{};
    if (::read(file.fd, data, sizeof(data)) != static_cast<ssize_t>(sizeof(expected)-1) ||
        std::memcmp(data, expected, sizeof(expected)-1) != 0) return false;
#if defined(__APPLE__)
    const timespec modified = s.st_mtimespec;
#else
    const timespec modified = s.st_mtim;
#endif
    timespec now{};
    if (::clock_gettime(CLOCK_REALTIME, &now) != 0 || modified.tv_sec<=0 ||
        modified.tv_sec > now.tv_sec ||
        (modified.tv_sec==now.tv_sec && modified.tv_nsec>now.tv_nsec)) return 0;
    if (!primary && (modified.tv_sec < now.tv_sec-60 ||
        (modified.tv_sec==now.tv_sec-60 && modified.tv_nsec<=now.tv_nsec))) return 0;
    if (::fstatat(dir.fd, marker, &path, AT_SYMLINK_NOFOLLOW)!=0 ||
        path.st_dev!=s.st_dev || path.st_ino!=s.st_ino) return 0;
    // Concurrent wake detections must not both consume the same opt-in.
    if (take && (::unlinkat(dir.fd, marker, 0)!=0 ||
                 ::fstat(file.fd, &s)!=0 || s.st_nlink!=0)) return 0;
    if (primary && selection) {
        selection->expected=s;
        selection->file.reset(file.release());
        selection->directory.reset(dir.release());
    }
    return int64_t(modified.tv_sec)*1000 + modified.tv_nsec/1000000;
}

std::function<bool()> watch_at(int app, uid_t uid, int64_t ticket) {
    auto selection=std::make_shared<Selection>();
    if (ticket<=0 || preference_at(app,uid,false,true,selection.get())!=ticket)
        return [] { return false; };
    return [selection] { return selection->current(); };
}

struct Launch {
    Fd binary, app;
    uid_t uid = 0;
    char executable[PATH_MAX]{};
    int limit = 0;
};

#if defined(LIVE_ANDROID)
bool get_app(Launch& run) {
    constexpr char kApp[] = "/data/user/0/com.perkthefox.station.live";
    if (::geteuid() != 0) return false;
    // Android permits /data/user/0 to be an alias of /data/data. Pin the
    // package directory itself; do not resolve a symlink at this component.
    run.app.reset(::open(kApp, kDirectory));
    struct stat s{};
    if (::fstat(run.app.fd, &s) != 0 || s.st_uid < 10000 || s.st_uid > 19999 ||
        s.st_uid != s.st_gid) return false;
    run.uid = s.st_uid;
    return owned_directory(run.app.fd, run.uid, false);
}

bool trusted_elf(int fd) {
    struct stat s{};
    Elf64_Ehdr h{};
    return ::fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_uid == 0 &&
           !(s.st_mode & (S_ISUID | S_ISGID | 0022)) && (s.st_mode & 0005) == 0005 &&
           ::pread(fd, &h, sizeof(h), 0) == sizeof(h) &&
           std::memcmp(h.e_ident, ELFMAG, SELFMAG) == 0 && h.e_ident[EI_CLASS] == ELFCLASS64 &&
           h.e_ident[EI_DATA] == ELFDATA2LSB && h.e_machine == EM_AARCH64 &&
           (h.e_type == ET_EXEC || h.e_type == ET_DYN) && h.e_version == EV_CURRENT &&
           h.e_ehsize == sizeof(h) && h.e_phnum && h.e_phentsize == sizeof(Elf64_Phdr) &&
           h.e_phoff <= static_cast<uint64_t>(s.st_size) &&
           static_cast<uint64_t>(h.e_phnum) * sizeof(Elf64_Phdr) <= static_cast<uint64_t>(s.st_size) - h.e_phoff;
}

bool prepare(Launch& run) {
    if (!get_app(run)) return false;
    Fd base(::open("/data/local/openstation", kDirectory));
    if (!owned_directory(base.fd, 0, true)) return false;
    Fd live(::openat(base.fd, "live", kDirectory));
    if (!owned_directory(live.fd, 0, true)) return false;
    constexpr int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    run.binary.reset(::openat(live.fd, "rt-pcm", flags));
    Fd server(::openat(live.fd, "codex-app-server", flags));
    Fd tools(::openat(live.fd, "codex-code-mode-host", flags));
    struct rlimit lim{};
    if (::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_max > INT_MAX) return false;
    run.limit = static_cast<int>(lim.rlim_max);
    return trusted_elf(run.binary.fd) && trusted_elf(server.fd) && trusted_elf(tools.fd);
}

bool drop_and_enter(const Launch& run) {
    constexpr gid_t inet = 3003;
    const auto id = run.uid;
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || ::prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0) ||
        ::setgroups(1, &inet) || ::setresgid(id,id,id) || ::setresuid(id,id,id)) return false;
    __user_cap_header_struct caps{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct empty[2]{};
    gid_t groups[1]{};
    if (::syscall(SYS_capset, &caps, empty) || ::getuid()!=id || ::geteuid()!=id ||
        ::getgid()!=id || ::getegid()!=id || ::getgroups(1, groups)!=1 || groups[0]!=inet) return false;
    // Never create a file or directory in app-controlled storage as root.
    if (::fchdir(run.app.fd) != 0) return false;
    for (const char* part : {"no_backup", "codex"}) {
        if (::mkdir(part, 0700) && errno != EEXIST) return false;
        int fd = ::open(part, kDirectory);
        struct stat s{};
        const bool ok = owned_directory(fd, id, false) && ::fstat(fd, &s)==0 &&
                        (std::strcmp(part,"codex")!=0 || (s.st_mode & 0777)==0700) && ::fchdir(fd)==0;
        if (fd >= 0) ::close(fd);
        if (!ok) return false;
    }
    struct stat cwd{}, path{};
    return ::stat(".", &cwd)==0 && ::lstat(kProfile, &path)==0 &&
           cwd.st_dev == path.st_dev && cwd.st_ino == path.st_ino;
}
#else
// The isolated host test can only re-exec itself, never a caller-provided command.
bool prepare(Launch& run) {
    if (::geteuid() == 0 || ::getuid()!=::geteuid() || ::getgid()!=::getegid()) return false;
    const long limit = ::sysconf(_SC_OPEN_MAX);
    if (limit < 4 || limit > INT_MAX) return false;
    run.limit = static_cast<int>(limit);
#if defined(__APPLE__)
    uint32_t size = sizeof(run.executable);
    return _NSGetExecutablePath(run.executable, &size) == 0 && run.executable[0] == '/';
#else
    const auto size = ::readlink("/proc/self/exe", run.executable, sizeof(run.executable));
    return size > 0 && static_cast<size_t>(size) < sizeof(run.executable);
#endif
}
#endif

bool signal_launch(int fd, char byte) {
    ssize_t n;
    do { n=::write(fd,&byte,1); } while (n<0 && errno==EINTR);
    return n==1;
}

// Only async-signal-safe work between fork and exec. Require positive
// acknowledgement of the privilege drop before treating CLOEXEC as success.
[[noreturn]] void launch(const Launch& run, int channel, int notice, int nullfd, bool status) {
    ::umask(0077);
    if (::setsid()<0 || ::dup2(channel,0)<0 || ::dup2(channel,1)<0 || ::dup2(nullfd,2)<0) _exit(127);
#if defined(LIVE_ANDROID)
    if (!drop_and_enter(run)) _exit(127);
#else
    if (::chdir("/") != 0) _exit(127);
#endif
    for (int fd=3;fd<run.limit;++fd)
        if (fd != notice && fd != run.binary.fd) ::close(fd);
    char path[] = "PATH=/system/bin";
    char root[] = "ANDROID_ROOT=/system";
    char data[] = "ANDROID_DATA=/data";
    char* env[] = {path,root,data,nullptr};
    char* args[] = {const_cast<char*>(kHelper), const_cast<char*>("--codex"),
        const_cast<char*>(status ? "status" : "call"), const_cast<char*>("--profile"),
        const_cast<char*>(kProfile), nullptr};
    if (!signal_launch(notice,'R')) _exit(127);
#if defined(LIVE_ANDROID)
    ::fexecve(run.binary.fd,args,env);
#else
    ::execve(run.executable,args,env);
#endif
    signal_launch(notice,'E');
    _exit(127);
}

bool pair_fds(Fd& first, Fd& second, bool stream) {
    int fds[2]{};
#if defined(__APPLE__)
    if ((stream ? ::socketpair(AF_UNIX, SOCK_STREAM,0,fds) : ::pipe(fds)) != 0) return false;
#else
    if ((stream ? ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC,0,fds) :
                  ::pipe2(fds,O_CLOEXEC)) != 0) return false;
#endif
    first.reset(fds[0]); second.reset(fds[1]);
    return fds[0]>2 && fds[1]>2 && ::fcntl(fds[0],F_SETFD,FD_CLOEXEC)==0 &&
           ::fcntl(fds[1],F_SETFD,FD_CLOEXEC)==0;
}

bool launched(int fd) {
    const auto end = Clock::now()+std::chrono::seconds(2);
    pollfd p{fd,POLLIN,0};
    bool ready=false;
    do {
        const int n = ::poll(&p,1,remaining(end));
        if (n>0) {
            char byte;
            const auto got=::read(fd,&byte,1);
            if (got==0) return ready;
            if (got<0 && errno==EINTR) continue;
            if (got!=1 || byte!='R' || ready) return false;
            ready=true;
            continue;
        }
        if (!n || errno!=EINTR) break;
    } while (Clock::now()<end);
    return false;
}
#endif
} // namespace


struct LiveHelper::State {
    Fd socket;
    pid_t pid = -1;
    std::atomic<bool> ready{false}, closed{false};
    std::timed_mutex reader, writer;
    std::string pending;

    void disconnect() {
        if (!closed.exchange(true)) ::shutdown(socket.fd,SHUT_RDWR);
    }

    // Shared by read() and a blocked sender. Caller owns reader.
    Read receive() {
        char block[16384];
        const ssize_t n=::recv(socket.fd,block,sizeof(block),MSG_DONTWAIT);
        if (n>0) {
            if (pending.size()+n>kBufferLimit) return Read::Error;
            pending.append(block,static_cast<size_t>(n));
            const size_t last=pending.rfind('\n');
            if (pending.size()-(last==std::string::npos ? 0 : last+1)>kLineLimit) return Read::Error;
            return Read::Line; // progress, possibly a partial line
        }
        if (n==0) return pending.empty() ? Read::Closed : Read::Error;
        if (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) return Read::Timeout;
        return Read::Error;
    }

    void stop() {
        disconnect();
        if (pid<=1) return;
        // Only this instance owns/reaps the direct child. Do not reap it
        // until its group has been signaled; the PID must never be recycled.
        const auto child=pid;
        const pid_t target=::getpgid(child)==child ? -child : child;
        ::kill(target,SIGTERM);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        ::kill(target,SIGKILL);
        const auto end=Clock::now()+std::chrono::milliseconds(100);
        do {
            const pid_t got=::waitpid(child,nullptr,WNOHANG);
            if (got==child || (got<0 && errno==ECHILD)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (Clock::now()<end);
        // Keep mute and stop bounded even if the kernel has the child
        // in an uninterruptible wait. The reaper never signals a process.
        std::thread([child] {
            while (::waitpid(child,nullptr,0)<0 && errno==EINTR) {}
        }).detach();
    }
};

#if defined(LIVE_FAKE)
namespace live_helper_test {
int64_t primary(int app, uid_t uid) { return preference_at(app,uid,false,true); }
std::function<bool()> watch(int app, uid_t uid, int64_t ticket) { return watch_at(app,uid,ticket); }
int64_t peek(int app, uid_t uid) { return preference_at(app,uid,false); }
bool consume(int app, uid_t uid) { return preference_at(app,uid,true)>0; }
}
#endif

bool LiveHelper::available() {
#if defined(LIVE_ANDROID) || defined(LIVE_FAKE)
    Launch run;
    return prepare(run);
#else
    return false;
#endif
}

bool LiveHelper::consume_trial() { return trial_ticket(true)>0; }

int64_t LiveHelper::trial_ticket(bool take) {
#if defined(LIVE_ANDROID)
    // Cheap negative case in the existing standby worker. Never trust a
    // path lookup alone; the validation below pins the UID and file.
    if (!take && ::access("/data/user/0/com.perkthefox.station.live/no_backup/live-once", F_OK)!=0) return 0;
    Launch run;
    return get_app(run) ? preference_at(run.app.fd,run.uid,take) : 0;
#else
    (void)take;
    return 0;
#endif
}

int64_t LiveHelper::primary_ticket() {
#if defined(LIVE_ANDROID)
    if (::access("/data/user/0/com.perkthefox.station.live/no_backup/live-primary",F_OK)!=0) return 0;
    Launch run;
    return get_app(run) ? preference_at(run.app.fd,run.uid,false,true) : 0;
#else
    return 0;
#endif
}

std::function<bool()> LiveHelper::watch_primary(int64_t ticket) {
#if defined(LIVE_ANDROID)
    Launch run;
    if (get_app(run)) return watch_at(run.app.fd,run.uid,ticket);
#else
    (void)ticket;
#endif
    return [] { return false; };
}

std::shared_ptr<LiveHelper::State> LiveHelper::snapshot() {
    std::lock_guard<std::mutex> lock(lifecycle_);
    return state_;
}

bool LiveHelper::start(bool status_only) {
#if defined(LIVE_ANDROID) || defined(LIVE_FAKE)
    auto state=std::make_shared<State>();
    Fd notice;
    {
        std::lock_guard<std::mutex> lock(lifecycle_);
        if (state_) return false;
        struct sigaction action{};
        if (::sigaction(SIGCHLD,nullptr,&action)!=0 || action.sa_handler==SIG_IGN ||
            (action.sa_flags&SA_NOCLDWAIT)!=0) return false;
        Launch run;
        Fd comm, report, nullfd(::open("/dev/null",O_RDWR|O_CLOEXEC));
        if (nullfd.fd<3 || !prepare(run) || !pair_fds(state->socket,comm,true) ||
            !pair_fds(notice,report,false)) return false;
        const int flags = ::fcntl(state->socket.fd, F_GETFL);
        if (flags<0 || ::fcntl(state->socket.fd, F_SETFL, flags | O_NONBLOCK)) return false;
        state->pid=::fork();
        if (state->pid<0) return false;
        if (state->pid==0) launch(run,comm.fd,report.fd,nullfd.fd,status_only);
        state_=state;
    }
    const bool success=launched(notice.fd);
    {
        std::lock_guard<std::mutex> lock(lifecycle_);
        if (state_!=state) return false; // close() interrupted the launch
        if (success) {
            state->ready.store(true);
            return true;
        }
        state_.reset();
    }
    state->stop();
#else
    (void)status_only;
#endif
    return false;
}

bool LiveHelper::send(const std::string& line,int timeout_ms) {
    const auto end=Clock::now()+std::chrono::milliseconds(std::max(timeout_ms,0));
    auto state=snapshot();
    if (!state || !state->ready || state->closed || !valid_line(line)) return false;
    std::unique_lock<std::timed_mutex> lock(state->writer,std::defer_lock);
    if (!lock.try_lock_until(end)) return false;
    const auto data=line+"\n";
    size_t off=0;
    do {
        if (state->closed) return false;
        const auto n=::send(state->socket.fd,data.data()+off,data.size()-off,MSG_DONTWAIT|MSG_NOSIGNAL);
        if (n>0) {
            off+=static_cast<size_t>(n);
            if (off==data.size()) return true;
        } else if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) {
            // The peer may be blocked writing a large answer before it
            // reads our next command. Drain stdout, preserving line order.
            std::unique_lock<std::timed_mutex> reader(state->reader,std::try_to_lock);
            pollfd p{state->socket.fd,static_cast<short>(POLLOUT|(reader ? POLLIN : 0)),0};
            int r=::poll(&p,1,remaining(end));
            if (r<0 && errno==EINTR) continue;
            if (r<=0 || p.revents&(POLLERR|POLLNVAL|POLLHUP)) break;
            if (reader && (p.revents&POLLIN)) {
                const auto received=state->receive();
                if (received==Read::Error || received==Read::Closed) break;
            }
        } else if (n==0 || errno!=EINTR) break;
    } while (Clock::now()<end);
    // Never let a following command complete a partially transmitted line.
    state->disconnect();
    return false;
}

LiveHelper::Read LiveHelper::read(std::string& line,int timeout_ms) {
    line.clear();
    const auto end=Clock::now()+std::chrono::milliseconds(std::max(timeout_ms,0));
    auto state=snapshot();
    if (!state || !state->ready || state->closed) return Read::Closed;
    std::unique_lock<std::timed_mutex> lock(state->reader,std::defer_lock);
    if (!lock.try_lock_until(end)) return Read::Timeout;
    for (;;) {
        if (state->closed) return Read::Closed;
        const auto pos=state->pending.find('\n');
        if (pos!=std::string::npos) {
            line.assign(state->pending,0,pos);
            state->pending.erase(0,pos+1);
            if (valid_line(line)) return Read::Line;
            line.clear();
            break;
        }
        pollfd p{state->socket.fd,POLLIN,0};
        const auto r=::poll(&p,1,remaining(end));
        if (r==0) return Read::Timeout;
        if (r<0 && errno==EINTR) {
            if (Clock::now()>=end) return Read::Timeout;
            continue;
        }
        if (r<0 || (p.revents&POLLNVAL)) break;
        const auto result=state->receive();
        if (result==Read::Error || result==Read::Closed) {
            state->disconnect();
            return result;
        }
        if (Clock::now()>=end && state->pending.find('\n')==std::string::npos) return Read::Timeout;
    }
    state->disconnect();
    return Read::Error;
}

void LiveHelper::close() {
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(lifecycle_);
        state.swap(state_);
    }
    if (state) state->stop();
}

} // namespace openstation
