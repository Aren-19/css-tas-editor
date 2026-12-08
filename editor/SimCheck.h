#pragma once
// Sim check (milestone 2): does the editor's simulator, which runs the game's own movement
// code (IGameMovement::ProcessMovement in client.dll), give exactly what the game gives?
//
// Record a stretch of play, then Re-simulate runs two checks:
//
//   Client: rewind the player's movement fields to the start of the recording and run all
//   recorded ticks in one go, each tick fed the simulated position and velocity of the
//   tick before, and compare every tick with what your client predicted.
//
//   Server: the server sends back your real position and velocity every update. Start
//   from one of those, run the recorded inputs with nothing taken from the recording but
//   the inputs, and compare against every later server update. Run twice: once as your
//   client predicts (its 250 speed cap, set by the weapon), and once with the server's
//   speed cap (shavit's runspeed, which reaches the client as m_flClientMaxSpeed).
//
// Simulated ticks run inside the ProcessMovement hook, right after a real tick, where the
// game has already set up what the movement code needs (move helper, frame time, current
// command). They get a copy of the move data and run with the first-run flag cleared, so
// they play no sounds; the player is put back exactly afterwards. Only the first run of
// each command is recorded (prediction re-runs commands; the first run happens in order).
// Results go to %LOCALAPPDATA%\MMR1\tas_simcheck.log.
//
// main.cpp includes this after SimProbe.h and points g_OnServerState at OnServerState.

#include <cstdint>
#include <cstring>
#include <vector>
#include <string>
#include <atomic>
#include <algorithm>

namespace tl { static void DrawUi(); }

namespace simcheck {

// CMoveData, x64 client (SDK order, measured by the sim probe).
enum : int {
    MV_FLAGS          = 0x00,   // bit 0: first run of this command
    MV_BUTTONS        = 0x24,
    MV_FORWARD        = 0x2C,
    MV_SIDE           = 0x34,
    MV_MAXSPEED       = 0x3C,   // from the player (weapon speed on the client)
    MV_CLIENTMAXSPEED = 0x40,   // the networked m_flMaxspeed (shavit's runspeed)
    MV_VELOCITY       = 0x44,
    MV_ORIGIN         = 0x9C,
    MV_END            = 0xA8,
};
// Simulated ticks get a big move data buffer, pre-filled with what follows the game's own
// move data: with a 0x200 buffer, something after it got wiped every simulated tick.
static const int MV_BUF = 0x2000;
static const int PL_MAX = 0x4000;
static const int MAX_TICKS = 40000;
static const size_t MAX_EXT = 6000000;

struct Tick {
    uint8_t in[MV_END], out[MV_END];
    int tickBase;       // the command's tick (player's tick base while it ran), -1 if unknown
};
// A player slot that changed between two recorded ticks outside the movement code
// (prediction corrections, weapon speed, the landing slowdown, ...).
struct Ext { uint16_t slot; uint32_t val; };
// What the server sent: the state after the command whose tick is tickBase - 1, so the
// state a recorded tick with this tick base starts from.
struct ServerState { int ack; int tickBase; float pos[3], vel[3]; int flags; };

enum Req { REQ_NONE, REQ_START, REQ_STOP, REQ_RESIM };
static std::atomic<int> g_Req{ REQ_NONE };
static bool g_Rec = false;

static uint8_t g_MvPre[MV_BUF];             // the game's move data region before the current real tick
static std::vector<Tick>        g_Ticks;
static std::vector<ServerState> g_Server;
static std::vector<uint8_t>     g_PlStart;  // player before the first recorded tick
static void*                    g_PlStartPtr = nullptr;
static std::vector<uint8_t>     g_Touched;  // per 4-byte player slot: movement wrote it while recording
static std::vector<Ext>         g_Ext;
static std::vector<uint32_t>    g_ExtStart; // per tick: first entry in g_Ext
static std::vector<int>         g_ExtCount; // per player slot: ticks it changed outside movement
static uint8_t g_LastP1[PL_MAX];            // player after the last recorded tick
static int g_Breaks = 0;                    // recorded ticks that don't start where the last one ended

static char g_RecStatus[200] = "not recording";
static char g_ResultClient[200] = "";
static char g_ResultServer[3][200] = { "", "", "" };
static char g_ResultStep[200] = "";
struct ServerState;
// The timeline (Timeline.h) takes a checked recording from here.
static void (*g_OnChecked)(void* self, void* player, int span, int i0, const ServerState& s0, const uint8_t* pAtI0) = nullptr;

static int NetvarOffset(const char* name) {
    for (const simprobe::NamedOff& n : simprobe::g_Names) if (strcmp(n.name, name) == 0) return n.off;
    return -1;
}

static int PlayerSpan(void* player) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(player, &mbi, sizeof(mbi))) return 0;
    const uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    return (int)(std::min)((uintptr_t)PL_MAX, end - (uintptr_t)player) & ~3;
}

