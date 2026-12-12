// glow.c - draws the enchant glow around the armor pieces.
//
// 1. USubSkeletalMeshInstance::Render (Engine) of an armor piece (parts 0-3) of a player with a tier
//    marks the render context.
// 2. FD3DRenderInterface::DrawPrimitive (D3DDrv, RVA 0x263a0) opens a context for each call.
// 3. IDirect3DDevice9::DrawIndexedPrimitive saves, on the first draw of the context, its parameters,
//    the matrices, a state block with the native state and the alpha texture stages.
// 4. After the native draw, the same mesh is drawn again with our shaders (shaders/*.hlsl): a shell
//    pushed out along the normal, additive blending, masked by the alpha of the piece.
// UShadowBitmapMaterial::Get (shadows) turns everything off while it runs; UD3DRenderDevice::Flush
// releases the device resources.
// GPUAnimation=True (skinning in the game shader, vertices with BLENDINDICES/BLENDWEIGHT): the registers
// of BoneMatrixArray/WorldMatrix/ViewMatrix/ProjectionMatrix are read from the CTAB of the game shader,
// the bones are copied and skinning is redone in shaders/glow_skin_vs.hlsl.
#define COBJMACROS
#include "glow.h"
#include <d3d9.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "MinHook.h"
#include "shaders.h"

#define MAX_TIERS     32      // armorGlow.xml uses up to 8, armorGlowCustom.xml up to 30
#define MAX_PLAYERS   1024
#define ACTOR_HASH    2048
#define MAX_DONE      64
#define MAX_BONE_REGS 210       // BoneMatrixArray[70] (float4x3) of the D3DDrv SkinningVertexShader
#define MAX_SKIN_VS   4         // game skinning shaders remembered
#define PLAYER_EXPIRE 5000      // ms without the player in the client before its entry is dropped

#define RVA_FLUSH     0x18160   // ?Flush@UD3DRenderDevice@@ in the Interlude D3DDrv.dll (checks the version)
#define RVA_DRAWPRIM  0x263a0   // FD3DRenderInterface::DrawPrimitive(type, first, prims, minIdx, maxIdx)
#define RI_DEVICE     (-0x3c)   // IDirect3DDevice9* relative to the FD3DRenderInterface

#define INST_MESH     0x60      // USubSkeletalMeshInstance: mesh of the part being drawn
#define INST_OWNER    0x64      // owner actor
#define INST_PART     0x13c     // part index (0 boots, 1 legs, 2 chest, 3 gloves)
#define ACTOR_MESHOFF 0x104     // AActor::Mesh (body/face: no glow)
#define ACTOR_FADEBIT 0x3a0     // bit 0: actor fading
#define ACTOR_FADE    0x3a7     // fade alpha (0-255)
#define USER_PAWN     0x204     // User (GetUser) -> APawn

typedef struct { int type, base, numV, start, prims; } DoneDraw;

typedef struct   // one Render of a glowing piece
{
    GlowTier      tier;
    void*         ri;
    float         alpha;
    int           nDone;
    DoneDraw      done[MAX_DONE];
} RenderCtx;

typedef struct   // one DrawPrimitive inside that Render
{
    RenderCtx*         rc;
    int                busy;
    IDirect3DDevice9*  dev;
    int                type, base, minIdx, numV, start, prims;
    D3DMATRIX          world, view, proj;
    int                nsteps;
    float              cut[4];
    float              steps[8][4], args[8][4], uv[16][4];
    int                skinned, boneRegs;   // GPUAnimation=True: skinning redone in our shader
    float              bones[MAX_BONE_REGS][4];
} DrawCtx;

typedef struct   // registers of the game skinning shader (read from the CTAB of the bytecode)
{
    IDirect3DVertexShader9* vs;
    int ok, bone, boneCount, world, view, proj;
} SkinRegs;

// Tiers and players come from the network hook; the render reads them. Both under g_lock.
static CRITICAL_SECTION g_lock;
static GlowTier g_tiers[MAX_TIERS];
static int g_tierCount;
static struct { int id, value; DWORD lastSeen; } g_players[MAX_PLAYERS];
static int g_playerCount;
static struct { void* actor; int value; } g_hash[ACTOR_HASH];
static DWORD g_hashTime;
static int g_hashDirty = 1;

static int g_partMask = 0xF, g_useFade = 1;
static DWORD g_start;
static RenderCtx* g_render;
static DrawCtx* g_draw;
static int g_shadow, g_inGlow;

static IDirect3DDevice9* g_dev;          // device of the resources below
static IDirect3DDevice9* g_devFailed;    // unsupported / failed: no new attempt until the next Flush
static IDirect3DVertexShader9* g_vs;
static IDirect3DVertexShader9* g_vsSkin;
static SkinRegs g_skin[MAX_SKIN_VS];
static int g_skinNext;
static IDirect3DPixelShader9* g_ps;
static IDirect3DStateBlock9* g_sbSave;   // game state before our draw
static IDirect3DStateBlock9* g_sbNative; // state at the time of the native draw
static int g_nativeCaptured;
static int g_dipHooked;
static long g_stDrawn, g_stSkipped;

typedef void (THISCALL *RenderFn)(void* self, void* dynActor, void* node, void* lights, void* proj, void* ri);
typedef void* (THISCALL *ShadowGetFn)(void* self, double time, void* viewport);
typedef void (THISCALL *FlushFn)(void* self, void* viewport);
typedef void (THISCALL *DrawPrimFn)(void* ri, int type, int first, int prims, int minIdx, int maxIdx);
typedef HRESULT (WINAPI *DipFn)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef void* (THISCALL *GetUserFn)(void* handler, int id);

