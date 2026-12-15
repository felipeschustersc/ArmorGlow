# ArmorGlow

**Português** | [English](README.en.md)

Brilho de enchant nos sets de armadura para **aCis 409** (Lineage II Interlude).

Quando um jogador usa um set completo encantado até o nível configurado, aparece uma camada suave de luz em volta das peças da armadura. Um ruído animado corre sobre ela, e a parte mais forte fica na borda da silhueta. Todos os jogadores veem o brilho, não só o dono. Cada tier de enchant tem cor e ajustes próprios. Também dá para ligar uma configuração com uma cor para cada nível, de +1 a +30. Tudo pode ser mudado com o jogo rodando, sem reiniciar.

São duas partes:

| Parte | O que faz |
|---|---|
| **Servidor** (`server/ArmorGlow.diff`) | Calcula o valor de brilho de cada jogador e envia para ele e para todos que o veem. |
| **Cliente** (`client/ArmorGlow.dll`) | Lê esse pacote e desenha o brilho com shaders Direct3D 9 próprios. |

Não precisa mexer no `interface.u` nem em nenhum `.dat`.

---

## Como funciona

### Servidor

- O **valor de brilho** de um jogador é o **menor enchant** entre as peças obrigatórias (`slots` no `armorGlow.xml`). A calça não conta quando o peito é de corpo inteiro (full armor).
- Se faltar alguma peça, ou se o valor não chegar ao primeiro tier, o valor é 0 (sem brilho).
- O valor é enviado:
  - para o próprio jogador, ao entrar no mundo;
  - para o jogador e para quem está em volta, quando muda (equipar, desequipar, encantar). Cada envio de `UserInfo` confere se mudou;
  - para quem passa a ver o jogador (`Player.sendInfo`).
- A tabela de tiers (cores e valores do shader) vem do `armorGlow.xml`, ou do `armorGlowCustom.xml` quando ele está ligado. Ela é enviada ao entrar no mundo e de novo depois de `//reload armorglow`.
- O cliente escolhe o tier pelo valor: o maior tier cujo `enchant` foi alcançado.

### Pacote `ExArmorGlow`

`0xFE`, `H 0xA1`, `D 0x574C4741` ("AGLW"), `C tipo`, e depois:

| tipo | conteúdo |
|---|---|
| 0 - tiers | `C quantidade` (até 32), depois `quantidade` x { `D enchant`, `D colorMax (RGBA)`, `D colorMin (RGBA)`, `F intensity`, `F extrusion`, `F noiseScale`, `F noiseSpeed`, `F noiseSpeedZ`, `F edgePeak`, `F edgeCut` } |
| 1 - jogador | `D objectId`, `D valor` (0 = sem brilho) |

A DLL pega o pacote no `UNetworkHandler::AddNetworkQueue`, então a engine do cliente nunca o vê. Clientes sem a DLL recebem um pacote estendido desconhecido (não testado).

### Cliente (`ArmorGlow.dll`)

- O `USubSkeletalMeshInstance::Render` marca quando uma parte (botas, calça, peito, luvas) de um jogador com tier de brilho está sendo desenhada. O jogador é achado pelo `UNetworkHandler::GetUser`.
- O `FD3DRenderInterface::DrawPrimitive` e o `IDirect3DDevice9::DrawIndexedPrimitive` capturam esse desenho: matrizes, render states e estágios de textura.
- Logo depois do desenho normal, a mesma malha é desenhada de novo com os shaders do ArmorGlow:
  - uma casca empurrada para fora ao longo da normal;
  - mistura aditiva;
  - o alpha da própria peça, então recortes e transparências são respeitados;
  - uma cor que vai do `colorMin` (de frente para a câmera) ao `colorMax` (na silhueta), cortada por um ruído simplex animado.
- Funciona com `GPUAnimation=True` e `False`. Com o skin na placa de vídeo, as matrizes dos ossos são copiadas do shader de skin do jogo e o skin é refeito no shader do brilho.
- As sombras são ignoradas (`UShadowBitmapMaterial::Get`). Os recursos do device são liberados no `UD3DRenderDevice::Flush`.
- A DLL é carregada pelo `l2.exe` pela tabela de imports. Fora essa entrada de import no `l2.exe`, nenhum arquivo do jogo é alterado.

---

## Requisitos

- aCis 409 (o diff foi feito sobre um 409 limpo).
- Cliente Interlude com o `Engine.dll` / `D3DDrv.dll` comuns (renderizador Direct3D 9). A DLL confere a versão do `D3DDrv.dll` e se desliga se não reconhecer.
- Placa de vídeo com Shader Model 3.0.
- Windows 10/11 (a DLL usa o Universal C Runtime, que também existe no Windows 7/8 atualizado).

---

## Instalação

### 1. Servidor

