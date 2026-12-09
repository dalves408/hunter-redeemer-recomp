// Deterministic scheduler, see kernel.h. One guest thread has the turn; the others wait on their own condition
// variable until the turn is handed to them. The order is decided only by what the threads do (waits, signals,
// clock reads), never by how fast the host runs them, so two runs given the same input do the same things.
#include <chrono>
#include <cstdlib>
#include <map>
#include <thread>

#include "app/det.h"
#include "kernel/kernel.h"

namespace kernel {
void SetGuestClocks(uint64_t ns);  // xboxkrnl.cpp
uint8_t GetIrql();
}  // namespace kernel

namespace kernel::sched {
namespace {

enum : int { kNone = 0, kRunning = 1, kReady = 2, kBlocked = 3, kDone = 4 };

constexpr uint64_t kSlice = 1000;  // clock reads between chances for others to run: 1 virtual ms

std::mutex g_m;
Thread* g_owner = nullptr;
std::deque<Thread*> g_ready;
std::atomic<uint64_t> g_now{0};
uint64_t g_seq = 0;
uint64_t g_reads = 0;
std::atomic<uint64_t> g_progress{0};
// HR_DET_STATS: counts per second in the log
std::atomic<uint64_t> g_n_reads{0}, g_n_switch{0}, g_n_events{0}, g_n_sleeps{0}, g_n_slices{0};
}  // namespace
std::atomic<uint64_t> g_stat_settimer{0}, g_stat_fire{0}, g_stat_stale{0}, g_stat_dpc{0};
std::atomic<uint64_t> g_stat_wsat{0}, g_stat_wapc{0}, g_stat_wpoll{0}, g_stat_wblock{0}, g_stat_wspur{0};
namespace {

struct Sleeper {
    Thread* t;
    uint64_t block;
};
std::multimap<std::pair<uint64_t, uint64_t>, Sleeper> g_sleepers;           // (when, seq)
std::multimap<std::pair<uint64_t, uint64_t>, std::function<void()>> g_events;  // (when, seq)

// virtual time is held to the host's clock: ahead, the scheduler sleeps; far behind, it carries on from there
std::atomic<int64_t> g_hold{0};  // real time to leave out of the pacing (Hold)
void Pace(uint64_t vt) {
    using namespace std::chrono;
    static bool anchored = false;
    static steady_clock::time_point anchor;
    static uint64_t vanchor = 0;
    auto now = steady_clock::now();
    if (int64_t h = g_hold.exchange(0)) anchor += nanoseconds(h);
    if (!anchored) {
        anchored = true;
        anchor = now;
        vanchor = vt;
        return;
    }
    int64_t ahead = int64_t(vt - vanchor) - duration_cast<nanoseconds>(now - anchor).count();
    if (ahead < -200000000) {
        anchor = now;
        vanchor = vt;
    } else if (ahead > 1000000) {
        std::this_thread::sleep_for(nanoseconds(ahead));
    }
}

void DropStale() {
    while (!g_sleepers.empty()) {
        const Sleeper& s = g_sleepers.begin()->second;
        if (s.t->sched_state == kBlocked && s.t->sched_block == s.block) return;
        g_sleepers.erase(g_sleepers.begin());
    }
}

uint64_t NextWhen() {
    DropStale();
    uint64_t w = UINT64_MAX;
    if (!g_sleepers.empty()) w = g_sleepers.begin()->first.first;
    if (!g_events.empty()) w = std::min(w, g_events.begin()->first.first);
    return w;
}

// the earliest sleeper or event happens, virtual time moving up to it; false when nothing is scheduled
bool AdvanceOne(std::unique_lock<std::mutex>& l) {
    uint64_t when = NextWhen();
    if (when == UINT64_MAX) return false;
    if (when > g_now) g_now = when;
    uint64_t now = g_now;
    bool sleeper = !g_sleepers.empty() && g_sleepers.begin()->first.first == when &&
                   (g_events.empty() || g_sleepers.begin()->first <= g_events.begin()->first);
    l.unlock();
    Pace(now);
    SetGuestClocks(now);
    l.lock();
    if (sleeper) {
        DropStale();
        if (!g_sleepers.empty() && g_sleepers.begin()->first.first <= g_now) {
            g_n_sleeps++;
            Thread* t = g_sleepers.begin()->second.t;
            g_sleepers.erase(g_sleepers.begin());
            t->sched_state = kReady;
            g_ready.push_back(t);
        }
    } else if (!g_events.empty()) {
        g_n_events++;
        auto fn = std::move(g_events.begin()->second);
        g_events.erase(g_events.begin());
        Thread* t = Current();
        if (t) t->sched_where = "running a device event";
        l.unlock();
        fn();
        l.lock();
        if (t) t->sched_where = "after a device event";
    }
    g_progress++;
    return true;
}

// nobody has the turn: the first ready thread takes it
void Kick() {
    if (g_owner || g_ready.empty()) return;
    Thread* n = g_ready.front();
    g_ready.pop_front();
    n->sched_state = kRunning;
    n->sched_go = true;
    g_owner = n;
    n->sched_cv.notify_one();
}

// self (ready, blocked or done) hands the turn to the next ready thread, moving time on until there is one, then
// waits for its own next turn unless it is done
void RunNext(std::unique_lock<std::mutex>& l, Thread* self) {
    // self keeps the turn while it finds the next thread: a device event readying one must not hand it out meanwhile
    g_owner = self;
    for (;;) {
        if (!g_ready.empty()) {
            Thread* n = g_ready.front();
            g_ready.pop_front();
            n->sched_state = kRunning;
            g_owner = n;
            g_progress++;
            if (n == self) return;
            g_n_switch++;
            n->sched_go = true;
            n->sched_cv.notify_one();
            break;
        }
        if (!AdvanceOne(l)) {  // nothing will happen: a host signal (Ready) restarts things
            g_owner = nullptr;
            break;
        }
    }
    if (self->sched_state == kDone) return;
    self->sched_where = "waiting for its turn";
    self->sched_cv.wait(l, [&] { return self->sched_go; });
    self->sched_go = false;
    self->sched_where = "has its turn";
}

Thread* Me() {
    Thread* t = Current();
    return t && t->sched_admitted ? t : nullptr;
}

void Watchdog() {
    uint64_t last = 0, vlast = 0;
    int stalled = 0;
    static const bool stats = std::getenv("HR_DET_STATS") != nullptr;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (stats) {
            uint64_t v = g_now.load();
            LOGR("sched: virtual %.3f s (+%.0f ms), %llu reads, %llu switches, %llu slices, %llu events, %llu wakes, %zu ready",
                 v / 1e9, (v - vlast) / 1e6, (unsigned long long)g_n_reads.exchange(0),
                 (unsigned long long)g_n_switch.exchange(0), (unsigned long long)g_n_slices.exchange(0),
                 (unsigned long long)g_n_events.exchange(0), (unsigned long long)g_n_sleeps.exchange(0), g_ready.size());
            LOGR("sched:   frame %u, %llu SetTimer, %llu fired, %llu stale, %llu DPCs", det::Frame(),
                 (unsigned long long)g_stat_settimer.exchange(0), (unsigned long long)g_stat_fire.exchange(0),
                 (unsigned long long)g_stat_stale.exchange(0), (unsigned long long)g_stat_dpc.exchange(0));
            LOGR("sched:   waits: %llu satisfied, %llu apc, %llu polls, %llu blocks, %llu block returned at once",
                 (unsigned long long)g_stat_wsat.exchange(0), (unsigned long long)g_stat_wapc.exchange(0),
                 (unsigned long long)g_stat_wpoll.exchange(0), (unsigned long long)g_stat_wblock.exchange(0),
                 (unsigned long long)g_stat_wspur.exchange(0));
            vlast = v;
            std::lock_guard<std::mutex> lock(g_m);
            for (const ThreadRef& t : Threads())
                LOGR("sched:   thread %X state %d %s, guest esp %08X ret %08X", t->id, t->sched_state, t->sched_where,
                     t->ctx ? t->ctx->esp : 0, t->ctx ? R32(t->ctx->esp) : 0);
        }
        uint64_t p = g_progress.load();
        if (p != last) {
            last = p;
            stalled = 0;
            continue;
        }
        if (++stalled != 3) continue;
        std::lock_guard<std::mutex> lock(g_m);
        for (const ThreadRef& t : Threads())
            LOGR("sched:   thread %X state %d %s", t->id, t->sched_state, t->sched_where);
        LOGR("sched:   %zu ready, %zu sleeping, %zu events, next %.3f s", g_ready.size(), g_sleepers.size(),
             g_events.size(), g_events.empty() ? 0.0 : g_events.begin()->first.first / 1e9);
        if (g_owner) {
            LOGR("sched: thread %X has run 3 s without waiting or reading the clock, virtual %.3f s", g_owner->id,
                 g_now / 1e9);
            if (g_owner->ctx) LogGuestStack(*g_owner->ctx, 24);
        } else {
            LOGR("sched: no thread can run and nothing is scheduled, virtual %.3f s, %zu sleeping", g_now / 1e9,
                 g_sleepers.size());
        }
    }
}

}  // namespace