static RenderFn pOrigRender;
static ShadowGetFn pOrigShadowGet;
static FlushFn pOrigFlush;
static DrawPrimFn pOrigDrawPrim;
static DipFn pOrigDip;
static GetUserFn pGetUser;

// ------------------------------------------------------------------ data from the server

void Glow_SetTiers(const GlowTier* tiers, int count)
{
    if (count > MAX_TIERS) count = MAX_TIERS;
    EnterCriticalSection(&g_lock);
    memcpy(g_tiers, tiers, count * sizeof(GlowTier));
    g_tierCount = count;
    LeaveCriticalSection(&g_lock);
    Log("%d tiers", count);
}

void Glow_SetPlayer(int id, int value)
{
    EnterCriticalSection(&g_lock);
    int i;
    for (i = 0; i < g_playerCount && g_players[i].id != id; i++) {}
    if (i < g_playerCount)
    {
        if (value) { g_players[i].value = value; g_players[i].lastSeen = GetTickCount(); }
        else g_players[i] = g_players[--g_playerCount];
    }
    else if (value)
    {
        static int replace;   // full: replace in rotation
        i = g_playerCount < MAX_PLAYERS ? g_playerCount++ : (replace++ % MAX_PLAYERS);
        g_players[i].id = id;
        g_players[i].value = value;
        g_players[i].lastSeen = GetTickCount();
    }
    g_hashDirty = 1;
    LeaveCriticalSection(&g_lock);
}

// ------------------------------------------------------------------ player -> tier (under g_lock)

// objectId -> actor through UNetworkHandler::GetUser, rebuilt every 250 ms (actors are recreated when they
// come into range). A player missing from the client for PLAYER_EXPIRE is dropped: the server sends its
// enchant again when it comes back into view.
static int ValueOf(void* actor)
{
    DWORD now = GetTickCount();
    if (g_hashDirty || now - g_hashTime >= 250)
    {
        g_hashDirty = 0;
        g_hashTime = now;
        memset(g_hash, 0, sizeof(g_hash));
        void* handler = Net_Handler();
        for (int i = 0; handler && pGetUser && i < g_playerCount; i++)
        {
            uint8_t* user = (uint8_t*)pGetUser(handler, g_players[i].id);
            void* pawn = user && !IsBadReadPtr(user + USER_PAWN, 4) ? *(void**)(user + USER_PAWN) : NULL;
            if (!pawn)
            {
                if (now - g_players[i].lastSeen > PLAYER_EXPIRE) g_players[i--] = g_players[--g_playerCount];
                continue;
            }
            g_players[i].lastSeen = now;
            unsigned h = ((uintptr_t)pawn >> 4) & (ACTOR_HASH - 1);
            while (g_hash[h].actor) h = (h + 1) & (ACTOR_HASH - 1);
            g_hash[h].actor = pawn;
            g_hash[h].value = g_players[i].value;
        }
    }
    unsigned h = ((uintptr_t)actor >> 4) & (ACTOR_HASH - 1);
    for (; g_hash[h].actor; h = (h + 1) & (ACTOR_HASH - 1))
        if (g_hash[h].actor == actor) return g_hash[h].value;
    return 0;
}

static const GlowTier* TierFor(int value)
{
    const GlowTier* best = NULL;
    for (int i = 0; value && i < g_tierCount; i++)
        if (value >= g_tiers[i].minEnchant && (!best || g_tiers[i].minEnchant >= best->minEnchant)) best = &g_tiers[i];
    return best;
}

// ------------------------------------------------------------------ device resources

static void ReleaseAll(void)
{
    if (g_sbSave) IDirect3DStateBlock9_Release(g_sbSave);
    if (g_sbNative) IDirect3DStateBlock9_Release(g_sbNative);
    if (g_vs) IDirect3DVertexShader9_Release(g_vs);
    if (g_vsSkin) IDirect3DVertexShader9_Release(g_vsSkin);
    if (g_ps) IDirect3DPixelShader9_Release(g_ps);
    g_sbSave = NULL;
    g_sbNative = NULL;
    g_vs = NULL;
    g_vsSkin = NULL;
    g_ps = NULL;
    memset(g_skin, 0, sizeof(g_skin));
    g_dev = NULL;
    g_nativeCaptured = 0;
}

static int EnsureResources(IDirect3DDevice9* dev)
{
    if (dev == g_dev && g_vs && g_vsSkin && g_ps && g_sbSave && g_sbNative) return 1;
    ReleaseAll();
    D3DCAPS9 caps;
    if (FAILED(IDirect3DDevice9_GetDeviceCaps(dev, &caps)) || caps.VertexShaderVersion < D3DVS_VERSION(3, 0)
        || caps.PixelShaderVersion < D3DPS_VERSION(3, 0))
    {
        Log("video card without shader model 3.0 (vs %x ps %x)", (unsigned)caps.VertexShaderVersion, (unsigned)caps.PixelShaderVersion);
        g_devFailed = dev;
        return 0;
    }
    if (FAILED(IDirect3DDevice9_CreateVertexShader(dev, (const DWORD*)g_glowVS, &g_vs))
        || FAILED(IDirect3DDevice9_CreateVertexShader(dev, (const DWORD*)g_glowSkinVS, &g_vsSkin))
        || FAILED(IDirect3DDevice9_CreatePixelShader(dev, (const DWORD*)g_glowPS, &g_ps))
        || FAILED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &g_sbSave))
        || FAILED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &g_sbNative)))
    {
        Log("failed to create shaders/state blocks");
        ReleaseAll();
        g_devFailed = dev;
        return 0;
    }
    g_dev = dev;
    Log("resources created on device %p", (void*)dev);
    return 1;
}

