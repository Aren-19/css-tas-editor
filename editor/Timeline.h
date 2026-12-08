#pragma once
// Timeline (milestone 3): a recording opened as an editor run, shown in the world and
// scrubbed with a slider.
//
// A run is the server's state at its first tick, the player's movement fields at that
// point, and each tick's move data (the inputs). Every position the timeline shows comes
// from simulating that with the game's movement code and the server rules (SimCheck.h),
// not from the recording. Map triggers the recording went through are kept as "the
// server put you here" events, since only the server runs them.
//
// The run and the simulation live on the game thread (the movement hook); the drawing and
// the UI read a finished Timeline through a shared pointer.

#include <memory>
#include <mutex>
#include <array>

namespace tl {

using namespace simcheck;

struct State { float pos[3], vel[3]; bool ground, ducked; };
struct Node { int tick; bool jump; };   // jump: first tick in the air; otherwise the landing tick

struct Timeline {
    std::vector<State> st;      // st[i]: start of tick i; st[n]: after the last tick
    std::vector<int>   buttons;
    std::vector<float> fwd, side;
    std::vector<char>  trigger; // the server moved you at the start of this tick
    std::vector<Node>  nodes;
    float tickInterval = 0.01f;
    int serverCompared = 0, serverExact = 0;
    void* player = nullptr;
};

struct Run {
    std::vector<std::array<uint8_t, MV_END>> mv;
    std::vector<int> tickBase;
    std::vector<uint8_t> startPlayer, mask;   // mask: per 4-byte slot, set it from startPlayer
    float pos[3] = {}, vel[3] = {};
    std::vector<std::pair<int, ServerState>> triggers;
    void* player = nullptr;
};

static Run g_Run;                               // game thread
static std::mutex g_Mx;
static std::shared_ptr<const Timeline> g_Tl;    // guarded by g_Mx
static char g_Status[200] = "";

static std::shared_ptr<const Timeline> Get() { std::lock_guard<std::mutex> l(g_Mx); return g_Tl; }

// UI state, render thread.
static float g_Tick = 0.0f;
static bool  g_Play = false;
static int   g_SpeedIdx = 2;
static bool  g_ShowRoute = true;
static const float kSpeeds[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f };
static const char* kSpeedNames[] = { "0.1x", "0.25x", "0.5x", "1x", "2x" };

static void Simulate(void* self, void* player, int span) {
    Run& r = g_Run;
    if (r.mv.empty()) return;
    if (player != r.player || (int)r.startPlayer.size() != span) {
        snprintf(g_Status, sizeof(g_Status), "can't simulate: the player changed since recording");
        return;
    }
    auto t = std::make_shared<Timeline>();
    const int n = (int)r.mv.size();
    t->st.reserve(n + 1);
    t->buttons.resize(n); t->fwd.resize(n); t->side.resize(n); t->trigger.assign(n + 1, 0);
    t->player = player;
    t->tickInterval = TickInterval();

    static uint8_t pNow[PL_MAX], m[MV_BUF];
    if (!simprobe::SafeCopy(pNow, player, span)) return;
    for (int o = 0; o < span; o += 4)
        if (r.mask[o / 4]) SafeWrite4((uint8_t*)player + o, r.startPlayer.data() + o);

    const int flagsOff = NetvarOffset("m_fFlags");
    auto readFlags = [&]() {
        int fl = 0;
        if (flagsOff > 0 && flagsOff + 4 <= span) simprobe::SafeCopy(&fl, (uint8_t*)player + flagsOff, 4);
        return fl;
    };
    float pos[3], vel[3];
    memcpy(pos, r.pos, 12);
    memcpy(vel, r.vel, 12);
    size_t trig = 0;
    bool failed = false;
    for (int i = 0; i < n; ++i) {
        if (trig < r.triggers.size() && r.triggers[trig].first == i) {
            memcpy(pos, r.triggers[trig].second.pos, 12);
            memcpy(vel, r.triggers[trig].second.vel, 12);
            t->trigger[i] = 1;
            ++trig;
        }
        const int fl = readFlags();
        State s;
        memcpy(s.pos, pos, 12); memcpy(s.vel, vel, 12);
        s.ground = (fl & 1) != 0; s.ducked = (fl & 2) != 0;
        t->st.push_back(s);

        const uint8_t* in = r.mv[i].data();
        memcpy(&t->buttons[i], in + MV_BUTTONS, 4);
        memcpy(&t->fwd[i], in + MV_FORWARD, 4);
        memcpy(&t->side[i], in + MV_SIDE, 4);

        memcpy(m, in, MV_END);
        memcpy(m + MV_END, g_MvPre + MV_END, MV_BUF - MV_END);
        m[MV_FLAGS] &= ~1;
        memcpy(m + MV_ORIGIN, pos, 12);
        memcpy(m + MV_VELOCITY, vel, 12);
        ApplyRules(player, span, m, RULE_SPEED | RULE_STAMINA);
        if (!CallMove(self, player, m)) { failed = true; break; }
        memcpy(pos, m + MV_ORIGIN, 12);
        memcpy(vel, m + MV_VELOCITY, 12);
    }
    if (!failed) {
        const int fl = readFlags();
        State s;
        memcpy(s.pos, pos, 12); memcpy(s.vel, vel, 12);
        s.ground = (fl & 1) != 0; s.ducked = (fl & 2) != 0;
        t->st.push_back(s);
    }
    RestoreTo(player, pNow, span);
    if (failed) { snprintf(g_Status, sizeof(g_Status), "the movement call failed at tick %d", (int)t->st.size() - 1); return; }

    for (int i = 1; i <= n; ++i) {
        if (t->trigger[i]) continue;
        if (t->st[i - 1].ground && !t->st[i].ground) t->nodes.push_back(Node{ i, true });
        else if (!t->st[i - 1].ground && t->st[i].ground) t->nodes.push_back(Node{ i, false });
    }
    // How the timeline compares with what the server really did.
    for (int i = 1; i < n; ++i) {
        if (t->trigger[i]) continue;
        const ServerState* s = ServerAt(r.tickBase[i]);
        if (!s) continue;
        ++t->serverCompared;
        if (Vec3Equal(t->st[i].pos, s->pos) && Vec3Equal(t->st[i].vel, s->vel)) ++t->serverExact;
    }
    int jumps = 0;
    for (const Node& nd : t->nodes) jumps += nd.jump;
    snprintf(g_Status, sizeof(g_Status), "%d ticks, %d jumps, %d map triggers; matches the server on %d/%d ticks",
             n, jumps, (int)r.triggers.size(), t->serverExact, t->serverCompared);
    if (!g_StoreRoot.empty()) {
        FILE* f = nullptr;
        if (fopen_s(&f, (g_StoreRoot + "\\tas_simcheck.log").c_str(), "a") == 0 && f) {
            fprintf(f, "\ntimeline: %s\n", g_Status);
            fclose(f);
        }
    }
    std::lock_guard<std::mutex> l(g_Mx);
    g_Tl = t;
}

// Called by the sim check once it has checked a recording: turn it into a run from tick
// i0 (the first tick the server sent a state for) and simulate it.
static void OnChecked(void* self, void* player, int span, int i0, const ServerState& s0, const uint8_t* pAtI0) {
    Run r;
    const int n = (int)g_Ticks.size();
    for (int i = i0; i < n; ++i) {
        std::array<uint8_t, MV_END> a;
        memcpy(a.data(), g_Ticks[i].in, MV_END);
        r.mv.push_back(a);
        r.tickBase.push_back(g_Ticks[i].tickBase);
        if (i > i0 && i < (int)g_Trigger.size() && g_Trigger[i])
            if (const ServerState* s = ServerAt(g_Ticks[i].tickBase))
                r.triggers.push_back(std::make_pair(i - i0, *s));
    }
    r.startPlayer.assign(pAtI0, pAtI0 + span);
    r.mask.assign(span / 4, 0);
    for (int k = 0; k < span / 4; ++k) r.mask[k] = (g_Touched[k] || g_ExtCount[k]) ? 1 : 0;
    memcpy(r.pos, s0.pos, 12);
    memcpy(r.vel, s0.vel, 12);
    r.player = player;
    g_Run = std::move(r);
    Simulate(self, player, span);
    g_Tick = 0.0f;
    g_Play = false;
}

static void Init() { simcheck::g_OnChecked = &OnChecked; }

// ---- drawing (render thread) ----

static void WireBox(ImDrawList* dl, const float p[3], float h, ImU32 col) {
    float c[8][3];
    for (int k = 0; k < 8; ++k) {
        c[k][0] = p[0] + ((k & 1) ? 16.0f : -16.0f);
        c[k][1] = p[1] + ((k & 2) ? 16.0f : -16.0f);
        c[k][2] = p[2] + ((k & 4) ? h : 0.0f);
    }
    static const int e[12][2] = { {0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7} };
    for (auto& ed : e) WorldLine(dl, c[ed[0]], c[ed[1]], col, 2.0f);
}

static void DrawWorld() {
    const auto t = Get();
    if (!t || t->st.size() < 2) return;
    if (g_Play) {   // here rather than in the UI, so it keeps playing with the menu closed
        const float n = (float)(t->st.size() - 1);
        g_Tick += ImGui::GetIO().DeltaTime / t->tickInterval * kSpeeds[g_SpeedIdx];
        if (g_Tick >= n) { g_Tick = n; g_Play = false; }
    }
    if (LocalPlayerEntity() != t->player) return;
    if (!ReadViewMatrix()) return;
    if (g_W2SState == 0) { CheckViewMatrix(); return; }
    if (g_W2SState < 0) return;

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const int n = (int)t->st.size() - 1;
    const int cur = (std::max)(0, (std::min)(n, (int)g_Tick));
    if (g_ShowRoute) {
        for (int i = 1; i <= n; ++i) {
            if (t->trigger[i]) continue;
            const State& a = t->st[i - 1];
            const State& b = t->st[i];
            const bool past = i <= cur;
            const ImU32 col = b.ground ? (past ? IM_COL32(120, 200, 255, 230) : IM_COL32(120, 200, 255, 90))
                                       : (past ? IM_COL32(255, 255, 255, 230) : IM_COL32(255, 255, 255, 90));
            WorldLine(dl, a.pos, b.pos, col, 2.0f);
        }
        for (const Node& nd : t->nodes)
            WorldDot(dl, t->st[nd.tick].pos, nd.jump ? IM_COL32(90, 230, 110, 255) : IM_COL32(255, 160, 60, 255), 4.0f);
    }
    const State& s = t->st[cur];
    WireBox(dl, s.pos, s.ducked ? 54.0f : 72.0f, IM_COL32(255, 230, 90, 255));
    const float mid[3] = { s.pos[0], s.pos[1], s.pos[2] + 36.0f };
    const float tip[3] = { mid[0] + s.vel[0] * 0.1f, mid[1] + s.vel[1] * 0.1f, mid[2] + s.vel[2] * 0.1f };
    WorldLine(dl, mid, tip, IM_COL32(255, 230, 90, 255), 2.0f);
}

// ---- UI (render thread) ----

static void DrawUi() {
    const auto t = Get();
    if (g_Status[0]) ImGui::TextWrapped("%s", g_Status);
    if (!t || t->st.size() < 2) {
        ImGui::TextDisabled("Record something, then open it in the timeline.");
        return;
    }
    const int n = (int)t->st.size() - 1;
    int cur = (std::max)(0, (std::min)(n, (int)g_Tick));

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderInt("##tick", &cur, 0, n, "tick %d")) { g_Tick = (float)cur; g_Play = false; }