bool On() {
    static const bool on = [] {
        bool e = det::Enabled();
        if (e) std::thread(Watchdog).detach();
        return e;
    }();
    return on;
}

uint64_t Now() { return g_now.load(); }

uint64_t ReadClock() {
    Thread* self = Me();
    uint64_t v;
    {
        std::lock_guard<std::mutex> lock(g_m);
        g_now += 1000;
        v = g_now;
        g_progress++;
        g_n_reads++;
        if (!self || self != g_owner || ++g_reads % kSlice) return v;
    }
    // a slice: what has come due runs, then the ready threads before this one (not at dispatch level, where the
    // console switches no threads)
    if (GetIrql() >= 2) return v;
    SetGuestClocks(v);
    g_n_slices++;
    std::unique_lock<std::mutex> l(g_m);
    while (NextWhen() <= g_now) AdvanceOne(l);
    // a thousand reads with nobody else to run: a wait on the clock (the movie player's, between its frames). The
    // next timed event happens now, as when every thread waits; at 1 us a read a slow PC's spin let virtual time, and
    // the movie, run at half speed
    if (g_ready.empty()) {
        g_owner = self;
        AdvanceOne(l);
    }
    if (!g_ready.empty()) {
        self->sched_state = kReady;
        g_ready.push_back(self);
        RunNext(l, self);
    }
    return v;
}