// ------------------------------------------------------------------ capture of the native draw

static float ArgCode(DWORD arg)
{
    float v = (float)((arg & 0xF) + 1);
    return (arg & D3DTA_COMPLEMENT) ? -v : v;
}

static int ArgOk(DWORD arg)
{
    DWORD sel = arg & 0xF;
    return sel != D3DTA_SPECULAR && arg <= 0x3F && sel <= D3DTA_CONSTANT;
}

static int Finite(const float* f, int n)
{
    for (int i = 0; i < n; i++) if (!isfinite(f[i])) return 0;
    return 1;
}

// Diagnostics: why a draw was skipped (each different reason goes to the log 3 times).
static char g_why[512];
static void Why(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_why, sizeof(g_why), fmt, ap);
    va_end(ap);
}

static void LogWhy(void)
{
    static char seen[24][96];
    static int count[24], n;
    int i;
    for (i = 0; i < n && strncmp(seen[i], g_why, 95); i++) {}
    if (i == n)
    {
        if (n == 24) return;
        snprintf(seen[n++], 96, "%s", g_why);
    }
    if (count[i]++ < 3) Log("skipped: %s", g_why);
}

// Rebuilds as constants the texture stages that compute the alpha of the native draw. 0 = not possible.
static int CaptureSteps(IDirect3DDevice9* dev, DrawCtx* dc)
{
    IDirect3DPixelShader9* ps = NULL;
    if (FAILED(IDirect3DDevice9_GetPixelShader(dev, &ps))) { Why("GetPixelShader"); return 0; }
    if (ps) { IDirect3DPixelShader9_Release(ps); Why("game pixel shader active"); return 0; }

    DWORD tf = 0;
    if (FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_TEXTUREFACTOR, &tf))) { Why("TEXTUREFACTOR"); return 0; }
    float factor = 1.0f;
    if (dc->rc->alpha > 0) factor = ((tf >> 24) & 0xFF) / 255.0f / dc->rc->alpha;   // actor fade goes in tuning.y
    if (factor > 1.0f) factor = 1.0f;

    for (int s = 0; s < 8; s++)
    {
        DWORD op = 0, a1 = 0, a2 = 0, a0 = 0, res = 0, cst = 0;
        if (FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_ALPHAOP, &op))) { Why("ALPHAOP %d", s); return 0; }
        if (op == D3DTOP_DISABLE) break;
        if (!((op >= 1 && op <= 16) || op == D3DTOP_MULTIPLYADD || op == D3DTOP_LERP)) { Why("stage %d op %u", s, (unsigned)op); return 0; }
        if (FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_ALPHAARG1, &a1))
            || FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_ALPHAARG2, &a2))
            || FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_ALPHAARG0, &a0))
            || FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_RESULTARG, &res))
            || FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_CONSTANT, &cst)))
        { Why("TSS stage %d", s); return 0; }
        int multi = op == D3DTOP_MULTIPLYADD || op == D3DTOP_LERP;
        if ((op != D3DTOP_SELECTARG2 && !ArgOk(a1)) || (op != D3DTOP_SELECTARG1 && !ArgOk(a2)) || (multi && !ArgOk(a0))
            || (res & ~4u) != D3DTA_CURRENT)   // CURRENT or TEMP
        {
            Why("stage %d op %u args %x %x %x res %x", s, (unsigned)op, (unsigned)a1, (unsigned)a2, (unsigned)a0, (unsigned)res);
            return 0;
        }

        int tex = (op != D3DTOP_SELECTARG2 && (a1 & 0xF) == D3DTA_TEXTURE)
               || (op != D3DTOP_SELECTARG1 && (a2 & 0xF) == D3DTA_TEXTURE)
               || (multi && (a0 & 0xF) == D3DTA_TEXTURE)
               || op == D3DTOP_BLENDTEXTUREALPHA || op == D3DTOP_BLENDTEXTUREALPHAPM;

        float* uv0 = dc->uv[s * 2];
        float* uv1 = dc->uv[s * 2 + 1];
        uv0[0] = 1; uv1[1] = 1;   // identity
        if (tex)
        {
            DWORD tci = 0, ttf = 0;
            if (FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_TEXCOORDINDEX, &tci)) || tci != 0) { Why("stage %d texcoordindex %x", s, (unsigned)tci); return 0; }
            if (FAILED(IDirect3DDevice9_GetTextureStageState(dev, s, D3DTSS_TEXTURETRANSFORMFLAGS, &ttf))
                || (ttf & ~(DWORD)D3DTTFF_COUNT2)) { Why("stage %d transformflags %x", s, (unsigned)ttf); return 0; }
            IDirect3DBaseTexture9* t = NULL;
            if (FAILED(IDirect3DDevice9_GetTexture(dev, s, &t)) || !t) { Why("stage %d without texture", s); return 0; }
            D3DRESOURCETYPE type = IDirect3DBaseTexture9_GetType(t);
            IDirect3DBaseTexture9_Release(t);
            if (type != D3DRTYPE_TEXTURE) { Why("stage %d texture type %d", s, (int)type); return 0; }
            if (ttf == D3DTTFF_COUNT2 && !dc->skinned)   // with a vertex shader the card ignores the texture matrix
            {
                D3DMATRIX m;
                if (FAILED(IDirect3DDevice9_GetTransform(dev, (D3DTRANSFORMSTATETYPE)(D3DTS_TEXTURE0 + s), &m))) { Why("texture transform %d", s); return 0; }
                float r0[4] = { m._11, m._21, m._31, m._41 }, r1[4] = { m._12, m._22, m._32, m._42 };
                if (!Finite(r0, 4) || !Finite(r1, 4)) { Why("invalid texture transform %d", s); return 0; }
                memcpy(uv0, r0, sizeof(r0));
                memcpy(uv1, r1, sizeof(r1));
            }
        }
        dc->steps[s][0] = (float)op;
        dc->steps[s][1] = ArgCode(a1);
        dc->steps[s][2] = ArgCode(a2);
        dc->steps[s][3] = (float)res;
        dc->args[s][0] = factor;
        dc->args[s][1] = ArgCode(a0);
        dc->args[s][2] = ((cst >> 24) & 0xFF) / 255.0f;
        dc->args[s][3] = 0;
        dc->nsteps = s + 1;
    }
    return 1;
}