    auto prevNode = [&]() { int r = 0; for (const Node& nd : t->nodes) if (nd.tick < cur) r = nd.tick; return r; };
    auto nextNode = [&]() { for (const Node& nd : t->nodes) if (nd.tick > cur) return nd.tick; return n; };
    if (ImGui::Button("|<")) { cur = 0; g_Play = false; }
    ImGui::SameLine();
    if (ImGui::Button("<< node")) { cur = prevNode(); g_Play = false; }
    ImGui::SameLine();
    ImGui::PushButtonRepeat(true);
    if (ImGui::Button(" < ")) { cur = (std::max)(0, cur - 1); g_Play = false; }
    ImGui::SameLine();
    if (ImGui::Button(g_Play ? "Pause" : "Play")) { if (!g_Play && cur >= n) cur = 0; g_Play = !g_Play; }
    ImGui::SameLine();
    if (ImGui::Button(" > ")) { cur = (std::min)(n, cur + 1); g_Play = false; }
    ImGui::PopButtonRepeat();
    ImGui::SameLine();
    if (ImGui::Button("node >>")) { cur = nextNode(); g_Play = false; }
    ImGui::SameLine();
    if (ImGui::Button(">|")) { cur = n; g_Play = false; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::Combo("##speed", &g_SpeedIdx, kSpeedNames, IM_ARRAYSIZE(kSpeedNames));
    if (!g_Play) g_Tick = (float)cur;

    const State& s = t->st[cur];
    char keys[48] = "";
    if (cur < n) {
        const float f = t->fwd[cur], sd = t->side[cur];
        const int b = t->buttons[cur];
        snprintf(keys, sizeof(keys), "%s%s%s%s%s%s", f > 0 ? "W " : "", f < 0 ? "S " : "", sd < 0 ? "A " : "", sd > 0 ? "D " : "",
                 (b & IN_JUMP) ? "jump " : "", (b & IN_DUCK) ? "duck" : "");
    }
    ImGui::Text("%.2fs   %.1f u/s   %s%s   keys: %s", cur * t->tickInterval, sqrtf(s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1]),
                s.ground ? "ground" : "air", s.ducked ? ", ducked" : "", keys[0] ? keys : "-");
    ImGui::TextDisabled("pos %.2f %.2f %.2f   vel %.2f %.2f %.2f", s.pos[0], s.pos[1], s.pos[2], s.vel[0], s.vel[1], s.vel[2]);
    ImGui::Checkbox("Show route", &g_ShowRoute);
    ImGui::SameLine();
    ImGui::TextDisabled("green: jump  orange: landing  -  fly around with noclip");
}

}   // namespace tl
