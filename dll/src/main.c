// ArmorGlow.dll - entry point, settings, log and the server packet.
//
// Loaded by l2.exe through its import table (tools/add_import.py). Settings: system/ArmorGlow.ini.
//
// Server packet (ExArmorGlow): 0xFE, H sub-id, D tag "AGLW", C type, then
//   type 0 (tiers):  C count, count x { D minEnchant, D colorMax (RGBA), D colorMin (RGBA),
//                    F intensity, F extrusion, F noiseScale, F noiseSpeed, F noiseSpeedZ, F edgePeak, F edgeCut }
//   type 1 (player): D objectId, D enchant (0 = no glow)
// The packet is consumed here: the engine never sees it.
#include "glow.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "MinHook.h"

#define PACKET_SUB_ID 0xA1
#define PACKET_TAG    0x574C4741u   // "AGLW"
#define MAX_TIERS     32      // armorGlow.xml uses up to 8, armorGlowCustom.xml up to 30

static char g_dir[MAX_PATH], g_ini[MAX_PATH];
static int g_log;
static CRITICAL_SECTION g_logLock;

void Log(const char* fmt, ...)
{
    if (!g_log) return;
    char path[MAX_PATH], line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    snprintf(path, sizeof(path), "%sArmorGlow.log", g_dir);
    EnterCriticalSection(&g_logLock);
    FILE* f = fopen(path, "a");
    if (f)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "%02d:%02d:%02d.%03d %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, line);
        fclose(f);
    }
    LeaveCriticalSection(&g_logLock);
}

int IniInt(const char* key, int def)
{
    char buf[32];
    GetPrivateProfileStringA("ArmorGlow", key, "", buf, sizeof(buf), g_ini);
    if (!buf[0]) return def;
    return (int)strtol(buf, NULL, 0);
}

// ------------------------------------------------------------------ server packet

typedef int (THISCALL *AddQueueFn)(void* handler, uint8_t* packet);
static AddQueueFn pOrigAddQueue;
static void* g_handler;

void* Net_Handler(void)
{
    return g_handler;
}

static int Readable(const void* p, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return (const uint8_t*)p + n <= (const uint8_t*)mbi.BaseAddress + mbi.RegionSize;
}

static int ReadD(const uint8_t** p) { int v; memcpy(&v, *p, 4); *p += 4; return v; }
static float ReadF(const uint8_t** p) { double v; memcpy(&v, *p, 8); *p += 8; return (float)v; }

static void Rgba(uint32_t c, float* out)
{
    out[0] = ((c >> 24) & 0xFF) / 255.0f;
    out[1] = ((c >> 16) & 0xFF) / 255.0f;
    out[2] = ((c >> 8) & 0xFF) / 255.0f;
    out[3] = (c & 0xFF) / 255.0f;
}

static void OnPacket(const uint8_t* p, int len)
{
    const uint8_t* end = p + len;
    if (len < 1) return;
    int type = *p++;
    if (type == 0 && p < end)
    {
        GlowTier tiers[MAX_TIERS];
        int count = *p++, n = 0;
        for (int i = 0; i < count && end - p >= 12 + 7 * 8; i++)
        {
            GlowTier t;
            t.minEnchant = ReadD(&p);
            Rgba((uint32_t)ReadD(&p), t.colMax);
            Rgba((uint32_t)ReadD(&p), t.colMin);
            t.intensity = ReadF(&p);
            t.extrusion = ReadF(&p);
            t.noiseScale = ReadF(&p);
            t.noiseSpeed = ReadF(&p);
            t.noiseSpeedZ = ReadF(&p);
            t.edgePeak = ReadF(&p);
            t.edgeCut = ReadF(&p);
            if (t.noiseScale == 0 || t.edgePeak == 0 || t.edgeCut >= 1.0f)
            {
                Log("tier %d out of range, ignored", i);
                continue;
            }
            if (n < MAX_TIERS) tiers[n++] = t;
        }
        Glow_SetTiers(tiers, n);
    }
    else if (type == 1 && end - p >= 8)
    {
        int id = ReadD(&p);
        Glow_SetPlayer(id, ReadD(&p));
    }
}

// NetworkPacket: +0 opcode, +2 sub-opcode (0xFE), +4 size, +8 data
static int THISCALL HkAddQueue(void* handler, uint8_t* packet)
{
    g_handler = handler;
    if (packet && packet[0] == 0xFE && *(uint16_t*)(packet + 2) == PACKET_SUB_ID)
    {
        int len = *(int*)(packet + 4);
        const uint8_t* data = *(uint8_t**)(packet + 8);
        if (len >= 5 && len < 65536 && Readable(data, len))
        {
            for (int off = 0; off <= 4 && off + 4 <= len; off++)
            {
                if (*(const uint32_t*)(data + off) != PACKET_TAG) continue;
                OnPacket(data + off + 4, len - off - 4);
                return 0;
            }
        }
    }
    return pOrigAddQueue(handler, packet);
}

// ------------------------------------------------------------------ start

static DWORD WINAPI InitThread(LPVOID param)
{
    HMODULE engine = NULL;
    for (int i = 0; i < 12000 && !(engine = GetModuleHandleA("Engine.dll")); i++) Sleep(5);
    if (!engine) { Log("Engine.dll not loaded"); return 0; }

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) { Log("MinHook failed"); return 0; }

    Glow_Init(engine);   // first: the packet hook calls into it
    void* addQueue = (void*)GetProcAddress(engine, "?AddNetworkQueue@UNetworkHandler@@UAEHPAUNetworkPacket@@@Z");
    if (!addQueue || MH_CreateHook(addQueue, (void*)HkAddQueue, (void**)&pOrigAddQueue) != MH_OK
        || MH_EnableHook(addQueue) != MH_OK)
        Log("hook of UNetworkHandler::AddNetworkQueue failed");
    return 0;
}

// Imported by l2.exe (tools/add_import.py) only so that the DLL gets loaded with the game.
__declspec(dllexport) void ArmorGlow(void)
{
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hinst);
        InitializeCriticalSection(&g_logLock);
        GetModuleFileNameA(hinst, g_dir, MAX_PATH);
        char* slash = strrchr(g_dir, '\\');
        if (slash) slash[1] = 0;
        snprintf(g_ini, sizeof(g_ini), "%sArmorGlow.ini", g_dir);
        g_log = IniInt("Log", 0);
        if (!IniInt("Enabled", 1)) { Log("disabled in ArmorGlow.ini"); return TRUE; }
        CreateThread(NULL, 0, InitThread, NULL, 0, NULL);
    }
    return TRUE;
}
