# Diablo VR for Meta Quest (standalone)

**Diablo (1996)** running natively on the Meta Quest 3 / 3S / 2 / Pro, built on
[DevilutionX](https://github.com/diasurgical/devilutionX) 1.5.5 with an OpenXR layer of its own.
No PC is needed to play.

![Adria's hut on the tabletop](docs/quest/town.jpg)

| ![The Cathedral](docs/quest/cathedral.jpg) | ![Hell](docs/quest/hell.jpg) |
|---|---|

*[Leia em português](#português)*

> **The game data is not included.** You need `DIABDAT.MPQ` from your own copy of Diablo
> (the original CD, or [GOG](https://www.gog.com/game/diablo)). Without it, the installer can
> set up the free shareware demo, which has the start of the game.

## What it does

Three ways to see the game, changed in the menu (**Menu button > VR > View**):

- **Diorama**: the game becomes a board on your table, in mixed reality. The town and the four
  dungeons are 3D models painted with the game's own art; heroes and monsters stand on the board
  like paper miniatures. The board turns, and the inventory, map and other panels float around it.
- **Big screen**: a curved screen in a crypt lit by candles.
- **Old PC**: a small CRT monitor on a desk.

Also: Touch controls with a guide shown on the controllers, every button can be changed in the
game, an on-screen keyboard for the hero's name, and VR menus in English and Portuguese.

## Installing (Windows)

1. Turn on **developer mode** for the headset, in the Meta Horizon phone app.
2. Download `DiabloVR-Quest-Installer-*.zip` from
   [Releases](https://github.com/vcmatias/DiabloVR-Quest/releases/latest) and extract it.
3. Connect the Quest to the PC with the USB cable and double-click **`Instalar-DiabloVR.bat`**.
   Accept *Allow USB debugging* inside the headset if it asks.

The installer puts the game on the headset, looks for `DIABDAT.MPQ` on the PC (GOG folder, CD
drive, Downloads, or an `.iso` of the CD), copies it, and opens the game. Afterwards the game is in
*Library > Unknown Sources*. To update, run the installer of the new version: saved games stay on
the Quest, and a copy goes to `Documents\DiabloVR-saves`.

Windows may warn that the file comes from the internet: *More info > Run anyway*. The installer is
a plain text script ([`installer/instalador.ps1`](installer/instalador.ps1)). If adb is missing on
the PC, it downloads Google's platform-tools.

### Without the installer (Mac, Linux, SideQuest)

```sh
adb install -r DiabloVR-Quest-v40.apk
# open the game once in the headset, so it creates its folder, and close it. Then:
adb push DIABDAT.MPQ /sdcard/Android/data/org.diasurgical.devilutionx.questvr/files/DIABDAT.MPQ
```

## Controls

| Button | On its own | Holding the left grip | Holding the right grip |
|---|---|---|---|
| Left stick | Walk | Walk | Walk |
| Right stick | Turn / raise the view | Distance / size | Tilt, curve (diorama: turn the board) |
| Right trigger | Attack / talk | Choose spell | Quick spell 6 |
| Left trigger | Cast spell | Zoom | Quick spell 5 |
| A | Pick up / open | Inventory | Quick spell 1 |
| B | Close / spell list | Character | Quick spell 2 |
| X | Health potion | Quests | Quick spell 3 |
| Y | Mana potion | Spell book | Quick spell 4 |
| Left stick click | Automap | Help | Stand ground |
| Right stick click | Show items | Keep items shown | Belt item 1 |
| Menu | Game menu | Quick save | Quick load |

- Point the right controller at the game to move the cursor. The pen on it can also touch the menus.
- **Right grip** while pointing at a panel or the map: drag it anywhere.
- Double-tap a grip to show or hide the guide. Both grips + left trigger: view back to its place.
- In menus, A or the trigger confirms and B goes back.
- Change any button in **Menu > VR > Change Controls**.

## Known limits

- Tested on the Quest 3 and with Diablo; Hellfire was not tested.
- The town and dungeon models only appear in the diorama.

## Building

Linux, with JDK 17+, Python 3, git and the Android SDK (`platforms;android-36`,
`build-tools;35.0.0`, `cmake;3.31.6`, `ndk;28.0.13004108`):

```sh
quest/tools/fetch_deps.sh "$HOME/questvr-deps"     # libraries at fixed versions, with our patches
export QUESTVR_DEPS="$HOME/questvr-deps" ANDROID_HOME=/path/to/android-sdk
cd android-project && ./gradlew assembleRelease -PQUESTVR_VERSION=40
```

The APK comes out in `android-project/app/build/outputs/apk/release/`, signed with your debug key
(or with the keystore in `QUESTVR_KEYSTORE`). An APK signed with another key cannot update the one
from Releases.

| Path | Contents |
|---|---|
| `Source/platform/android/quest_vr*` | OpenXR, the three views, Touch input, guide, VR menu |
| `Source/engine/render/scrollrt.cpp`, `town_bake.*`, `dungeon_kit.*` | The diorama: town and dungeons in 3D, painted with the game's tiles |
| `tools/townmodels`, `tools/dungeonkit` | Generators of the 3D models |
| `quest/patches` | Changes to SDL2 (sound output) and SDL_audiolib |
| `installer` | The Windows installer |

The first commit is DevilutionX 1.5.5 as published; the second holds everything this port changes.
The original DevilutionX readme is in [docs/README-devilutionx.md](docs/README-devilutionx.md).

## Licence and credits

- Diablo is by Blizzard North; Diablo © 1996 Blizzard Entertainment. This project is unofficial and
  has no ties to Blizzard. The game data is not part of it.
- [DevilutionX](https://github.com/diasurgical/devilutionX) by GalaXyHaXz and the Devilution team.
  It and the changes here are under the [Sustainable Use License](LICENSE.md): **free of charge and
  non-commercial use only**.
- The town uses **"Tristram (1996) clay 3D model" by Brutal Diablo**
  ([brutaldiablo.com](https://brutaldiablo.com)), [CC BY-NC 4.0](https://creativecommons.org/licenses/by-nc/4.0/).
  Changed here: placed on the game's tile grid, split by building, painted with the game's art.
- DejaVu fonts; stb_truetype by Sean Barrett; OpenXR loader by Khronos (Apache 2.0).

---

## Português

**Diablo (1996)** rodando direto no Meta Quest 3 / 3S / 2 / Pro, sem PC, a partir do DevilutionX
1.5.5. Três visões: **diorama** (o jogo vira um tabuleiro na sua mesa, em realidade mista, com a
vila e as quatro masmorras em 3D), **telão** e **PC antigo**.

**Os arquivos do jogo não vêm junto.** Use o `DIABDAT.MPQ` da sua cópia do Diablo (CD ou
[GOG](https://www.gog.com/game/diablo)). Sem ele, o instalador oferece a demonstração gratuita.

### Instalar (Windows)

1. Ative o **modo desenvolvedor** do headset, no app Meta Horizon do celular.
2. Baixe `DiabloVR-Quest-Installer-*.zip` em
   [Releases](https://github.com/vcmatias/DiabloVR-Quest/releases/latest) e extraia.
3. Ligue o Quest ao PC pelo cabo USB e dê dois cliques em **`Instalar-DiabloVR.bat`**. Aceite
   *Permitir depuração USB* dentro do headset, se aparecer.

O instalador põe o jogo no headset, procura o `DIABDAT.MPQ` no PC (pasta do GOG, CD, Downloads ou
um `.iso` do CD), copia e abre o jogo. Depois, ele fica em *Biblioteca > Fontes desconhecidas*. Para
atualizar, rode o instalador da versão nova: os saves continuam no Quest, e uma cópia vai para
`Documentos\DiabloVR-saves`. Se o Windows avisar que o arquivo veio da internet: *Mais informações >
Executar assim mesmo*.

Os controles estão na tabela acima e no guia dentro do jogo; troque qualquer botão em **Menu > VR >
Alterar Controles**. O idioma dos menus VR fica em **Menu > VR > Idioma**.

Uso gratuito e não comercial, conforme as licenças acima.