static void DescribeDecl(const D3DVERTEXELEMENT9* el, UINT n, char* d, int size)
{
    int len = 0;
    d[0] = 0;
    for (UINT i = 0; i < n && el[i].Stream != 0xFF && len < size - 40; i++)
        len += snprintf(d + len, size - len, " [s%u o%u t%u u%u/%u]", el[i].Stream, el[i].Offset, el[i].Type, el[i].Usage, el[i].UsageIndex);
}

// 1 = plain mesh (stride 32); 2 = skinned on the GPU (GPUAnimation=True); 0 = not usable.
static int VertexLayoutOk(IDirect3DDevice9* dev)
{
    IDirect3DVertexDeclaration9* decl = NULL;
    D3DVERTEXELEMENT9 el[65];
    UINT n = 65;
    char d[400];
    if (FAILED(IDirect3DDevice9_GetVertexDeclaration(dev, &decl)) || !decl)
    {
        DWORD fvf = 0;
        IDirect3DDevice9_GetFVF(dev, &fvf);
        Why("no vertex declaration (FVF %x)", (unsigned)fvf);
        return 0;
    }
    HRESULT hr = IDirect3DVertexDeclaration9_GetDeclaration(decl, el, &n);
    IDirect3DVertexDeclaration9_Release(decl);
    if (FAILED(hr)) { Why("GetDeclaration"); return 0; }

    int skin = 0;
    for (UINT i = 0; i < n && el[i].Stream != 0xFF; i++)
        if (el[i].Usage == D3DDECLUSAGE_BLENDWEIGHT || el[i].Usage == D3DDECLUSAGE_BLENDINDICES) skin = 1;

    if (skin)   // our shader binds inputs by usage, so only the types matter
    {
        int pos = 0, nrm = 0, uv = 0, idx = 0, wgt = 0;
        for (UINT i = 0; i < n && el[i].Stream != 0xFF; i++)
        {
            if (el[i].UsageIndex != 0) continue;
            BYTE t = el[i].Type;
            if (el[i].Usage == D3DDECLUSAGE_POSITION) pos = t == D3DDECLTYPE_FLOAT3 || t == D3DDECLTYPE_FLOAT4;
            else if (el[i].Usage == D3DDECLUSAGE_NORMAL) nrm = t == D3DDECLTYPE_FLOAT3;
            else if (el[i].Usage == D3DDECLUSAGE_TEXCOORD) uv = t == D3DDECLTYPE_FLOAT2;
            else if (el[i].Usage == D3DDECLUSAGE_BLENDINDICES) idx = t == D3DDECLTYPE_UBYTE4 || t == D3DDECLTYPE_SHORT4;
            else if (el[i].Usage == D3DDECLUSAGE_BLENDWEIGHT) wgt = t <= D3DDECLTYPE_FLOAT4;   // FLOAT1-FLOAT4
        }
        if (pos && nrm && uv && idx && wgt) return 2;
        DescribeDecl(el, n, d, sizeof(d));
        Why("skinned vertices in another format:%s", d);
        return 0;
    }

    int pos = 0, nrm = 0, uv = 0;
    for (UINT i = 0; i < n && el[i].Stream != 0xFF; i++)
    {
        if (el[i].Stream != 0 || el[i].UsageIndex != 0) continue;
        if (el[i].Usage == D3DDECLUSAGE_POSITION) pos = el[i].Offset == 0 && el[i].Type == D3DDECLTYPE_FLOAT3;
        else if (el[i].Usage == D3DDECLUSAGE_NORMAL) nrm = el[i].Offset == 12 && el[i].Type == D3DDECLTYPE_FLOAT3;
        else if (el[i].Usage == D3DDECLUSAGE_TEXCOORD) uv = el[i].Offset == 24 && el[i].Type == D3DDECLTYPE_FLOAT2;
    }
    if (!pos || !nrm || !uv)
    {
        DescribeDecl(el, n, d, sizeof(d));
        Why("vertices in another format:%s", d);
        return 0;
    }
    IDirect3DVertexBuffer9* vb = NULL;
    UINT off = 0, stride = 0;
    if (FAILED(IDirect3DDevice9_GetStreamSource(dev, 0, &vb, &off, &stride))) { Why("GetStreamSource"); return 0; }
    if (vb) IDirect3DVertexBuffer9_Release(vb);
    if (stride != 32) { Why("stride %u", stride); return 0; }
    return 1;
}

