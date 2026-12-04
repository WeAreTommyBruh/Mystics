// host/profile.cpp for Android on arm64: the same SIGPROF sampler, with the program counter and the return address (x30) of arm64, the
// addresses counted from libmain.so's load address (llvm-symbolizer on the unstripped build/android-arm64/libmain.so names them).
// An app never ends the way a run of ps2run does, so start_profile's caller gives the time to write too: PS2_PROFILE=<file>,
// PS2_PROFILE_SECONDS=<start>,<length> (env.txt in the app's folder, host/settings.cpp).
#include "profile.hpp"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <chrono>
#include <thread>
#include <unwind.h>
#include <sys/syscall.h>
#include <cstdint>
#include <cstdio>
#include <dlfcn.h>
#include <map>
#include <string>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

namespace {

constexpr std::size_t kSlots = 1u << 22;  // 64 MB of code in 16-byte steps
constexpr std::size_t kOutside = 1u << 14;
std::uint32_t g_hits[kSlots];
std::uint32_t g_caller_hits[kSlots];
std::uintptr_t g_outside_pc[kOutside];
std::uint32_t g_outside_hits[kOutside];
std::uintptr_t g_base = 0;
std::uint64_t g_samples = 0, g_lost = 0;

void sample(int, siginfo_t *, void *context) {
    const auto *uc = static_cast<const ucontext_t *>(context);
    const std::uintptr_t pc = static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
    ++g_samples;
    const std::uintptr_t offset = (pc - g_base) >> 4;
    if (pc >= g_base && offset < kSlots) {
        ++g_hits[offset];
        return;
    }
    // outside libmain.so (libc, the GPU driver, the kernel's vDSO): the caller in libmain.so, and the library by name
    const std::uintptr_t caller = static_cast<std::uintptr_t>(uc->uc_mcontext.regs[30]);
    const std::uintptr_t coff = (caller - g_base) >> 4;
    if (caller >= g_base && coff < kSlots) ++g_caller_hits[coff];
    const std::uintptr_t key = pc >> 4;
    for (std::size_t i = 0, h = (key * 0x9E3779B97F4A7C15ull) >> 50; i < 64; ++i, h = (h + 1) & (kOutside - 1)) {
        if (g_outside_pc[h] == key) { ++g_outside_hits[h]; return; }
        if (!g_outside_pc[h]) { g_outside_pc[h] = key; g_outside_hits[h] = 1; return; }
    }
    ++g_lost;
}

void arm() {
    struct sigaction sa{};
    sa.sa_sigaction = sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    itimerval timer{};
    timer.it_interval.tv_usec = 1000;
    timer.it_value.tv_usec = 1000;
    setitimer(ITIMER_PROF, &timer, nullptr);
}


// --- PS2_PROFILE_THREAD=<name>: wall-clock stacks of one thread (asleep or not), for a game that waits instead of working. A helper
// thread signals it every 5 ms; the handler walks its stack (up to 12 frames) and the stacks are counted. Lines "= <count> <pc> <pc> ...".
constexpr int kDepth = 12;
constexpr std::size_t kStacks = 1u << 12;
struct Stack {
    std::uintptr_t pc[kDepth];
    int depth;
    std::uint32_t hits;
};
Stack g_stacks[kStacks];
std::uint64_t g_stack_samples = 0;
volatile bool g_wall_on = false;

struct Walk {
    std::uintptr_t pc[kDepth];
    int depth;
};
_Unwind_Reason_Code step(_Unwind_Context *context, void *arg) {
    Walk &w = *static_cast<Walk *>(arg);
    if (w.depth >= kDepth) return _URC_END_OF_STACK;
    w.pc[w.depth++] = _Unwind_GetIP(context);
    return _URC_NO_REASON;
}

void wall_sample(int) {
    Walk w{};
    _Unwind_Backtrace(step, &w);
    ++g_stack_samples;
    std::uint64_t h = 1469598103934665603ull;
    for (int i = 2; i < w.depth; ++i) h = (h ^ w.pc[i]) * 1099511628211ull;  // frames 0 and 1: this handler and the signal trampoline
    for (std::size_t i = 0, k = h & (kStacks - 1); i < 64; ++i, k = (k + 1) & (kStacks - 1)) {
        Stack &s = g_stacks[k];
        if (s.hits && s.depth == w.depth && std::memcmp(s.pc + 2, w.pc + 2, sizeof(std::uintptr_t) * (w.depth - 2)) == 0) { ++s.hits; return; }
        if (!s.hits) { std::memcpy(s.pc, w.pc, sizeof w.pc); s.depth = w.depth; s.hits = 1; return; }
    }
}

// the thread of that name that has used the most processor time (two threads can share a name)
pid_t thread_named(const char *name) {
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return 0;
    pid_t found = 0;
    unsigned long long most = 0;
    while (dirent *e = readdir(dir)) {
        char path[64], comm[32] = {};
        std::snprintf(path, sizeof path, "/proc/self/task/%s/comm", e->d_name);
        if (std::FILE *f = std::fopen(path, "r")) {
            if (std::fgets(comm, sizeof comm, f)) comm[std::strcspn(comm, "\n")] = 0;
            std::fclose(f);
        }
        if (std::strcmp(comm, name)) continue;
        unsigned long long time = 0;
        std::snprintf(path, sizeof path, "/proc/self/task/%s/stat", e->d_name);
        if (std::FILE *f = std::fopen(path, "r")) {
            char line[512] = {};
            if (std::fgets(line, sizeof line, f))
                if (const char *rest = std::strrchr(line, ')')) {
                    unsigned long long utime = 0, stime = 0;
                    if (std::sscanf(rest + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) == 2) time = utime + stime;
                }
            std::fclose(f);
        }
        if (!found || time > most) {
            found = static_cast<pid_t>(std::atoi(e->d_name));
            most = time;
        }
    }
    closedir(dir);
    return found;
}

}  // namespace

