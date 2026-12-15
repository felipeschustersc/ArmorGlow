# ArmorGlow

[Português](README.md) | **English**

Enchant glow for armor sets on **aCis 409** (Lineage II Interlude).

When a player wears a full armor set enchanted to a configured level, a soft light shell is drawn around the armor pieces. Animated noise moves over it, and the brightest part sits on the silhouette edge. Every player sees it, not only the owner. Each enchant tier has its own color and settings. You can also turn on a config with one color for each level, from +1 to +30. Everything can be changed in game without a restart.

It has two parts:

| Part | What it does |
|---|---|
| **Server** (`server/ArmorGlow.diff`) | Computes the glow value of each player and sends it to that player and to everyone who can see them. |
| **Client** (`client/ArmorGlow.dll`) | Reads that packet and draws the glow with its own Direct3D 9 shaders. |

No `interface.u` or `.dat` change is needed.

---

## How it works

### Server

- The **glow value** of a player is the **lowest enchant** among the required armor pieces (`slots` in `armorGlow.xml`). Legs are skipped when the chest is a full armor.
- If a piece is missing, or the value is below the first tier, the value is 0 (no glow).
- The value is sent:
  - to the player, on enter world;
  - to the player and the players around them, when it changes (equip, unequip, enchant). Each `UserInfo` broadcast checks for a change;
  - to a player who starts seeing them (`Player.sendInfo`).
- The tier table (colors and shader values) comes from `armorGlow.xml`, or from `armorGlowCustom.xml` when it is turned on. It is sent on enter world and again after `//reload armorglow`.
- The client picks the tier from the value: the highest tier whose `enchant` is reached.

### Packet `ExArmorGlow`

`0xFE`, `H 0xA1`, `D 0x574C4741` ("AGLW"), `C type`, then:

| type | content |
|---|---|
| 0 - tiers | `C count` (up to 32), then `count` x { `D enchant`, `D colorMax (RGBA)`, `D colorMin (RGBA)`, `F intensity`, `F extrusion`, `F noiseScale`, `F noiseSpeed`, `F noiseSpeedZ`, `F edgePeak`, `F edgeCut` } |
| 1 - player | `D objectId`, `D value` (0 = no glow) |

The DLL takes the packet in `UNetworkHandler::AddNetworkQueue`, so the client engine never sees it. Clients without the DLL receive it as an unknown extended packet (not tested).

### Client (`ArmorGlow.dll`)

- `USubSkeletalMeshInstance::Render` marks when a part (boots, legs, chest, gloves) of a player with a glow tier is being drawn. The player is found through `UNetworkHandler::GetUser`.
- `FD3DRenderInterface::DrawPrimitive` and `IDirect3DDevice9::DrawIndexedPrimitive` capture that draw: matrices, render states and texture stages.
- Right after the normal draw, the same mesh is drawn again with the ArmorGlow shaders:
  - a shell pushed out along the normal;
  - additive blending;
  - the alpha of the piece itself, so cutouts and transparency are respected;
  - a color that goes from `colorMin` (facing the camera) to `colorMax` (silhouette), crossed by animated simplex noise.
- It works with `GPUAnimation=True` and `False`. With GPU skinning, the bone matrices are copied from the game's skinning shader and the skinning is done again in the glow shader.
- Shadows are skipped (`UShadowBitmapMaterial::Get`). Device resources are released on `UD3DRenderDevice::Flush`.
- The DLL is loaded by `l2.exe` through its import table. Apart from that one import entry in `l2.exe`, no game file is changed.

---

## Requirements

- aCis 409 (the diff was made against a clean 409).
- An Interlude client with the usual `Engine.dll` / `D3DDrv.dll` (Direct3D 9 renderer). The DLL checks the `D3DDrv.dll` version and turns itself off on an unknown one.
- A video card with Shader Model 3.0.
- Windows 10/11 (the DLL uses the Universal C Runtime, which also exists on Windows 7/8 with updates).

---

## Installation

### 1. Server

From the folder that holds `aCis_gameserver` and `aCis_datapack`:

```
git apply ArmorGlow.diff
```

