# Character script versions

Loads, swaps and edits character scripts (bbscript) without touching the game's files.
Code: `src/Game/Scripts/`, card on the Game page (`ScriptVersionsCard.cpp`).

**Status: never run in the game.** It builds, and it passes the tests in `tests/scripts` on the 70
real scripts of a community mod and against a simulated game. What it assumes of BBCF.exe comes
from the disassembly (`tools/bbcf_disasm`, build 11073075). Go through the checklist below first.

## Making a version

One folder per version in `BBCF_IM\ScriptVersions\`, with any of:

| File | What |
|---|---|
| `scr_XX.bin`, `scr_XXea.bin` | one script (character / its objects), as bbscript rebuilds it |
| `char_XX_scr.pac` | the whole script archive |
| `char_XX_col.pac` | the boxes (loaded with a battle, not swapped live) |
| `version.ini` | `name=`, `author=`, `notes=` |

Rules, checked before anything is used: every command is known and whole, every index entry points
at a state, the first block is the game's, and no state or subroutine of the game's is missing. To
remove a move, stop registering it and keep its state.

## How it works

- **Library**: puts the scripts in a copy of the game's archive, checks it, writes it to
  `BBCF_IM\cache\scripts\<sha256>.pac`. Folders are looked at once a second.
- **Preload** (training, local versus, agreed online matches): answers the game's own `CreateFileA`.
  The game opens a file for its size (returns to `0x45045E`), allocates, then opens it again on its
  reader thread (returns to `0x44FC96`). Both must be the same file or the read overruns the buffer,
  so the first open decides and holds the file.
- **Live swap** (training): calls the game's table builder `0x5821F0` on the new script, before the
  game's tick. Old scripts stay in memory until the battle is gone. Details in `ScriptHotSwap.h`.
- **Online**: both sides offer the SHA-256 of everything the version loads. Used only when equal, in
  a player room or lobby with nobody watching; never in ranked. After loading, both compare again
  and warn. Scripts are never sent.

## Limits

- Health, speeds and the move list are read when the character is created: next round.
- The common script (`scr_cmn`), effects, sprites and palettes are not versioned.
- A replay of a modified match only plays back with the same version chosen, and the Replay Theater
  always uses the game's own files for now. These matches are not uploaded.
- A spectator who joins after the match has started on an agreed version will desync.

## In-game checklist

In this order; `DEBUG.txt` has a `[Scripts]` line for each step.

1. No version chosen: training, versus, online all as before.
2. A version identical to the game's (its own `char_rg_scr.pac` copied in): training loads and plays.
3. 5A damage changed: seen in training, gone after choosing "Game's own" and reselecting.
4. A version **larger** than the original (one more state): loads. This is the size query at work.
5. Same character twice in a row, version changed in between: the second battle has the new one. If
   not, the game kept the file, and the preload has to drop it.
6. Live swap while standing, then during the move itself, then with a projectile out.
7. Save state before a swap, load it after. Rewind across a swap.
8. Mirror match; round restart after a swap (health and speeds change here).
9. Save the file while its version runs live: it swaps again.
10. Leave training after a swap, start another character, twenty times over.
11. Online, two PCs, player room: same version; different versions; one side without; ranked.
12. Frame history and the dummy's move list after a swap.