// Finds in the CTAB (constant table at the start of the bytecode) the registers of the game skinning
// shader (SkinningVertexShader of D3DDrv.dll: BoneMatrixArray[70], WorldMatrix, ViewMatrix, ProjectionMatrix).
static void ParseSkinRegs(IDirect3DVertexShader9* vs, SkinRegs* r)
{
    memset(r, 0, sizeof(*r));
    r->vs = vs;
    r->bone = r->world = r->view = r->proj = -1;
    UINT size = 0;
    if (FAILED(IDirect3DVertexShader9_GetFunction(vs, NULL, &size)) || size < 8 || size > 0x40000) return;
    DWORD* code = (DWORD*)malloc(size);
    if (!code) return;
    if (SUCCEEDED(IDirect3DVertexShader9_GetFunction(vs, code, &size)))
    {
        UINT n = size / 4;
        for (UINT i = 1; i < n && (code[i] & 0xFFFF) == 0xFFFE; i += 1 + (code[i] >> 16))
        {
            UINT len = code[i] >> 16;
            if (len < 8 || i + 1 + len > n || code[i + 1] != MAKEFOURCC('C', 'T', 'A', 'B')) continue;
            const BYTE* base = (const BYTE*)&code[i + 2];
            UINT bytes = (len - 1) * 4;
            const DWORD* hdr = (const DWORD*)base;   // Size, Creator, Version, Constants, ConstantInfo, Flags, Target
            UINT count = hdr[3], info = hdr[4];
            if (info > bytes || count > (bytes - info) / 20) break;
            for (UINT c = 0; c < count; c++)
            {
                const BYTE* ci = base + info + c * 20;   // Name, RegisterSet, RegisterIndex, RegisterCount, ...
                UINT name = *(const DWORD*)ci;
                WORD set = *(const WORD*)(ci + 4), reg = *(const WORD*)(ci + 6), cnt = *(const WORD*)(ci + 8);
                if (name >= bytes || set != 2) continue;   // float registers only
                const char* nm = (const char*)base + name;
                size_t maxLen = bytes - name;
                if (strnlen(nm, maxLen) == maxLen) continue;
                if (!strcmp(nm, "BoneMatrixArray")) { r->bone = reg; r->boneCount = cnt; }
                else if (!strcmp(nm, "WorldMatrix") && cnt == 4) r->world = reg;
                else if (!strcmp(nm, "ViewMatrix") && cnt == 4) r->view = reg;
                else if (!strcmp(nm, "ProjectionMatrix") && cnt == 4) r->proj = reg;
            }
            break;
        }
    }
    free(code);
    if (r->boneCount > MAX_BONE_REGS) r->boneCount = MAX_BONE_REGS;
    r->ok = r->bone >= 0 && r->boneCount > 0;
    Log("game skinning shader %p: bones c%d (%d), world c%d, view c%d, proj c%d%s", (void*)vs,
        r->bone, r->boneCount, r->world, r->view, r->proj, r->ok ? "" : " - no BoneMatrixArray, ignored");
}

// float4x4 column_major matrix of the game HLSL (one register per column) -> D3DMATRIX.
static int ReadShaderMatrix(IDirect3DDevice9* dev, int reg, D3DMATRIX* m)
{
    float c[4][4];
    if (FAILED(IDirect3DDevice9_GetVertexShaderConstantF(dev, reg, &c[0][0], 4))) return 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m->m[i][j] = c[j][i];
    return 1;
}

// Bones and matrices of a GPU skinned draw. 0 = not possible; 1 = bones read; 2 = bones and matrices read.
static int CaptureSkin(IDirect3DDevice9* dev, DrawCtx* dc)
{
    IDirect3DVertexShader9* vs = NULL;
    if (FAILED(IDirect3DDevice9_GetVertexShader(dev, &vs)) || !vs) { Why("skinned draw without game vertex shader"); return 0; }
    SkinRegs* sk = NULL;
    for (int i = 0; i < MAX_SKIN_VS && !sk; i++)
        if (g_skin[i].vs == vs) sk = &g_skin[i];
    if (!sk)
    {
        sk = &g_skin[g_skinNext];
        g_skinNext = (g_skinNext + 1) % MAX_SKIN_VS;
        ParseSkinRegs(vs, sk);
    }
    IDirect3DVertexShader9_Release(vs);   // the game holds the shader; only the pointer is compared
    if (!sk->ok) { Why("skinning shader without BoneMatrixArray"); return 0; }
    if (FAILED(IDirect3DDevice9_GetVertexShaderConstantF(dev, sk->bone, &dc->bones[0][0], sk->boneCount)))
    { Why("GetVertexShaderConstantF bones"); return 0; }
    dc->boneRegs = sk->boneCount;
    if (sk->world >= 0 && sk->view >= 0 && sk->proj >= 0)
    {
        if (!ReadShaderMatrix(dev, sk->world, &dc->world) || !ReadShaderMatrix(dev, sk->view, &dc->view)
            || !ReadShaderMatrix(dev, sk->proj, &dc->proj))
        { Why("GetVertexShaderConstantF matrices"); return 0; }
        return 2;
    }
    return 1;
}