You can also use Eclipse: *Team > Apply Patch* on the workspace.

The patch:

| File | Change |
|---|---|
| `data/manager/ArmorGlowManager.java` | new: loads the XMLs, computes and sends the glow |
| `model/records/ArmorGlowTier.java` | new: one tier of the XML |
| `network/serverpackets/ExArmorGlow.java` | new: the packet |
| `aCis_datapack/data/xml/armorGlow.xml` | new: settings |
| `aCis_datapack/data/xml/armorGlowCustom.xml` | new: one color per enchant level (off by default) |
| `Player.java` | `broadcastUserInfo`, `sendInfo`, `deleteMe`: one call each |
| `EnterWorld.java` | sends the tiers and the player's own value |
| `GameServer.java` | loads the manager on startup |
| `AdminReload.java` | `//reload armorglow` |

Compile the gameserver. Then copy `armorGlow.xml` and `armorGlowCustom.xml` to `gameserver/data/xml/` on your server if your build doesn't do it.

### 2. Client

1. Copy `client/ArmorGlow.dll` and `client/ArmorGlow.ini` to the client `system` folder.
2. Add the DLL to the import table of `l2.exe`, so the game loads it at start (Python 3 and `pip install pefile` are needed):

   ```
   py -3 dll\tools\add_import.py "C:\path\to\client\system\l2.exe"
   ```

   - The script keeps a copy as `l2.exe.bak`.
   - It changes nothing if the import is already there.
   - It writes a new import table into the free space at the end of the last section of the exe. If that section is read only (like `.rsrc` in the original `l2.exe`) or has no room, it adds a new section (`.rimp`) for it. The original imports keep their addresses.
   - Give your players the patched `l2.exe`.

You can also load `ArmorGlow.dll` with any DLL loader your client already has. No function needs to be called; loading it is enough.

---

## Configuration

### `data/xml/armorGlow.xml` (server)

```xml
<settings enabled="true" slots="HEAD;GLOVES;CHEST;LEGS;FEET"/>

<tier enchant="8" colorMax="200,220,255,110" colorMin="140,180,255,0"
	intensity="1.0" extrusion="0.15" noiseScale="0.15" noiseSpeed="0.3"
	noiseSpeedZ="0.4" edgePeak="1.0" edgeCut="0.0"/>
```

| Attribute | Meaning |
|---|---|
| `enabled` | Turns the system on/off. |
| `slots` | Armor pieces that must be worn. The glow uses the lowest enchant among them. |
| `enchant` | Minimum value for the tier (up to 8 tiers). |
| `colorMax` | Color at the silhouette edge, `R,G,B,A` (0-255). The alpha scales the color. |
| `colorMin` | Color of the parts facing the camera, `R,G,B,A`. |
| `intensity` | Glow strength (the color is capped at 50% before this multiplier). Default `1.0`. |
| `extrusion` | How far the shell goes out of the piece (0 = stuck to it). Default `0.15`. |
| `noiseScale` | Size of the moving noise spots (smaller = smaller spots). Default `0.15`. |
| `noiseSpeed`, `noiseSpeedZ` | Speed of the noise. Defaults `0.3` and `0.4`. |
| `edgePeak` | Where the glow is strongest (1.0 = on the silhouette, 0.5 = further inside). Default `1.0`. |
| `edgeCut` | Cuts the weak glow (0.0 - 0.9; 0.3 keeps only the outline). Default `0.0`. |

Attributes after `colorMin` are optional. After editing, run **`//reload armorglow`** in game: the new tiers are sent to everyone online and every player's value is checked again.

The helmet can be part of `slots` (it counts for the value), but only boots, legs, chest and gloves glow.

### `data/xml/armorGlowCustom.xml` (server, optional)

One color for each enchant level, from +1 to +30: a full +4 set gets one color, +5 another, +6 another, and so on.

```xml
<settings enabled="false" intensity="1.0" extrusion="0.15" noiseScale="0.15" noiseSpeed="0.3" noiseSpeedZ="0.4" edgePeak="1.0" edgeCut="0.0"/>

<enchant level="4" colorMax="175,240,255,84" colorMin="137,233,255,0"/>
<enchant level="5" colorMax="170,255,255,85" colorMin="131,255,255,0"/>
<enchant level="6" colorMax="164,255,238,86" colorMin="126,255,231,0"/>
```