Na pasta que contém `aCis_gameserver` e `aCis_datapack`:

```
git apply ArmorGlow.diff
```

Também dá para usar o Eclipse: *Team > Apply Patch* no workspace.

O patch:

| Arquivo | Mudança |
|---|---|
| `data/manager/ArmorGlowManager.java` | novo: lê os XMLs, calcula e envia o brilho |
| `model/records/ArmorGlowTier.java` | novo: um tier do XML |
| `network/serverpackets/ExArmorGlow.java` | novo: o pacote |
| `aCis_datapack/data/xml/armorGlow.xml` | novo: configuração |
| `aCis_datapack/data/xml/armorGlowCustom.xml` | novo: uma cor por nível de enchant (desligado por padrão) |
| `Player.java` | `broadcastUserInfo`, `sendInfo`, `deleteMe`: uma chamada em cada |
| `EnterWorld.java` | envia os tiers e o valor do próprio jogador |
| `GameServer.java` | carrega o manager na inicialização |
| `AdminReload.java` | `//reload armorglow` |

Compile o gameserver. Depois copie o `armorGlow.xml` e o `armorGlowCustom.xml` para `gameserver/data/xml/` do seu servidor, se o seu build não fizer isso.

### 2. Cliente

1. Copie `client/ArmorGlow.dll` e `client/ArmorGlow.ini` para a pasta `system` do cliente.
2. Adicione a DLL na tabela de imports do `l2.exe`, para o jogo carregá-la ao abrir (precisa de Python 3 e `pip install pefile`):

   ```
   py -3 dll\tools\add_import.py "C:\caminho\do\cliente\system\l2.exe"
   ```

   - O script guarda uma cópia como `l2.exe.bak`.
   - Não muda nada se o import já existir.
   - Ele grava uma tabela de imports nova no espaço livre do fim da última seção do exe. Se essa seção for só leitura (como a `.rsrc` do `l2.exe` original) ou não tiver espaço, ele cria uma seção nova (`.rimp`) para ela. Os imports originais mantêm os endereços.
   - Distribua o `l2.exe` alterado para os seus jogadores.

Também dá para carregar o `ArmorGlow.dll` com qualquer loader de DLL que o seu cliente já tenha. Nenhuma função precisa ser chamada; basta a DLL ser carregada.

---

## Configuração

### `data/xml/armorGlow.xml` (servidor)

```xml
<settings enabled="true" slots="HEAD;GLOVES;CHEST;LEGS;FEET"/>

<tier enchant="8" colorMax="200,220,255,110" colorMin="140,180,255,0"
	intensity="1.0" extrusion="0.15" noiseScale="0.15" noiseSpeed="0.3"
	noiseSpeedZ="0.4" edgePeak="1.0" edgeCut="0.0"/>
```

| Atributo | Significado |
|---|---|
| `enabled` | Liga/desliga o sistema. |
| `slots` | Peças que precisam estar equipadas. O brilho usa o menor enchant entre elas. |
| `enchant` | Valor mínimo do tier (até 8 tiers). |
| `colorMax` | Cor na borda da silhueta, `R,G,B,A` (0-255). O alpha escala a cor. |
| `colorMin` | Cor das partes viradas para a câmera, `R,G,B,A`. |
| `intensity` | Força do brilho (a cor é limitada a 50% antes deste multiplicador). Padrão `1.0`. |
| `extrusion` | Quanto a casca sai para fora da peça (0 = colada). Padrão `0.15`. |
| `noiseScale` | Tamanho das manchas do ruído (menor = manchas menores). Padrão `0.15`. |
| `noiseSpeed`, `noiseSpeedZ` | Velocidade do ruído. Padrões `0.3` e `0.4`. |
| `edgePeak` | Onde o brilho é mais forte (1.0 = na silhueta, 0.5 = mais para dentro). Padrão `1.0`. |
| `edgeCut` | Corta o brilho fraco (0.0 - 0.9; 0.3 deixa só o contorno). Padrão `0.0`. |

Os atributos depois do `colorMin` são opcionais. Depois de editar, use **`//reload armorglow`** no jogo: os tiers novos vão para todos que estão online e o valor de cada jogador é conferido de novo.

O elmo pode estar nos `slots` (conta para o valor), mas só botas, calça, peito e luvas brilham.

### `data/xml/armorGlowCustom.xml` (servidor, opcional)

Uma cor para cada nível de enchant, de +1 a +30: set todo +4 com uma cor, +5 com outra, +6 com outra, e assim por diante.

```xml
<settings enabled="false" intensity="1.0" extrusion="0.15" noiseScale="0.15" noiseSpeed="0.3" noiseSpeedZ="0.4" edgePeak="1.0" edgeCut="0.0"/>

<enchant level="4" colorMax="175,240,255,84" colorMin="137,233,255,0"/>
<enchant level="5" colorMax="170,255,255,85" colorMin="131,255,255,0"/>
<enchant level="6" colorMax="164,255,238,86" colorMin="126,255,231,0"/>
```