static int IsBlendSrc(DWORD b)
{
    return b == D3DBLEND_SRCALPHA || b == D3DBLEND_INVSRCALPHA || b == D3DBLEND_SRCALPHASAT;
}

static void Capture(IDirect3DDevice9* dev, D3DPRIMITIVETYPE type, INT base, UINT minIdx, UINT numV, UINT start, UINT prims)
{
    DrawCtx* dc = g_draw;
    if (dc->busy || (type != D3DPT_TRIANGLELIST && type != D3DPT_TRIANGLESTRIP)) return;
    dc->busy = 1;
    RenderCtx* rc = dc->rc;
    for (int i = 0; i < rc->nDone; i++)
        if (rc->done[i].base == base && rc->done[i].start == (int)start && rc->done[i].prims == (int)prims
            && rc->done[i].numV == (int)numV && rc->done[i].type == (int)type)
            return;   // already glowed in this Render (material with several passes)
    if (rc->nDone >= MAX_DONE || rc->alpha == 0 || dev == g_devFailed) return;
    int layout = VertexLayoutOk(dev);
    if (!layout) { g_stSkipped++; LogWhy(); return; }
    dc->skinned = layout == 2;

    dc->nsteps = 0;
    dc->cut[0] = 0;
    dc->cut[1] = (float)D3DCMP_ALWAYS;
    memset(dc->steps, 0, sizeof(dc->steps));
    memset(dc->args, 0, sizeof(dc->args));
    memset(dc->uv, 0, sizeof(dc->uv));
    for (int i = 0; i < 8; i++) { dc->uv[i * 2][0] = 1; dc->uv[i * 2 + 1][1] = 1; }

    DWORD test = 0, blend = 0, src = 0, dst = 0;
    if (FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_ALPHATESTENABLE, &test))
        || FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_ALPHABLENDENABLE, &blend))
        || FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_SRCBLEND, &src))
        || FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_DESTBLEND, &dst)))
    { g_stSkipped++; Why("render states"); LogWhy(); return; }

    int steps = 0;
    if (test)
    {
        DWORD ref = 0, func = 0;
        if (FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_ALPHAREF, &ref))
            || FAILED(IDirect3DDevice9_GetRenderState(dev, D3DRS_ALPHAFUNC, &func)) || func < 1 || func > 8)
        { g_stSkipped++; Why("alphafunc %u", (unsigned)func); LogWhy(); return; }
        dc->cut[0] = (ref & 0xFF) / 255.0f;
        dc->cut[1] = (float)func;
        steps = 1;
    }
    else if (blend && (IsBlendSrc(src) || IsBlendSrc(dst)))
        steps = 1;   // transparency through alpha: the glow follows the same alpha
    if (steps && !CaptureSteps(dev, dc)) { g_stSkipped++; LogWhy(); return; }

    int haveMatrices = 0;
    if (dc->skinned)
    {
        int r = CaptureSkin(dev, dc);
        if (!r) { g_stSkipped++; LogWhy(); return; }
        haveMatrices = r == 2;
    }
    if (!haveMatrices
        && (FAILED(IDirect3DDevice9_GetTransform(dev, D3DTS_WORLD, &dc->world))
            || FAILED(IDirect3DDevice9_GetTransform(dev, D3DTS_VIEW, &dc->view))
            || FAILED(IDirect3DDevice9_GetTransform(dev, D3DTS_PROJECTION, &dc->proj))))
    { g_stSkipped++; Why("GetTransform (PUREDEVICE?)"); LogWhy(); return; }

    if (!EnsureResources(dev) || FAILED(IDirect3DStateBlock9_Capture(g_sbNative)))
    {
        g_devFailed = dev;
        return;
    }
    g_nativeCaptured = 1;
    dc->dev = dev;
    dc->type = type;
    dc->base = base;
    dc->minIdx = minIdx;
    dc->numV = numV;
    dc->start = start;
    dc->prims = prims;
}

static HRESULT WINAPI HkDip(IDirect3DDevice9* dev, D3DPRIMITIVETYPE type, INT base, UINT minIdx, UINT numV, UINT start, UINT prims)
{
    if (g_draw && !g_inGlow) Capture(dev, type, base, minIdx, numV, start, prims);
    return pOrigDip(dev, type, base, minIdx, numV, start, prims);
}

// The game device sits right before the FD3DRenderInterface; checks that the vtable belongs to d3d9.dll.
static IDirect3DDevice9* DeviceFromRI(void* ri)
{
    static int offset = RI_DEVICE, searched;
    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    if (!d3d9) return NULL;
    for (int pass = 0; pass < 2; pass++)
    {
        for (int off = pass ? -0x200 : offset; pass ? off <= 0x200 : off == offset; off += 4)
        {
            void** p = (void**)((uint8_t*)ri + off);
            if (IsBadReadPtr(p, 4) || !*p || IsBadReadPtr(*p, 4)) continue;
            void** vt = *(void***)*p;
            if (IsBadReadPtr(vt, 0x200)) continue;
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(vt[0], &mbi, sizeof(mbi)) || mbi.AllocationBase != (void*)d3d9) continue;
            if (off != offset) Log("device found at RI%+d (expected %d)", off, offset);
            offset = off;
            return (IDirect3DDevice9*)*p;
        }
        if (searched) break;
        searched = 1;
    }
    return NULL;
}

