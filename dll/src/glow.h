// ArmorGlow.dll - enchant glow around armor pieces, seen by every player.
// The server (ArmorGlowManager) sends the tier table and the enchant of each player (ExArmorGlow);
// the DLL draws every armor piece of those players a second time with its own shaders.
#pragma once
#include <windows.h>
#include <stdint.h>

#define THISCALL __attribute__((thiscall))

// ---- main.c ----
void  Log(const char* fmt, ...);
int   IniInt(const char* key, int def);
void* Net_Handler(void);            // UNetworkHandler of the game (NULL until the first packet)

// ---- glow.c ----
typedef struct
{
    int   minEnchant;
    float colMax[4], colMin[4];     // RGBA 0-1
    float intensity, extrusion, noiseScale, noiseSpeed, noiseSpeedZ, edgePeak, edgeCut;
} GlowTier;

void Glow_Init(HMODULE engine);
void Glow_SetTiers(const GlowTier* tiers, int count);
void Glow_SetPlayer(int objectId, int enchant);   // enchant 0 = no glow