- `enabled="false"`: o arquivo é ignorado e valem os tiers do `armorGlow.xml`.
- `enabled="true"`: as linhas `enchant` **substituem** os tiers do `armorGlow.xml`. O `enabled` e os `slots` do `armorGlow.xml` continuam valendo.
- Os atributos do `settings` (`intensity`, `extrusion`, `noiseScale`, `noiseSpeed`, `noiseSpeedZ`, `edgePeak`, `edgeCut`) são o padrão de todas as linhas. Qualquer um deles pode ser escrito numa linha `enchant` para mudar só aquele nível.

| Atributo | Significado |
|---|---|
| `level` | Nível de enchant, de 1 a 30. Conta o menor enchant entre as peças, como no `armorGlow.xml`. |
| `colorMax` | Cor na borda da silhueta, `R,G,B,A` (0-255). |
| `colorMin` | Cor das partes viradas para a câmera, `R,G,B,A`. |

Um nível sem linha usa a linha do nível de baixo mais próximo. Abaixo da primeira linha não há brilho, então apague as linhas +1, +2... para o brilho começar num enchant maior. Acima de +30 vale a linha +30. O arquivo já vem com as 30 linhas preenchidas, numa escala de cores do azul ao roxo.

Esta configuração precisa da `ArmorGlow.dll` atual, que aceita até 32 tiers. Uma DLL antiga só lê os 8 primeiros: com ela, tudo acima de +8 fica com a cor do +8.

### `system/ArmorGlow.ini` (cliente)

| Chave | Significado |
|---|---|
| `Enabled` | `0` desliga o brilho neste cliente. |
| `Parts` | Máscara de bits das peças que brilham: 1 botas, 2 calça, 4 peito, 8 luvas (15 = todas). |
| `ActorFade` | `1` = o brilho acompanha a transparência do personagem quando ele some (fade). |
| `Log` | `1` = grava `system/ArmorGlow.log` (hooks, primeiro brilho desenhado e o motivo de cada desenho ignorado). |

---

## Compilando a DLL

Precisa do [zig](https://ziglang.org) (usado como compilador C para Windows 32 bits) e do Python 3. Os shaders são compilados com o `d3dcompiler_47.dll` do Windows.

```
cd dll
build.bat                                   (só compila o dll\ArmorGlow.dll)
build.bat "C:\caminho\do\cliente\system"    (compila e copia a DLL e o ini para lá)
```

Se o `zig` não estiver no `PATH`, defina a variável `ZIG` com o caminho completo do `zig.exe`.

| Caminho | Conteúdo |
|---|---|
| `src/main.c` | Entrada, `ArmorGlow.ini`, log, hook do pacote. |
| `src/glow.c` | Hooks de render, captura do desenho original, passada do brilho. |
| `shaders/*.hlsl` | Vertex shaders (skin na CPU e na placa) e o pixel shader. O `tools/mk_shaders.py` compila para `src/shaders.h`. |
| `tools/add_import.py` | Adiciona o `ArmorGlow.dll` na tabela de imports do `l2.exe`. |
| `minhook/` | MinHook, usado nos hooks de funções. |

---

## Problemas comuns

Coloque `Log=1` no `ArmorGlow.ini` e veja o `system/ArmorGlow.log`:

| Linha no log | Significado |
|---|---|
| `ready` | Todos os hooks estão no lugar. |
| `unknown D3DDrv.dll version, glow disabled` | O cliente tem outra versão do renderizador. |
| `video card without shader model 3.0` | A placa não roda os shaders do brilho. |
| `first glowing piece found` / `first glow drawn` | O brilho está funcionando. |
| `skipped: ...` | Um desenho que não pôde ser reproduzido, com o motivo. |

Se nada brilhar e não houver a linha `first glowing piece found`, confira duas coisas:

- o servidor enviou um valor: todas as peças de `slots` estão equipadas e o menor enchant chega ao primeiro tier;
- o `l2.exe` importa o `ArmorGlow.dll`: o arquivo de log precisa existir.

---

## Créditos

- [MinHook](https://github.com/TsudaKageyu/minhook), de Tsuda Kageyu (BSD 2-Clause, veja `dll/minhook/LICENSE.txt`). Alterado aqui para o `MH_EnableHook` percorrer só as threads do processo do jogo (`NtGetNextThread`), em vez de uma lista Toolhelp de todas as threads do sistema, que congelava o jogo por ~100 ms a cada hook.
- Ruído simplex 3D do [webgl-noise](https://github.com/ashima/webgl-noise), de Ian McEwan / Ashima Arts (MIT).