static void HookDip(void* ri)
{
    if (g_dipHooked) return;
    g_dipHooked = -1;   // a single attempt
    IDirect3DDevice9* dev = DeviceFromRI(ri);
    if (!dev) { Log("d3d9 device not found in the render interface"); return; }
    void* target = (*(void***)dev)[82];   // DrawIndexedPrimitive
    if (MH_CreateHook(target, (void*)HkDip, (void**)&pOrigDip) != MH_OK || MH_EnableHook(target) != MH_OK)
    {
        Log("hook of DrawIndexedPrimitive failed (%p)", target);
        return;
    }
    g_dipHooked = 1;
    Log("DrawIndexedPrimitive at %p", target);
}

// ------------------------------------------------------------------ glow pass

static void MatMul(const D3DMATRIX* a, const D3DMATRIX* b, D3DMATRIX* out)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a->m[i][k] * b->m[k][j];
            out->m[i][j] = s;
        }
}

static void GlowPass(DrawCtx* dc)
{
    RenderCtx* rc = dc->rc;
    const GlowTier* t = &rc->tier;
    IDirect3DDevice9* dev = dc->dev;
    if (t->intensity <= 0 || !(rc->alpha > 0 && rc->alpha <= 1.0f)) return;
    if (dev != g_dev || !g_nativeCaptured) return;

    D3DMATRIX wv, wvp;
    MatMul(&dc->world, &dc->view, &wv);
    MatMul(&wv, &dc->proj, &wvp);
    if (!Finite(&wvp._11, 16)) return;

    float time = (GetTickCount() - g_start) / 1000.0f;
    float vsExt[4] = { t->extrusion, 0, 0, 0 };
    float edge[4] = { 1.0f / t->edgePeak, t->edgePeak, t->edgeCut, 1.0f / (1.0f - t->edgeCut) };
    float noise[4] = { 1.0f / t->noiseScale, time * t->noiseSpeed, time * t->noiseSpeedZ, 0 };
    float tuning[4] = { t->intensity, rc->alpha, (float)dc->nsteps, 0 };

    if (FAILED(IDirect3DStateBlock9_Capture(g_sbSave))) { g_devFailed = dev; return; }
    g_nativeCaptured = 0;
    int ok = SUCCEEDED(IDirect3DStateBlock9_Apply(g_sbNative))
          && SUCCEEDED(IDirect3DDevice9_SetVertexShader(dev, dc->skinned ? g_vsSkin : g_vs))
          && (!dc->skinned || SUCCEEDED(IDirect3DDevice9_SetVertexShaderConstantF(dev, 8, &dc->bones[0][0], dc->boneRegs)))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShader(dev, g_ps))
          && SUCCEEDED(IDirect3DDevice9_SetVertexShaderConstantF(dev, 0, &wvp._11, 4))
          && SUCCEEDED(IDirect3DDevice9_SetVertexShaderConstantF(dev, 4, vsExt, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, t->colMin, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 1, t->colMax, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 2, edge, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 3, noise, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 4, tuning, 1))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 5, &dc->steps[0][0], 8))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 13, &dc->args[0][0], 8))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 21, &dc->uv[0][0], 16))
          && SUCCEEDED(IDirect3DDevice9_SetPixelShaderConstantF(dev, 37, dc->cut, 1))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_TRUE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ONE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_ONE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_SEPARATEALPHABLENDENABLE, FALSE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE))
          && SUCCEEDED(IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 7));
    if (ok)
    {
        g_inGlow = 1;
        ok = SUCCEEDED(pOrigDip(dev, (D3DPRIMITIVETYPE)dc->type, dc->base, dc->minIdx, dc->numV, dc->start, dc->prims));
        g_inGlow = 0;
    }
    if (FAILED(IDirect3DStateBlock9_Apply(g_sbSave)) || !ok)
    {
        Log("glow draw failed, disabled on this device");
        g_devFailed = dev;
        return;
    }
    if (!g_stDrawn && !g_stSkipped) Log("first glow drawn (%d alpha stages%s)", dc->nsteps, dc->skinned ? ", GPU skinning" : "");
    g_stDrawn++;
    DoneDraw* d = &rc->done[rc->nDone++];
    d->type = dc->type;
    d->base = dc->base;
    d->numV = dc->numV;
    d->start = dc->start;
    d->prims = dc->prims;
}

// ------------------------------------------------------------------ engine hooks

static void THISCALL HkDrawPrim(void* ri, int type, int first, int prims, int minIdx, int maxIdx)
{
    DrawCtx* prev = g_draw;
    DrawCtx dc;
    DrawCtx* cur = NULL;
    if (g_render && g_render->ri == ri && !g_inGlow)
    {
        HookDip(ri);
        if (g_dipHooked == 1)
        {
            memset(&dc, 0, sizeof(dc));
            dc.rc = g_render;
            cur = &dc;
        }
    }
    g_draw = cur;
    pOrigDrawPrim(ri, type, first, prims, minIdx, maxIdx);
    g_draw = prev;
    if (cur && cur->dev) GlowPass(cur);
}

static float ActorAlpha(uint8_t* actor)
{
    if (!g_useFade || !(actor[ACTOR_FADEBIT] & 1)) return 1.0f;
    return actor[ACTOR_FADE] / 255.0f;
}