static int CopyMoveData(uint8_t* dst, const void* src) {
    static const int sizes[] = { MV_BUF, 0x1000, 0x800, 0x400, 0x200 };
    for (int n : sizes) if (simprobe::SafeCopy(dst, src, n)) { if (n < MV_BUF) memset(dst + n, 0, MV_BUF - n); return n; }
    return 0;
}

static bool SafeWrite4(void* dst, const void* src) {
    __try { memcpy(dst, src, 4); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool CallMove(void* self, void* player, void* mv) {
    __try { simprobe::oProcessMovement(self, player, mv); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Puts back every 4-byte slot of the player that differs from ref; untouched fields are
// never rewritten.
static int RestoreTo(void* player, const uint8_t* ref, int span) {
    static uint8_t cur[PL_MAX];
    if (!simprobe::SafeCopy(cur, player, span)) return -1;
    int n = 0;
    for (int o = 0; o < span; o += 4)
        if (memcmp(cur + o, ref + o, 4) != 0) { SafeWrite4((uint8_t*)player + o, ref + o); ++n; }
    return n;
}

static bool Vec3Equal(const void* a, const void* b) { return memcmp(a, b, 12) == 0; }
static float F(const uint8_t* p, int off) { float f; memcpy(&f, p + off, 4); return f; }
static float MaxAbsDiff(const float* a, const float* b) {
    float m = 0;
    for (int k = 0; k < 3; ++k) m = (std::max)(m, fabsf(a[k] - b[k]));
    return m;
}

static void ApplyExt(void* player, int i, bool skipMovementFields) {
    const uint32_t e0 = g_ExtStart[i], e1 = i + 1 < (int)g_ExtStart.size() ? g_ExtStart[i + 1] : (uint32_t)g_Ext.size();
    for (uint32_t e = e0; e < e1; ++e)
        if (!skipMovementFields || !g_Touched[g_Ext[e].slot])
            SafeWrite4((uint8_t*)player + g_Ext[e].slot * 4, &g_Ext[e].val);
}

static void WriteLog(const std::string& body) {
    if (g_StoreRoot.empty()) return;
    FILE* f = nullptr;
    if (fopen_s(&f, (g_StoreRoot + "\\tas_simcheck.log").c_str(), "w") != 0 || !f) return;
    fputs(body.c_str(), f);
    fclose(f);
}

// Server rules the movement code doesn't know about (server plugins):
//   RULE_SPEED: shavit's runspeed is the speed cap. Done with no active weapon (so the
//     player's max speed is the networked runspeed) and the move data's cap set to it.
//   RULE_STAMINA: stamina is 0 at the start of every tick (shavit's easybhop).
enum { RULE_SPEED = 1, RULE_STAMINA = 2 };
static const int VARIANTS = 3;
static const int g_VariantRules[VARIANTS] = { 0, RULE_SPEED, RULE_SPEED | RULE_STAMINA };
static const char* g_VariantName[VARIANTS] = { "client rules", "server speed cap", "server speed cap + stamina reset" };

static void ApplyRules(void* player, int span, uint8_t* m, int rules) {
    if (rules & RULE_SPEED) {
        static const uint32_t noWeapon = 0xFFFFFFFF;
        const int weaponOff = NetvarOffset("m_hActiveWeapon");
        if (weaponOff > 0 && weaponOff + 4 <= span) SafeWrite4((uint8_t*)player + weaponOff, &noWeapon);
        memcpy(m + MV_MAXSPEED, m + MV_CLIENTMAXSPEED, 4);
    }
    if (rules & RULE_STAMINA) {
        static const float zero = 0.0f;
        const int staminaOff = NetvarOffset("m_flStamina");
        if (staminaOff > 0 && staminaOff + 4 <= span) SafeWrite4((uint8_t*)player + staminaOff, &zero);
    }
}

static const ServerState* ServerAt(int tickBase) {
    auto it = std::lower_bound(g_Server.begin(), g_Server.end(), tickBase,
                               [](const ServerState& s, int tb) { return s.tickBase < tb; });
    return it != g_Server.end() && it->tickBase == tickBase ? &*it : nullptr;
}

// One tick from a server state, with the player otherwise as the client had it, then the
// player is put back, with the given server rules.
static bool StepOnce(void* self, void* player, int span, uint8_t* m, const Tick& t, const ServerState& a,
                     int rules, float pos[3], float vel[3]) {
    static uint8_t pKeep[PL_MAX];
    if (!simprobe::SafeCopy(pKeep, player, span)) return false;
    memcpy(m, t.in, MV_END);
    memcpy(m + MV_END, g_MvPre + MV_END, MV_BUF - MV_END);
    m[MV_FLAGS] &= ~1;
    memcpy(m + MV_ORIGIN, a.pos, 12);
    memcpy(m + MV_VELOCITY, a.vel, 12);
    ApplyRules(player, span, m, rules);
    const bool ran = CallMove(self, player, m);
    memcpy(pos, m + MV_ORIGIN, 12);
    memcpy(vel, m + MV_VELOCITY, 12);
    RestoreTo(player, pKeep, span);
    return ran;
}

struct StepStats { int tested = 0, exact[2] = { 0, 0 }, sameStart = 0, logged = 0; };
// Per recorded tick: the server's state at the start of this tick is one the movement
// code can't produce from the server's state a tick earlier (a teleport, booster or other
// map trigger, which only the server runs). Filled by the step check.
static std::vector<char> g_Trigger;

// Client check. Leaves the player as it was before recorded tick `keepAt` in pKeep, for
// the server check to start from. Along the way, every tick that has server states before
// and after it is also run once from the server's state (the step check). Returns false if
// a movement call failed.
static bool ClientCheck(void* self, void* player, int span, uint8_t* m, int keepAt, uint8_t* pKeep,
                        std::string& log, StepStats& st, std::string& stepLog) {
    for (int o = 0; o < span; o += 4)
        if (g_Touched[o / 4] || g_ExtCount[o / 4]) SafeWrite4((uint8_t*)player + o, g_PlStart.data() + o);

    const int n = (int)g_Ticks.size();
    int exact = 0, chained = 0, exactFromStart = 0, logged = 0;
    bool prevExact = false;
    float simPos[3] = {}, simVel[3] = {};
    char line[320];
    for (int i = 0; i < n; ++i) {
        const Tick& t = g_Ticks[i];
        ApplyExt(player, i, false);
        if (i == keepAt) simprobe::SafeCopy(pKeep, player, span);
        if (prevExact || i == 0) {
            // Step check: needs the player exactly as the client had it, so only while the
            // client chain is exact.
            const ServerState* a = ServerAt(t.tickBase);
            const ServerState* b = a ? ServerAt(t.tickBase + 1) : nullptr;
            if (a && b) {
                float p[2][3], v[2][3];
                bool ran = StepOnce(self, player, span, m, t, *a, 0, p[0], v[0]);
                ran = ran && StepOnce(self, player, span, m, t, *a, RULE_SPEED | RULE_STAMINA, p[1], v[1]);
                if (ran) {
                    ++st.tested;
                    const bool same = Vec3Equal(a->pos, t.in + MV_ORIGIN) && Vec3Equal(a->vel, t.in + MV_VELOCITY);
                    if (same) ++st.sameStart;
                    for (int k = 0; k < 2; ++k) if (Vec3Equal(p[k], b->pos) && Vec3Equal(v[k], b->vel)) ++st.exact[k];
                    if (!(Vec3Equal(p[1], b->pos) && Vec3Equal(v[1], b->vel)) && i + 1 < n) g_Trigger[i + 1] = 1;
                    if (!(Vec3Equal(p[1], b->pos) && Vec3Equal(v[1], b->vel)) && st.logged++ < 40) {
                        int btn; memcpy(&btn, t.in + MV_BUTTONS, 4);
                        snprintf(line, sizeof(line),
                                 "  tick %5d: buttons %d fwd %.0f side %.0f, server ground %d->%d, client start %s | off pos %.6g vel %.6g | "
                                 "sim pos %.4f %.4f %.4f vel %.4f %.4f %.4f | server pos %.4f %.4f %.4f vel %.4f %.4f %.4f | client-cap sim vel %.4f %.4f %.4f\n",
                                 i, btn, F(t.in, MV_FORWARD), F(t.in, MV_SIDE), a->flags & 1, b->flags & 1, same ? "same" : "differs",
                                 MaxAbsDiff(p[1], b->pos), MaxAbsDiff(v[1], b->vel),
                                 p[1][0], p[1][1], p[1][2], v[1][0], v[1][1], v[1][2],
                                 b->pos[0], b->pos[1], b->pos[2], b->vel[0], b->vel[1], b->vel[2], v[0][0], v[0][1], v[0][2]);
                        stepLog += line;
                    }
                }
            }
        }
        memcpy(m, t.in, MV_END);
        memcpy(m + MV_END, g_MvPre + MV_END, MV_BUF - MV_END);
        m[MV_FLAGS] &= ~1;
        const bool brk = i > 0 && (!Vec3Equal(t.in + MV_ORIGIN, g_Ticks[i - 1].out + MV_ORIGIN) ||
                                   !Vec3Equal(t.in + MV_VELOCITY, g_Ticks[i - 1].out + MV_VELOCITY));
        if (i > 0 && !brk && prevExact) {
            memcpy(m + MV_ORIGIN, simPos, 12);
            memcpy(m + MV_VELOCITY, simVel, 12);
            ++chained;
        }
        if (!CallMove(self, player, m)) { snprintf(g_ResultClient, sizeof(g_ResultClient), "client: the movement call failed at tick %d", i); return false; }
        memcpy(simPos, m + MV_ORIGIN, 12);
        memcpy(simVel, m + MV_VELOCITY, 12);
        const bool ok = Vec3Equal(simPos, t.out + MV_ORIGIN) && Vec3Equal(simVel, t.out + MV_VELOCITY);
        if (ok) { ++exact; if (exactFromStart == i) exactFromStart = i + 1; }
        else if (logged++ < 50) {
            snprintf(line, sizeof(line), "  tick %5d: sim pos %.4f %.4f %.4f vel %.4f %.4f %.4f | client pos %.4f %.4f %.4f vel %.4f %.4f %.4f\n", i,
                     simPos[0], simPos[1], simPos[2], simVel[0], simVel[1], simVel[2],
                     F(t.out, MV_ORIGIN), F(t.out, MV_ORIGIN + 4), F(t.out, MV_ORIGIN + 8),
                     F(t.out, MV_VELOCITY), F(t.out, MV_VELOCITY + 4), F(t.out, MV_VELOCITY + 8));
            log += line;
        }
        prevExact = ok;
    }
    snprintf(g_ResultClient, sizeof(g_ResultClient), "client: %d/%d ticks exact (%d carried over from the last simulated tick)",
             exact, n, chained);
    return true;
}

// Server check from recorded tick i0, starting at server state s0, with one set of rules.
static void ServerCheck(void* self, void* player, int span, uint8_t* m, int i0, const ServerState& s0,
                        const uint8_t* pAtI0, int variant, std::string& log) {
    const int rules = g_VariantRules[variant];
    const char* name = g_VariantName[variant];
    RestoreTo(player, pAtI0, span);
    const int staminaOff = NetvarOffset("m_flStamina");

    float pos[3], vel[3];
    memcpy(pos, s0.pos, 12);
    memcpy(vel, s0.vel, 12);
    size_t si = 0;
    while (si < g_Server.size() && g_Server[si].tickBase <= s0.tickBase) ++si;

    const int n = (int)g_Ticks.size();
    int compared = 0, exact = 0, exactRun = 0, firstMiss = -1, logged = 0, triggers = 0;
    bool stillExact = true;
    float worstPos = 0, worstVel = 0;
    char line[320];
    snprintf(line, sizeof(line), "\nserver check, %s, from tick %d (tick base %d):\n", name, i0, s0.tickBase);
    log += line;
    for (int i = i0; i < n; ++i) {
        const Tick& t = g_Ticks[i];
        // Compare with the server's state for the start of this tick, if it sent one.
        while (si < g_Server.size() && g_Server[si].tickBase < t.tickBase) ++si;
        if (i > i0 && si < g_Server.size() && g_Server[si].tickBase == t.tickBase) {
            const ServerState& s = g_Server[si];
            if (g_Trigger[i]) {
                // The server moved us in a way movement can't (a map trigger): take its state.
                ++triggers;
                snprintf(line, sizeof(line), "  tick %5d: map trigger (the server moved you to %.4f %.4f %.4f), taking the server's state\n", i, s.pos[0], s.pos[1], s.pos[2]);
                log += line;
                memcpy(pos, s.pos, 12);
                memcpy(vel, s.vel, 12);
                goto run;
            }
            ++compared;
            const bool ok = Vec3Equal(pos, s.pos) && Vec3Equal(vel, s.vel);
            if (ok) { ++exact; if (stillExact) ++exactRun; }
            else {
                const float dp = MaxAbsDiff(pos, s.pos), dv = MaxAbsDiff(vel, s.vel);
                worstPos = (std::max)(worstPos, dp);
                worstVel = (std::max)(worstVel, dv);
                if (firstMiss < 0) firstMiss = i;
                stillExact = false;
            }
            static int missLogged;
            if (compared == 1) missLogged = 0;
            if (ok ? logged++ < 5 : missLogged++ < 25) {
                float stamina = -1;
                if (staminaOff > 0 && staminaOff + 4 <= span) simprobe::SafeCopy(&stamina, (uint8_t*)player + staminaOff, 4);
                snprintf(line, sizeof(line), "  tick %5d stamina %.2f", i, stamina);
                log += line;
                snprintf(line, sizeof(line), " %s: off pos %.6g vel %.6g | sim pos %.4f %.4f %.4f vel %.4f %.4f %.4f | server pos %.4f %.4f %.4f vel %.4f %.4f %.4f\n",
                         ok ? "exact" : "MISS ", MaxAbsDiff(pos, s.pos), MaxAbsDiff(vel, s.vel),
                         pos[0], pos[1], pos[2], vel[0], vel[1], vel[2], s.pos[0], s.pos[1], s.pos[2], s.vel[0], s.vel[1], s.vel[2]);
                log += line;
            }
        }
    run:
        if (i > i0) ApplyExt(player, i, true);   // outside changes, but movement's own fields stay simulated
        memcpy(m, t.in, MV_END);
        memcpy(m + MV_END, g_MvPre + MV_END, MV_BUF - MV_END);
        m[MV_FLAGS] &= ~1;
        memcpy(m + MV_ORIGIN, pos, 12);
        memcpy(m + MV_VELOCITY, vel, 12);
        ApplyRules(player, span, m, rules);
        if (!CallMove(self, player, m)) { snprintf(g_ResultServer[variant], sizeof(g_ResultServer[variant]), "%s: the movement call failed at tick %d", name, i); return; }
        memcpy(pos, m + MV_ORIGIN, 12);
        memcpy(vel, m + MV_VELOCITY, 12);
    }
    if (compared == 0)
        snprintf(g_ResultServer[variant], sizeof(g_ResultServer[variant]), "%s: no server updates to compare with", name);
    else
        snprintf(g_ResultServer[variant], sizeof(g_ResultServer[variant]),
                 "%s: %d/%d server updates exact, exact from the start for %d, %d map triggers; worst miss pos %.4g vel %.4g",
                 name, exact, compared, exactRun, triggers, worstPos, worstVel);
    snprintf(line, sizeof(line), "  %s (first miss at tick %d)\n", g_ResultServer[variant], firstMiss);
    log += line;
}

static void Resim(void* self, void* player, int span) {
    g_ResultClient[0] = g_ResultServer[0][0] = g_ResultServer[1][0] = g_ResultServer[2][0] = g_ResultStep[0] = 0;
    if (g_Ticks.empty() || g_PlStart.empty()) { snprintf(g_ResultClient, sizeof(g_ResultClient), "nothing recorded"); return; }
    if (player != g_PlStartPtr || (int)g_PlStart.size() != span) {
        snprintf(g_ResultClient, sizeof(g_ResultClient), "the player changed since recording (respawn or map change): record again");
        return;
    }
    static uint8_t pNow[PL_MAX], pAtI0[PL_MAX], m[MV_BUF];
    if (!simprobe::SafeCopy(pNow, player, span)) return;

    // The server check starts at the first server update that lines up with a recorded tick.
    int i0 = -1;
    size_t s0 = 0;
    for (size_t s = 0; s < g_Server.size() && i0 < 0; ++s)
        for (int i = 0; i < (int)g_Ticks.size(); ++i)
            if (g_Ticks[i].tickBase == g_Server[s].tickBase) { i0 = i; s0 = s; break; }

    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    std::string clientLog, serverLog, stepLog;
    StepStats st;
    g_Trigger.assign(g_Ticks.size(), 0);
    const bool ok = ClientCheck(self, player, span, m, i0, pAtI0, clientLog, st, stepLog);
    if (st.tested)
        snprintf(g_ResultStep, sizeof(g_ResultStep), "single ticks from a server state: %d/%d exact with server rules, %d/%d with client rules",
                 st.exact[1], st.tested, st.exact[0], st.tested);
    if (ok && i0 >= 0) {
        for (int v = 0; v < VARIANTS; ++v) ServerCheck(self, player, span, m, i0, g_Server[s0], pAtI0, v, serverLog);
    } else if (ok) {
        snprintf(g_ResultServer[0], sizeof(g_ResultServer[0]), "server: no server update lines up with a recorded tick (%d updates)", (int)g_Server.size());
    }
    RestoreTo(player, pNow, span);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    const double ms = 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)fq.QuadPart;

    std::string s = "TAS editor sim check\n\n";
    char line[320];
    snprintf(line, sizeof(line), "recorded %d ticks, %d server updates, %d client corrections in the recording; checks took %.1f ms\n",
             (int)g_Ticks.size(), (int)g_Server.size(), g_Breaks, ms);
    s += line;
    s += g_ResultClient; s += "\n";
    for (int v = 0; v < 3; ++v) if (g_ResultServer[v][0]) { s += g_ResultServer[v]; s += "\n"; }
    if (g_ResultStep[0]) {
        s += g_ResultStep;
        snprintf(line, sizeof(line), " (the client started that tick from the server's exact state %d times)\n", st.sameStart);
        s += line;
    }
    s += "\nsingle-tick misses with server rules (first 40):\n";
    s += stepLog.empty() ? "  none\n" : stepLog;

    // How server updates line up with recorded ticks (first few), to check the tick mapping.
    s += "\nserver updates vs the recording (update tick base -> recorded tick: server pos, vel | client's start of that tick):\n";
    int shown = 0;
    for (size_t k = 0; k < g_Server.size() && shown < 12; ++k) {
        const ServerState& v = g_Server[k];
        for (int i = 0; i < (int)g_Ticks.size(); ++i)
            if (g_Ticks[i].tickBase == v.tickBase) {
                const Tick& t = g_Ticks[i];
                snprintf(line, sizeof(line), "  %d -> %d: %.4f %.4f %.4f, %.4f %.4f %.4f | %.4f %.4f %.4f, %.4f %.4f %.4f (ack %d)\n",
                         v.tickBase, i, v.pos[0], v.pos[1], v.pos[2], v.vel[0], v.vel[1], v.vel[2],
                         F(t.in, MV_ORIGIN), F(t.in, MV_ORIGIN + 4), F(t.in, MV_ORIGIN + 8),
                         F(t.in, MV_VELOCITY), F(t.in, MV_VELOCITY + 4), F(t.in, MV_VELOCITY + 8), v.ack);
                s += line;
                ++shown;
                break;
            }
    }
    s += serverLog;
    s += "\nclient check misses (first 50):\n";
    s += clientLog.empty() ? "  none\n" : clientLog;
    WriteLog(s);
    // The timeline takes it from here (it saves and puts back the player itself).
    if (ok && i0 >= 0 && g_OnChecked) g_OnChecked(self, player, span, i0, g_Server[s0], pAtI0);
}

// From main.cpp's server update observer (game thread): the server's state for us.
static void OnServerState(int ack, const float* pos, const float* vel, int flags) {
    if (!g_Rec || g_Server.size() >= (size_t)MAX_TICKS) return;
    void* player = LocalPlayerEntity();
    const int tbOff = NetvarOffset("m_nTickBase");
    if (!player || tbOff <= 0) return;
    ServerState s{};
    s.ack = ack;
    if (!simprobe::SafeCopy(&s.tickBase, (uint8_t*)player + tbOff, 4)) return;
    memcpy(s.pos, pos, 12);
    memcpy(s.vel, vel, 12);
    s.flags = flags;
    if (!g_Server.empty() && g_Server.back().tickBase == s.tickBase) g_Server.back() = s;
    else g_Server.push_back(s);
}

// The hook's filter: the local player's movement calls come here first.
static bool OnMove(void* self, void* player, void* mv) {
    static bool pendingResim = false;
    switch (g_Req.exchange(REQ_NONE)) {
    case REQ_START:
        g_Ticks.clear(); g_Ticks.reserve(8192);
        g_Server.clear();
        g_PlStart.clear(); g_PlStartPtr = nullptr;
        g_Touched.clear(); g_Breaks = 0;
        g_Ext.clear(); g_ExtStart.clear(); g_ExtCount.clear();
        if (simprobe::g_Names.empty()) simprobe::CollectNames();
        g_Rec = true;
        snprintf(g_RecStatus, sizeof(g_RecStatus), "recording: play normally");
        break;
    case REQ_STOP:
        g_Rec = false;
        snprintf(g_RecStatus, sizeof(g_RecStatus), "recorded %d ticks, %d server updates", (int)g_Ticks.size(), (int)g_Server.size());
        break;
    case REQ_RESIM:
        pendingResim = true;
        if (simprobe::g_Names.empty()) simprobe::CollectNames();
        break;
    }
    const bool first = (*(const uint8_t*)mv & 1) != 0;
    if (!first || (!g_Rec && !pendingResim)) return false;

    const int span = PlayerSpan(player);
    static uint8_t p0[PL_MAX], p1[PL_MAX], m1[MV_END];
    if (span <= 0 || !simprobe::SafeCopy(p0, player, span)) return false;
    if (CopyMoveData(g_MvPre, mv) < 0x200) return false;

    simprobe::oProcessMovement(self, player, mv);   // the real tick, untouched

    if (!simprobe::SafeCopy(p1, player, span) || !simprobe::SafeCopy(m1, mv, MV_END)) return true;

    if (g_Rec) {
        if (g_PlStart.empty()) {
            g_PlStart.assign(p0, p0 + span);
            g_PlStartPtr = player;
            g_Touched.assign(span / 4, 0);
            g_ExtCount.assign(span / 4, 0);
        }
        if (player == g_PlStartPtr && (int)g_PlStart.size() == span && (int)g_Ticks.size() < MAX_TICKS) {
            if (!g_Ticks.empty() && (!Vec3Equal(g_MvPre + MV_ORIGIN, g_Ticks.back().out + MV_ORIGIN) ||
                                     !Vec3Equal(g_MvPre + MV_VELOCITY, g_Ticks.back().out + MV_VELOCITY)))
                ++g_Breaks;
            g_ExtStart.push_back((uint32_t)g_Ext.size());
            if (!g_Ticks.empty())
                for (int o = 0; o < span; o += 4)
                    if (memcmp(p0 + o, g_LastP1 + o, 4) != 0 && g_Ext.size() < MAX_EXT) {
                        Ext e; e.slot = (uint16_t)(o / 4); memcpy(&e.val, p0 + o, 4);
                        g_Ext.push_back(e);
                        ++g_ExtCount[o / 4];
                    }
            memcpy(g_LastP1, p1, span);
            for (int o = 0; o < span; o += 4)
                if (memcmp(p0 + o, p1 + o, 4) != 0) g_Touched[o / 4] = 1;
            Tick t;
            memcpy(t.in, g_MvPre, MV_END);
            memcpy(t.out, m1, MV_END);
            const int tb = NetvarOffset("m_nTickBase");
            t.tickBase = -1;
            if (tb > 0 && tb + 4 <= span) memcpy(&t.tickBase, p0 + tb, 4);
            g_Ticks.push_back(t);
            if (g_Ext.size() >= MAX_EXT) g_Rec = false;
            snprintf(g_RecStatus, sizeof(g_RecStatus), "%s: %d ticks, %d server updates", g_Rec ? "recording" : "stopped (full)",
                     (int)g_Ticks.size(), (int)g_Server.size());
        }
    }
    if (pendingResim) { pendingResim = false; Resim(self, player, span); }
    return true;
}

static void Init() {
    simprobe::g_MoveFilter = &OnMove;
    g_OnServerState = &OnServerState;
}

static void DrawUi() {
    if (!simprobe::oProcessMovement) { ImGui::Text("Movement code not found: %s", simprobe::g_Status); return; }
    ImGui::TextWrapped("Record a bit of play, stop, then open it in the timeline.");
    if (!g_Rec) { if (ImGui::Button("Start recording")) g_Req.store(REQ_START); }
    else if (ImGui::Button("Stop recording")) g_Req.store(REQ_STOP);
    ImGui::SameLine();
    if (ImGui::Button("Open in timeline")) g_Req.store(REQ_RESIM);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", g_RecStatus);
    if (g_ResultClient[0] && ImGui::TreeNode("Sim check details")) {
        ImGui::TextWrapped("%s", g_ResultClient);
        for (int v = 0; v < 3; ++v) if (g_ResultServer[v][0]) ImGui::TextWrapped("%s", g_ResultServer[v]);
        if (g_ResultStep[0]) ImGui::TextWrapped("%s", g_ResultStep);
        ImGui::TextDisabled("Full log: tas_simcheck.log");
        ImGui::TreePop();
    }
    ImGui::Separator();
    tl::DrawUi();
}

}   // namespace simcheck