void Advance(uint64_t ns) {
    std::lock_guard<std::mutex> lock(g_m);
    g_now += ns;
}

int64_t Deadline(int64_t due) {
    int64_t now = int64_t(Now());
    if (due < 0) return now + (-due) * 100;
    if (due == 0) return now;
    int64_t rel = due - Now100ns();
    return now + std::max<int64_t>(rel, 0) * 100;
}

void Admit(Thread& t) {
    std::lock_guard<std::mutex> lock(g_m);
    if (t.sched_admitted) return;
    t.sched_admitted = true;
    t.sched_state = kReady;
    g_ready.push_back(&t);
    Kick();
}

void FirstTurn() {
    Thread* self = Current();
    if (!self) return;
    std::unique_lock<std::mutex> l(g_m);
    if (!self->sched_admitted) {
        self->sched_admitted = true;
        self->sched_state = kReady;
        g_ready.push_back(self);
    }
    Kick();
    self->sched_cv.wait(l, [&] { return self->sched_go; });
    self->sched_go = false;
}

void Leave() {
    Thread* self = Me();
    if (!self) return;
    std::unique_lock<std::mutex> l(g_m);
    self->sched_state = kDone;
    if (g_owner == self) RunNext(l, self);
}

void PrepareBlock() {
    Thread* self = Me();
    if (!self) return;
    std::lock_guard<std::mutex> lock(g_m);
    self->sched_state = kBlocked;
    self->sched_block++;
}

void Block(uint64_t deadline) {
    Thread* self = Me();
    if (!self) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return;
    }
    std::unique_lock<std::mutex> l(g_m);
    if (self->sched_state == kReady) {  // readied since PrepareBlock
        g_stat_wspur++;
        std::erase(g_ready, self);
        self->sched_state = kRunning;
        return;
    }
    if (self->sched_state != kBlocked) return;
    if (deadline) {
        if (deadline <= g_now) {
            g_stat_wspur++;
            self->sched_state = kRunning;
            return;
        }
        g_sleepers.insert({{deadline, g_seq++}, {self, self->sched_block}});
    }
    RunNext(l, self);
}

void Ready(Thread* t) {
    if (!t) return;
    std::lock_guard<std::mutex> lock(g_m);
    if (t->sched_state != kBlocked) return;
    t->sched_state = kReady;
    g_ready.push_back(t);
    Kick();
}

void Hold(uint64_t ns) { g_hold += int64_t(ns); }

void Yield() {
    Thread* self = Me();
    if (!self) {
        std::this_thread::yield();
        return;
    }
    std::unique_lock<std::mutex> l(g_m);
    g_progress++;
    while (NextWhen() <= g_now) AdvanceOne(l);
    // nobody to yield to: a thread spinning on yields until something happens comes to the same as the next timed
    // event happening now, and with no time moving it would spin for ever
    if (g_ready.empty()) {
        g_owner = self;
        AdvanceOne(l);
    }
    if (g_ready.empty()) return;
    self->sched_state = kReady;
    g_ready.push_back(self);
    RunNext(l, self);
}

void SleepUntil(uint64_t deadline) {
    PrepareBlock();
    Block(std::max<uint64_t>(deadline, 1));
}

void At(uint64_t when, std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(g_m);
    g_events.insert({{when, g_seq++}, std::move(fn)});
}

}  // namespace kernel::sched