void start_profile(std::uint64_t) {
    Dl_info self{};
    if (dladdr(reinterpret_cast<void *>(&start_profile), &self)) g_base = reinterpret_cast<std::uintptr_t>(self.dli_fbase);
    if (const char *name = std::getenv("PS2_PROFILE_THREAD")) {
        const pid_t tid = thread_named(name);
        if (!tid) return;
        std::signal(SIGURG, wall_sample);
        g_wall_on = true;
        std::thread([tid] {
            while (g_wall_on) {
                syscall(SYS_tgkill, getpid(), tid, SIGURG);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }).detach();
        return;
    }
    arm();
}

void write_profile(const char *path) {
    itimerval timer{};
    setitimer(ITIMER_PROF, &timer, nullptr);
    g_wall_on = false;
    std::FILE *f = std::fopen(path, "w");
    if (!f) return;
    for (const Stack &st : g_stacks) {
        if (!st.hits) continue;
        std::fprintf(f, "= %u", st.hits);
        for (int i = 2; i < st.depth; ++i) std::fprintf(f, " %zx", static_cast<std::size_t>(st.pc[i] - g_base));
        std::fprintf(f, "\n");
    }
    std::fprintf(f, "# samples %llu lost %llu\n", static_cast<unsigned long long>(g_samples), static_cast<unsigned long long>(g_lost));
    for (std::size_t i = 0; i < kSlots; ++i)
        if (g_hits[i]) std::fprintf(f, "%zx %u\n", i << 4, g_hits[i]);
    for (std::size_t i = 0; i < kSlots; ++i)
        if (g_caller_hits[i]) std::fprintf(f, "^ %zx %u\n", i << 4, g_caller_hits[i]);
    std::map<std::string, std::uint64_t> outside;
    for (std::size_t i = 0; i < kOutside; ++i) {
        if (!g_outside_pc[i]) continue;
        Dl_info info{};
        std::string name = "?";
        if (dladdr(reinterpret_cast<void *>(g_outside_pc[i] << 4), &info)) {
            if (info.dli_sname) name = info.dli_sname;
            else if (info.dli_fname) name = info.dli_fname;
        }
        outside[name] += g_outside_hits[i];
    }
    for (const auto &[name, hits] : outside) std::fprintf(f, "@ %llu %s\n", static_cast<unsigned long long>(hits), name.c_str());
    std::fclose(f);
}