// One line in the log every minute with what was drawn (Log=1).
static void Stats(void)
{
    static DWORD last;
    DWORD now = GetTickCount();
    if (now - last < 60000) return;
    last = now;
    if (g_stDrawn || g_stSkipped)
        Log("last minute: %ld glows drawn, %ld draws skipped (%d players, %d tiers)", g_stDrawn, g_stSkipped, g_playerCount, g_tierCount);
    g_stDrawn = g_stSkipped = 0;
}

static void THISCALL HkRender(void* self, void* dynActor, void* node, void* lights, void* proj, void* ri)
{
    RenderCtx* prev = g_render;
    RenderCtx rc;
    g_render = NULL;
    uint8_t* inst = (uint8_t*)self;
    Stats();
    if (g_tierCount && g_playerCount && !g_shadow && inst && dynActor
        && !IsBadReadPtr(inst, 0x140) && !IsBadReadPtr(dynActor, 4))
    {
        uint8_t* actor = *(uint8_t**)dynActor;
        if (actor && !IsBadReadPtr(actor, 0x3a8) && *(void**)(inst + INST_OWNER) == actor)
        {
            void* mesh = *(void**)(inst + INST_MESH);
            unsigned part = *(unsigned*)(inst + INST_PART);
            if (mesh && part < 4 && ((g_partMask >> part) & 1) && mesh != *(void**)(actor + ACTOR_MESHOFF))
            {
                EnterCriticalSection(&g_lock);
                const GlowTier* t = TierFor(ValueOf(actor));
                if (t) rc.tier = *t;
                LeaveCriticalSection(&g_lock);
                static int firstPart;
                if (t && !firstPart) { firstPart = 1; Log("first glowing piece found (actor %p part %u)", actor, part); }
                if (t && rc.tier.intensity > 0)
                {
                    rc.ri = ri;
                    rc.alpha = ActorAlpha(actor);
                    rc.nDone = 0;
                    g_render = &rc;
                }
            }
        }
    }
    pOrigRender(self, dynActor, node, lights, proj, ri);
    g_render = prev;
}

static void* THISCALL HkShadowGet(void* self, double time, void* viewport)
{
    g_shadow++;
    void* r = pOrigShadowGet(self, time, viewport);
    g_shadow--;
    return r;
}

static void THISCALL HkFlush(void* self, void* viewport)
{
    ReleaseAll();
    g_devFailed = NULL;
    pOrigFlush(self, viewport);
}

static int HookAt(void* target, void* detour, void** orig, const char* what)
{
    if (!target) { Log("%s not found", what); return 0; }
    if (MH_CreateHook(target, detour, orig) != MH_OK || MH_EnableHook(target) != MH_OK)
    {
        Log("hook of %s failed", what);
        return 0;
    }
    return 1;
}

static DWORD WINAPI WaitD3D(LPVOID engine)
{
    HMODULE d3d = NULL;
    for (int i = 0; i < 1200 && !(d3d = GetModuleHandleA("D3DDrv.dll")); i++) Sleep(50);
    if (!d3d) { Log("D3DDrv.dll not loaded (another renderer?)"); return 0; }

    uint8_t* flush = (uint8_t*)GetProcAddress(d3d, "?Flush@UD3DRenderDevice@@UAEXPAVUViewport@@@Z");
    if (flush && flush[0] == 0xE9) flush += 5 + *(int32_t*)(flush + 1);
    uint8_t* drawPrim = (uint8_t*)d3d + RVA_DRAWPRIM;
    static const uint8_t prologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68 };
    if (!flush || flush - (uint8_t*)d3d != RVA_FLUSH || memcmp(drawPrim, prologue, sizeof(prologue)))
    {
        Log("unknown D3DDrv.dll version, glow disabled");
        return 0;
    }
    HMODULE eng = (HMODULE)engine;
    int ok = HookAt(GetProcAddress(eng, "?Get@UShadowBitmapMaterial@@UAEPAVUBitmapMaterial@@NPAVUViewport@@@Z"),
                    (void*)HkShadowGet, (void**)&pOrigShadowGet, "UShadowBitmapMaterial::Get")
          && HookAt(flush, (void*)HkFlush, (void**)&pOrigFlush, "UD3DRenderDevice::Flush")
          && HookAt(drawPrim, (void*)HkDrawPrim, (void**)&pOrigDrawPrim, "FD3DRenderInterface::DrawPrimitive")
          && HookAt(GetProcAddress(eng, "?Render@USubSkeletalMeshInstance@@UAEXPAVFDynamicActor@@PAVFLevelSceneNode@@"
                                        "PAV?$TList@PAVFDynamicLight@@@@PAV?$TList@PAUFProjectorRenderInfo@@@@PAVFRenderInterface@@@Z"),
                    (void*)HkRender, (void**)&pOrigRender, "USubSkeletalMeshInstance::Render");
    Log(ok ? "ready" : "hooks incomplete");
    return 0;
}

void Glow_Init(HMODULE engine)
{
    InitializeCriticalSection(&g_lock);
    g_partMask = IniInt("Parts", 0xF);
    g_useFade = IniInt("ActorFade", 1);
    g_start = GetTickCount();
    pGetUser = (GetUserFn)GetProcAddress(engine, "?GetUser@UNetworkHandler@@UAEPAUUser@@H@Z");
    if (!pGetUser) Log("UNetworkHandler::GetUser not found");
    CreateThread(NULL, 0, WaitD3D, engine, 0, NULL);
}