- `enabled="false"`: the file is ignored and the tiers of `armorGlow.xml` are used.
- `enabled="true"`: the `enchant` lines **replace** the tiers of `armorGlow.xml`. The `enabled` and `slots` settings of `armorGlow.xml` still apply.
- The attributes of `settings` (`intensity`, `extrusion`, `noiseScale`, `noiseSpeed`, `noiseSpeedZ`, `edgePeak`, `edgeCut`) are the defaults for every line. Any of them can be written on an `enchant` line to change that level only.

| Attribute | Meaning |
|---|---|
| `level` | Enchant level, 1 to 30. The lowest enchant among the pieces counts, as in `armorGlow.xml`. |
| `colorMax` | Color at the silhouette edge, `R,G,B,A` (0-255). |
| `colorMin` | Color of the parts facing the camera, `R,G,B,A`. |

A level without a line uses the line of the closest lower level. Below the first line there is no glow, so delete the +1, +2... lines to start the glow at a higher enchant. Above +30 the +30 line is used. The file ships with all 30 lines filled in, with a color scale from blue to purple.

This needs the current `ArmorGlow.dll`, which handles up to 32 tiers. An older DLL reads only the first 8: with it, everything above +8 keeps the +8 color.

### `system/ArmorGlow.ini` (client)

| Key | Meaning |
|---|---|
| `Enabled` | `0` turns the glow off on this client. |
| `Parts` | Bit mask of the pieces that glow: 1 boots, 2 legs, 4 chest, 8 gloves (15 = all). |
| `ActorFade` | `1` = the glow follows the character's fade-out transparency. |
| `Log` | `1` = writes `system/ArmorGlow.log` (hooks, first glow drawn, and why a draw was skipped). |

---

## Building the DLL

Needs [zig](https://ziglang.org) (used as a C compiler for 32-bit Windows) and Python 3. The shaders are compiled with the Windows `d3dcompiler_47.dll`.

```
cd dll
build.bat                              (only builds dll\ArmorGlow.dll)
build.bat "C:\path\to\client\system"   (builds and copies the DLL and the ini there)
```

If `zig` is not in the `PATH`, set `ZIG` to the full path of `zig.exe`.

| Path | Content |
|---|---|
| `src/main.c` | Entry point, `ArmorGlow.ini`, log, packet hook. |
| `src/glow.c` | Render hooks, capture of the native draw, glow pass. |
| `shaders/*.hlsl` | Vertex shaders (CPU and GPU skinning) and the pixel shader. `tools/mk_shaders.py` compiles them into `src/shaders.h`. |
| `tools/add_import.py` | Adds `ArmorGlow.dll` to the import table of `l2.exe`. |
| `minhook/` | MinHook, used for the function hooks. |

---

## Troubleshooting

Set `Log=1` in `ArmorGlow.ini` and check `system/ArmorGlow.log`:

| Log line | Meaning |
|---|---|
| `ready` | All hooks are in place. |
| `unknown D3DDrv.dll version, glow disabled` | The client has a different renderer build. |
| `video card without shader model 3.0` | The card can't run the glow shaders. |
| `first glowing piece found` / `first glow drawn` | The glow works. |
| `skipped: ...` | A draw that couldn't be reproduced, with the reason. |

If nothing glows and there is no `first glowing piece found` line, check two things:

- the server sent a value: all pieces of `slots` are worn and the lowest enchant reaches the first tier;
- `l2.exe` imports `ArmorGlow.dll`: the log file must exist at all.

---

## Credits

- [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause, see `dll/minhook/LICENSE.txt`). Changed here so `MH_EnableHook` enumerates only the threads of the game process (`NtGetNextThread`) instead of a Toolhelp snapshot of the whole system, which froze the game for ~100 ms per hook.
- 3D simplex noise from [webgl-noise](https://github.com/ashima/webgl-noise) by Ian McEwan / Ashima Arts (MIT).
