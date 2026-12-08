// host/steady.hpp against simulated PCs: g++ -std=c++20 -I host tests/steady_test.cpp && ./a.out
#include "steady.hpp"
#include <cstdio>
#include <functional>
#include <iterator>
#include <vector>

struct Run { std::vector<double> rate; int changes = 0; double last = 0; };

// `can(t)`: how many times 1x the PC can run at time t
static Run run(SteadySpeed &s, double wanted, double seconds, const std::function<double(double)> &can) {
    Run r;
    const double base = 1.0 / 60.0, start = 100.0;
    double now = start, second = start, before = -1;
    int frames = 0;
    s.restart();
    while (now < start + seconds) {
        now += base / can(now - start);
        const double until = s.frame(now, base, wanted);
        if (until > now) now = until;
        ++frames;
        if (before >= 0 && s.speed() != before) ++r.changes;
        before = s.speed();
        if (now - second >= 1.0) { r.rate.push_back(frames * base / (now - second)); second = now; frames = 0; }
    }
    r.last = s.speed();
    return r;
}

static int failed = 0;
static void check(bool ok, const char *what) { std::printf("%s: %s\n", ok ? "ok" : "FAILED", what); failed += !ok; }
static double spread(const Run &r, std::size_t from) {
    double lo = 1e9, hi = 0;
    for (std::size_t i = from; i < r.rate.size(); ++i) lo = std::min(lo, r.rate[i]), hi = std::max(hi, r.rate[i]);
    return hi - lo;
}

int main() {
    { SteadySpeed s; const Run r = run(s, 4, 30, [](double) { return 6.0; }); check(r.changes == 0 && spread(r, 0) < 0.1, "a fast PC holds 4x from the start"); }
    { SteadySpeed s; const Run r = run(s, 4, 120, [](double) { return 2.4; }); check(r.last >= 1.75 && r.last <= 2.25 && spread(r, 2) < 0.6, "a PC that can do 2.4x settles near 2x"); }
    {   // a battle: the cost swings between 1.9x and 3.2x every second or so
        SteadySpeed s;
        const Run r = run(s, 4, 120, [](double t) { return 2.55 + 0.65 * std::sin(t * 4.0); });
        std::printf("   swinging load: last %.2fx, changes %d, spread %.2f\n", r.last, r.changes, spread(r, 3));
        check(r.changes <= 12 && spread(r, 3) < 0.8, "a load that swings gives a steady speed");
    }
    {   // what the PC managed each second of a battle and its scene at 4x resolution, with another game running (2026-12-08)
        static const double kBattle[] = {2.23, 1.47, 1.95, 1.62, 1.62, 2.20, 1.77, 1.92, 2.22, 2.53, 2.75, 2.50, 2.43, 1.68, 1.72, 1.88, 2.27, 2.78, 2.63, 2.13, 2.13, 2.55, 2.60, 2.52,
                                         2.23, 1.95, 1.70, 1.55, 1.55, 1.50, 1.47, 1.33, 1.18, 1.52, 1.43, 1.40, 1.42, 1.45, 1.53, 1.55, 1.40, 1.40, 1.45, 1.33, 1.22, 1.60, 1.62, 1.50,
                                         1.50, 1.57, 1.85, 2.37, 2.08, 2.00, 2.27, 1.48, 1.57, 1.83, 1.78, 1.40, 1.33, 1.28, 1.33, 1.25, 1.20, 1.17, 1.22, 1.92};
        constexpr int kSeconds = static_cast<int>(std::size(kBattle));
        SteadySpeed s;
        const Run r = run(s, 4, kSeconds, [](double t) { return kBattle[std::min(static_cast<int>(t), kSeconds - 1)]; });
        double jumps = 0, before = 0, total = 0;
        for (std::size_t i = 3; i < r.rate.size(); ++i) jumps += std::abs(r.rate[i] - r.rate[i - 1]), before += std::abs(kBattle[i] - kBattle[i - 1]), total += r.rate[i];
        std::printf("   recorded battle: changes %d, mean %.2fx, change per second %.3f (unheld %.3f)\n  ", r.changes, total / (r.rate.size() - 3), jumps / (r.rate.size() - 3), before / (r.rate.size() - 3));
        for (const double v : r.rate) std::printf(" %.2f", v);
        std::printf("\n");
        check(jumps < before * 0.4, "a recorded battle runs far steadier");
    }
    {   // heavy, then light
        SteadySpeed s;
        const Run r = run(s, 4, 90, [](double t) { return t < 20 ? 2.0 : 6.0; });
        check(r.last == 4.0, "back to 4x once the PC can do it");
    }
    { SteadySpeed s; const Run r = run(s, 4, 30, [](double t) { return t > 10 && t < 10.01 ? 0.03 : 6.0; }); check(r.last == 4.0 && r.changes == 0, "one long stop (a load) changes nothing"); }
    { SteadySpeed s; const Run r = run(s, 4, 30, [](double t) { return std::fmod(t, 3.0) < 0.004 && t > 1 ? 0.2 : 6.0; }); check(r.last == 4.0 && r.changes == 0, "short hitches change nothing"); }
    { SteadySpeed s; const Run r = run(s, 4, 30, [](double) { return 0.7; }); check(r.last == 1.5, "never held below 1.5x"); }
    { SteadySpeed s; run(s, 4, 10, [](double) { return 2.0; }); const Run r = run(s, 2, 10, [](double) { return 3.0; }); check(r.last == 2.0 && spread(r, 0) < 0.1, "a new choice applies at once"); }
    return failed != 0;
}
