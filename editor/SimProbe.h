#pragma once
// Hook on the client's own movement code: IGameMovement::ProcessMovement ("GameMovement001"
// in client.dll, vtable slot 1). The client predicts your movement with the same CS:S code
// the server runs, so calling it is how the editor simulates movement exactly.
//
// Measured on the 64-bit client (milestone 1, the sim probe):
//   - the interface and CMoveData follow the SDK order (offsets in SimCheck.h),
//   - movement keeps position and velocity in the move data and writes only a few dozen
//     player fields: ground entity, flags, duck and jump timers, fall velocity, punch
//     angle, stamina, collision bounds.
//
// The hook calls the original untouched unless g_MoveFilter (the sim check) takes the call.
// main.cpp includes this after its own globals (LocalPlayerEntity, the recv-table walker)
// and calls Init from MainThread before MH_EnableHook.

#include <cstdint>
#include <cstring>
#include <vector>

namespace simprobe {

static void* g_pGameMovement = nullptr;
typedef void(__fastcall* ProcessMovementFn)(void* self, void* player, void* mv);
static ProcessMovementFn oProcessMovement = nullptr;
static char g_Status[160] = "not started";

// Gets the local player's movement calls first and calls the original itself. Returns
// false to let the hook call the original.
static bool (*g_MoveFilter)(void* self, void* player, void* mv) = nullptr;

static bool SafeCopy(void* dst, const void* src, int n) {
    __try { memcpy(dst, src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// CCSPlayer netvars, by name.
struct NamedOff { const char* name; int off; };
static std::vector<NamedOff> g_Names;

static void CollectNames() {
    static const char* names[] = {
        "m_vecOrigin", "m_vecVelocity[0]", "m_fFlags", "m_hGroundEntity", "m_vecBaseVelocity",
        "m_vecViewOffset[0]", "m_flFallVelocity", "m_bDucked", "m_bDucking", "m_flDucktime",
        "m_flJumpTime", "m_bInDuckJump", "m_flStamina", "m_flVelocityModifier", "m_nWaterLevel",
        "m_flMaxspeed", "m_flFriction", "m_vecPunchAngle", "m_vecPunchAngleVel", "m_nTickBase",
        "m_flLaggedMovementValue", "m_flStepSize", "m_vecMins", "m_vecMaxs", "m_hActiveWeapon",
    };
    g_Names.clear();
    if (!g_pBaseClient) return;
    __try {
        typedef ClientClass* (__thiscall* GetAllClassesFn)(void*);
        ClientClass* cc = (*(GetAllClassesFn**)g_pBaseClient)[8](g_pBaseClient);
        for (int guard = 0; cc && guard < 1024; cc = cc->m_pNext, guard++) {
            if (!cc->m_pNetworkName || strcmp(cc->m_pNetworkName, "CCSPlayer") != 0) continue;
            for (const char* n : names) {
                const int off = FindPropOffset(cc->m_pRecvTable, n);
                if (off > 0) g_Names.push_back(NamedOff{ n, off });
            }
            break;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void __fastcall Hooked_ProcessMovement(void* self, void* player, void* mv) {
    if (g_MoveFilter && mv && player == LocalPlayerEntity() && g_MoveFilter(self, player, mv)) return;
    oProcessMovement(self, player, mv);
}

static void Init(void* clientFactoryFn) {
    typedef void* (*CreateInterfaceFn)(const char* pName, int* pReturnCode);
    CreateInterfaceFn factory = (CreateInterfaceFn)clientFactoryFn;
    if (!factory) return;
    g_pGameMovement = factory("GameMovement001", nullptr);
    if (!g_pGameMovement) { snprintf(g_Status, sizeof(g_Status), "GameMovement001 not found in client.dll"); return; }
    void** vt = *(void***)g_pGameMovement;
    MH_CreateHook(vt[1], &Hooked_ProcessMovement, reinterpret_cast<LPVOID*>(&oProcessMovement));
    snprintf(g_Status, sizeof(g_Status), "ready");
}

}   // namespace simprobe
