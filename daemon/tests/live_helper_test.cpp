// Host-only. Compile this file and live_helper.cpp with
// -DOPENSTATION_LIVE_HELPER_TEST=1. The subprocess is the same test binary.
#ifdef NDEBUG
#undef NDEBUG
#endif
#if defined(__ANDROID__) || !defined(OPENSTATION_LIVE_HELPER_TEST)
#error This test needs a non-Android, unprivileged test target.
#endif

#include "assistant/live_helper.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace openstation::live_helper_test {
bool consume(int, uid_t);
int64_t peek(int,uid_t);
int64_t primary(int,uid_t);
std::function<bool()> watch(int,uid_t,int64_t);
}
using openstation::LiveHelper;
using Read = LiveHelper::Read;
using namespace std::chrono_literals;

namespace {
const std::string blob=R"({"blob":")"+std::string(384*1024,'x')+R"("})";

int child(int argc, char** argv) {
    if (argc!=5 || std::strcmp(argv[1],"--codex") || std::strcmp(argv[3],"--profile") ||
        std::strcmp(argv[4],"/data/user/0/com.perkthefox.station.live/no_backup/codex") ||
        ::getuid()==0 || ::getpgid(0)!=::getpid() || ::getenv("STATION_INHERIT_TEST") ||
        ::fcntl(201,F_GETFD)!=-1) return 1;
    std::cerr << "must never reach parent\n";
    if (!std::strcmp(argv[2],"status")) {
        std::cout << R"({"type":"status"})" << std::endl;
        return 0;
    }
    if (std::strcmp(argv[2],"call")) return 1;
    std::string command;
    while (std::getline(std::cin,command)) {
        if (command==R"({"cmd":"duplex"})") {
            std::cout << blob << std::endl;
            if (!std::getline(std::cin,command) || command!=blob) return 2;
            std::cout << R"({"ok":true})" << std::endl;
        } else if (command==R"({"cmd":"stuck"})") {
            std::signal(SIGTERM,SIG_IGN);
            std::cout << R"({"stuck":true})" << std::endl;
            for (;;) ::pause();
        } else if (command==R"({"cmd":"split"})") {
            std::cout << "{\"a\":" << std::flush;
            std::this_thread::sleep_for(60ms);
            std::cout << "1}\n{}\n" << std::flush;
        } else if (command==R"({"cmd":"short"})") {
            std::cout << "{" << std::flush;
            return 0;
        } else if (command==R"({"cmd":"invalid"})") {
            std::cout << "unexpected private text" << std::endl;
        } else if (command==R"({"cmd":"huge"})") {
            std::cout << std::string(600*1024,'x') << std::flush;
        } else if (command==R"({"cmd":"quit"})") return 0;
        else std::cout << command << std::endl;
    }
    return 0;
}

void marker() {
    using openstation::live_helper_test::consume;
    char path[]="/tmp/live-helper-test.XXXXXX";
    assert(::mkdtemp(path));
    const int dir=::open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(dir>=0);
    const auto id=::getuid();
    const auto check=[&]{return consume(dir,id);};
    assert(!check());
    assert(::symlinkat(".",dir,"no_backup")==0);
    assert(!check());
    assert(::unlinkat(dir,"no_backup",0)==0);
    assert(::mkdirat(dir,"no_backup",0700)==0);
    const int sub=::openat(dir,"no_backup",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(sub>=0);
    const char* name="live-once";
    auto write_trial=[&](const std::string& data,mode_t mode,int delta){
        int fd=::openat(sub,name,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
        assert(fd>=0 && ::write(fd,data.data(),data.size())==static_cast<ssize_t>(data.size()));
        assert(::fchmod(fd,mode)==0);
        timespec t{};
        assert(::clock_gettime(CLOCK_REALTIME,&t)==0);
        t.tv_sec+=delta;
        const timespec ts[]={t,t};
        assert(::futimens(fd,ts)==0);
        ::close(fd);
    };
    constexpr char model[]="gpt-live-1.2";
    assert(::symlinkat("other",sub,name)==0 && !check());
    assert(::unlinkat(sub,name,0)==0);
    assert(::mkfifoat(sub,name,0600)==0 && !check());
    assert(::unlinkat(sub,name,0)==0);
    write_trial("gpt-live-1.2\n",0600,0); assert(!check());
    write_trial("gpt-live-1.1",0600,0); assert(!check());
    write_trial(model,0644,0); assert(!check());
    write_trial(model,0600,-61); assert(!check());
    // A long-lived choice is distinct from a single-use read-only trial.
    assert(::renameat(sub,name,sub,"live-primary")==0);
    using openstation::live_helper_test::primary;
    const auto stamp=primary(dir,id);
    assert(stamp>0 && !check() && stamp==primary(dir,id));
    assert(primary(dir,id+1)==0);
    using openstation::live_helper_test::watch;
    assert(!watch(dir,id,0)() && !watch(dir,id+1,stamp)() && !watch(dir,id,stamp-1)());
    auto original=watch(dir,id,stamp);
    assert(original());
    // A trial for a later wake has no effect on a current primary call.
    write_trial(model,0600,0);
    assert(original());
    // Replacement with the same model and timestamp still ends this call.
    const timespec exact{static_cast<time_t>(stamp/1000),static_cast<long>(stamp%1000)*1000000};
    const timespec times[]={exact,exact};
    assert(::utimensat(sub,name,times,0)==0);
    assert(::renameat(sub,name,sub,"live-primary")==0);
    assert(primary(dir,id)==stamp && !original());
    auto replacement=watch(dir,id,stamp);
    assert(replacement());
    assert(::fchmodat(sub,"live-primary",0644,0)==0 && !primary(dir,id));
    assert(!replacement());
    assert(::fchmodat(sub,"live-primary",0600,0)==0 && !replacement());
    auto still_selected=watch(dir,id,stamp);
    assert(still_selected());
    assert(::unlinkat(sub,"live-primary",0)==0 && !primary(dir,id));
    assert(!still_selected());
    assert(::symlinkat("other",sub,"live-primary")==0 && !primary(dir,id));
    assert(::unlinkat(sub,"live-primary",0)==0);
    write_trial(model,0600,60); assert(!check());
    write_trial(model,0600,-59); assert(!consume(dir,id+1));
    assert(::linkat(sub,name,sub,"other",0)==0 && !check());
    assert(::unlinkat(sub,"other",0)==0);
    assert(check() && !check());
    write_trial(model,0600,0);
    const auto ticket = openstation::live_helper_test::peek(dir,id);
    assert(ticket>0 && ticket==openstation::live_helper_test::peek(dir,id));
    assert(!openstation::live_helper_test::peek(dir,id+1));
    std::atomic<int> accepted{0};
    auto race=[&]{if(check())++accepted;};
    std::thread a(race),b(race);a.join();b.join();
    assert(accepted==1 && !check());
    assert(!openstation::live_helper_test::peek(dir,id));
    ::close(sub);
    assert(::unlinkat(dir,"no_backup",AT_REMOVEDIR)==0);
    ::close(dir);
    assert(::rmdir(path)==0);
}

void messaging() {
    assert(!LiveHelper::consume_trial() && LiveHelper::available());
    LiveHelper helper;
    std::string line="stale";
    assert(helper.read(line)==Read::Closed && line.empty() && !helper.send("{}"));
    assert(helper.start(true) && !helper.start());
    assert(helper.read(line,2000)==Read::Line && line==R"({"type":"status"})");
    assert(helper.read(line,2000)==Read::Closed && !helper.send("{}"));
    helper.close();
    assert(helper.start());
    assert(!helper.send("") && !helper.send("[]") && !helper.send("{}\n{}"));
    assert(!helper.send("{not_json}") && !helper.send(std::string(512*1024,'x')));
    assert(helper.send(R"({"cmd":"split"})"));
    assert(helper.read(line,10)==Read::Timeout && line.empty());
    assert(helper.read(line,1000)==Read::Line && line==R"({"a":1})");
    assert(helper.read(line,1000)==Read::Line && line=="{}");
    assert(helper.send(R"({"cmd":"duplex"})") && helper.send(blob,2000));
    assert(helper.read(line,2000)==Read::Line && line==blob);
    assert(helper.read(line,1000)==Read::Line && line==R"({"ok":true})");
    assert(helper.send(R"({"cmd":"quit"})"));
    std::this_thread::sleep_for(120ms);
    // Peer exit while the socket has not yet been read must not raise SIGPIPE.
    assert(!helper.send("{}",100));
    helper.close();helper.close();
    for (auto cmd:{"short","huge","invalid"}) {
        assert(helper.start());
        assert(helper.send(std::string("{\"cmd\":\"")+cmd+"\"}"));
        assert(helper.read(line,2000)==Read::Error && line.empty());
        helper.close();
    }
}

void stop() {
    LiveHelper other,blocked;
    std::string line;
    assert(other.start() && blocked.start());
    assert(blocked.send(R"({"cmd":"stuck"})"));
    assert(blocked.read(line,2000)==Read::Line);
    std::thread reader([&]{std::string input;assert(blocked.read(input,4000)==Read::Closed);});
    std::this_thread::sleep_for(20ms);
    const auto start=std::chrono::steady_clock::now();
    blocked.close();reader.join();
    assert(std::chrono::steady_clock::now()-start<800ms);
    assert(other.send("{}")&&other.read(line,1000)==Read::Line&&line=="{}");
    assert(other.send(R"({"cmd":"stuck"})") && other.read(line,1000)==Read::Line);
    assert(!other.send(blob,40) && !other.send("{}"));
}
} // namespace

int main(int argc,char** argv) {
    if(argc>1) return child(argc,argv);
    ::alarm(15);
    assert(::geteuid()!=0);
    std::signal(SIGPIPE,SIG_DFL);
    assert(::setenv("STATION_INHERIT_TEST","sentinel",1)==0);
    const int sentinel=::open("/dev/null",O_RDONLY);
    assert(sentinel>=0 && ::dup2(sentinel,201)==201);
    ::close(sentinel);
    marker();
    messaging();
    stop();
    ::close(201);
    assert(::waitpid(-1,nullptr,WNOHANG)==-1 && errno==ECHILD);
    std::cout<<"live_helper_test OK\n";
}
