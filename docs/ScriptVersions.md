# Character script versions

Loads, swaps and edits character scripts (bbscript), hitboxes and hurtboxes, the common script and
some battle rules, without touching the game's files.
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
| `char_XX_col.pac` | all its boxes |
| `col_XX\*.jonbin` | the boxes of some sprites only, named as in the archive |
| `scr_e0ea.bin`, `char_e0_scr.pac`, `char_e0_col.pac` | the common script and its boxes: `BurstObj`, `GoldBurst`, Barrier, freezing, Guard Crush effects |
| `extend.ini` | battle rules, for both sides (below) |
| `version.ini` | `name=`, `author=`, `notes=` |

Rules, checked before anything is used: every command is known and whole, every index entry points
at a state, the first block is the game's, and no state or subroutine of the game's is missing. To
remove a move, stop registering it and keep its state.

A box file must be whole (its counts add up to its size), and no sprite may lose its boxes.

### `extend.ini`

One `key = numbers` per line; what is left out stays the game's. Values are the game's own. In place of
the numbers, `default` is the game's, a switch (0 or 1) also takes `yes` and `no`, and a few rules have
words of their own (below).

| Key | Numbers |
|---|---|
| `level_damage` | 300, 300, 500, 700, 800, 1000 (attack level 0 to 5, when a move does not say) |
| `level_hitstop` | 8, 9, 10, 11, 12, 13 |
| `level_hitstun` | 10, 12, 14, 17, 19, 21 (counter hit: x1.2 + 2) |
| `level_untech` | 10, 12, 14, 17, 19, 21 (counter hit: x1.6 + 4) |
| `level_blockstun` | 9, 11, 13, 16, 18, 20 |
| `level_air_push_x`, `level_air_push_y` | 5000 to 5600, 23000 to 28000 |
| `decay_time` | 120, 300, 480, 660: combo time up to which each decay step lasts |
| `decay_loss` | 0, 2, 5, 10, 9999: hitstun and untechable time lost at each step |
| `starter_time` | 240, 120, 60, 0, 0: combo time a very short / short / normal / long / very long starter begins with |
| `heat_cooldown` | 180 |
| `barrier_danger` | 900 |
| `barrier_regen` | 16 (every 10 frames) |
| `overdrive_regen` | 10, 15, 20 (health above 50%, above 35%, below) |
| `level_guard_crush` | 16, 18, 20, 22, 24, 26: guard crush time, when a move does not say |
| `level_proration` | 75, 80, 85, 89, 92, 94 (%), from the next round |
| `heat_gain` | 360, 200, 90, 50: attacker on hit, defender on hit, attacker on block, defender on block |
| `heat_low_health` | 1100: Heat every frame below 30% health, 1000 = 1 out of 10000 |
| `rapid_cancel_cost` | 5000 out of 10000: what it needs and what it takes |
| `active_flow_time` | 10 (seconds) |
| `active_flow_proration` | 10: added to the proration (%) of hits made in Active Flow |
| `active_flow_overdrive` | 40: Overdrive regained in Active Flow, 10 = the normal speed |
| `air_ib_options` | 0. 1: an instant block in the air gives back the air jumps and air dashes |
| `air_tech_options` | 0. 1: an air tech gives back the air jumps and air dashes |
| `blockstun_burst` | 0. 1: in blockstun, D with two of A, B, C held bursts, above Barrier (A+B held, then D); A+B+C+D there stays the Overdrive |
| `proximity_guard` | 400000: how near (across and up, 1000 = 1 pixel) an attack makes the defender guard while holding back. `extend` = 300000; 0, less, or nothing after `=`: never |
| `burst_active_flow` | 0. 1: a burst only resets the Active Flow progress instead of also forbidding Active Flow for the round |

Supers and Crush Triggers pay their Heat in the character's own script ("add heat", 2058), so that is
where to change what they take. What they need first (25 or 50) is a condition of the move.

`air_ib_options`, `air_tech_options` and `blockstun_burst` are not numbers of the game's: while one is 1,
an instruction of the game's becomes a jump to a few lines of the mod's (0x00578C02, where the hit
processing marks an instant block; 0x005B961C, where the tech check picks the air tech's direction;
0x005B6E5B, where the burst check refuses a player who is guarding); at 0 the game's bytes are written back. The first two do
what `ResetAirJumpCount` (22000) and `ResetAirDashCount` (22002) do. The burst check runs every frame in blockstun,
after the Overdrive one, but refuses while guarding (+0x25C bit 0x800000, back held) and outside hitstun:
`blockstun_burst` goes past both when, in blockstun, D was pressed 2 to 30 frames ago and exactly two of A,
B, C are held. A+B held for Barrier then D bursts; A+B+C+D, even with C a frame late, stays the Overdrive.

These numbers are in BBCF.exe's code. Some are in its table of parameters
(0x009E2720, 56 bytes each: name, value, default). Before anything is written, every place is checked
against the disassembly; a rule that does not match is not offered. The values of `level_hitstun` are the one
thing not read there (they are in the data section): they are the community's, and the rule switches
itself off if the game has others.

## The move viewer

"Moves", in training, next to "Edit numbers": one move at a time (623C, j.623C and 623D are three
entries), its frame data worked out from the script, and edited in place.

- The list gives the input when the script registers one, and always the state's name. "Move on
  screen" opens what the character is doing.
- White boxes are numbers written in the move: type, leave the box, it runs. Grey numbers are
  defaults (hover: where from). "+" writes one in the move so it can be edited; the hits after it
  take it too. Where that is not possible, hovering the "+" says why.
- Startup, active and recovery are not in the script: they are the lengths of the sprites. - and +
  change the longest sprite of that part (hover: which). The strip below has the length of each one.
- A move that leaves the ground and lands: the frame of landing is worked out from the speeds and the
  gravity it sets, so recovery and on block are numbers ("39 (landing 19)"). Changing a sprite before
  the jump, a speed or a gravity moves the landing with it.
- What a move creates and that hits has its own columns, in gold with the object's name: the frame it
  is created on, its startup counted from the start of the move, its values. Editing one, or "+",
  writes in the script of the objects: every move that creates it changes. "On block, point blank" is
  the projectile blocked on its first active frame; from further away it is better for the attacker.
- Clicking a sprite opens its boxes. The pictures are its hurtboxes and hitboxes, not the drawing.
- Under the frame bar: white = invincible, purple = guard point, yellow = cancel window.
- It shares its working copy with "Edit numbers": undo and save count for both.

**Conditions.** A script can check things only the game knows. What is not known counts as false,
the values left aside are listed under "Other values in this move", and a warning says when the
frames depend on it (then no number on block). Tick a variable to see the other case. The scripts of the Generations
mod need `var 11` at 9 (Rachel: `var 10`), the current version of the game.

What the numbers rest on:

- Read in BBCF.exe: the defaults by attack level, +2 hitstun when crouching, counter hit x1.2 + 2
  (untechable time x1.6 + 4), +2 blockstun in the air, 20 invincible frames for the counter assault.
- Read in BBCF.exe, the height: each frame the script runs, then the character moves by its speed,
  then the gravity is taken off the speed (not on the frame it leaves the ground); it has landed when
  it is at the ground with a speed below 0, and the landing part starts on the next frame. 1043 is
  the character's own gravity (12011, 1800 if none). Hitstop stops the script and the fall together.
- Read in BBCF.exe, the objects: one created runs its first frame at once, so its frame 1 is the frame
  that creates it. The version of the game (`var 10`, `var 11`) is assumed for them too.
- On block: the last hit, blocked on the ground on its first active frame.
- Checked against Dustloop only: `landingStiffTime` N is N - 1 frames.
- The starter rating of a move that has none is not known: "?".

No number rather than a wrong one:

- Landing, so "until landing + N": moves from the air, or that the move list does not register from the
  ground; a movement command the card does not follow, or one behind a condition; another event that
  may come first. On block also when touching the opponent changes the jump.
- Startup of an object: when the move changes it once made or signals it, when it checks something each
  frame before it hits, or when a super flash comes in between. "On block, point blank" needs a single
  object, created once, with one hit.
- An object created only on a condition or by an event is listed with it, without its hits. The hits
  of objects of the common script (4004) are not read. Objects made by objects are followed, four deep.

Not there: editing the guard and the attribute.

## The box editor

"Edit boxes", in training, next to "Edit numbers". It starts from the boxes that run now, a swapped
version's included.

- "Sprite on screen" opens the one the character shows: pause on the frame to change first.
- Drag a box to move it, a corner to resize it, or type its numbers. X and Y count from the feet:
  negative X is in front, negative Y is up.
- "Copy" and "Paste" carry the boxes to the move's other sprites: each has its own.
- With the hitbox overlay on, edits show on the character at once. The game takes them the next time
  the sprite appears.
- "Save as a version" writes `col_XX\*.jonbin`, only the sprites that differ from the game's. It never
  adds to a version that already has boxes for this character.

A hitbox only hits while the script has the attack on. Boxes other than hurtboxes and hitboxes
(attachment points) are kept as they are and not shown.

## How it works

- **Library**: puts the scripts in a copy of the game's archive, checks it, writes it to
  `BBCF_IM\cache\scripts\<sha256>.pac`. Folders are looked at once a second.
- **Preload** (training, local versus, agreed online matches): answers the game's own `CreateFileA`.
  The game opens a file for its size (returns to `0x45045E`), allocates, then opens it again on its
  reader thread (returns to `0x44FC96`). Both must be the same file or the read overruns the buffer,
  so the first open decides and holds the file.
- **Live swap** (training): calls the game's table builder `0x5821F0` on the new script, before the
  game's tick. Old scripts stay in memory until the battle is gone. Details in `ScriptHotSwap.h`.
- **Boxes, live**: the game looks a sprite's boxes up by name in the archive (file slots `0x47`,
  `0x53`, `0x62`) at every sprite change. The swap changes the offsets in that archive's directory,
  not the slot: the game frees the slot's memory itself. Sprites without boxes in the loaded
  archive cannot get any until the next battle.
- **Common script, live**: script index 2, same calls as a character's.
- **Rules**: written when a battle starts to load, put back when it ends (`SystemRules.cpp`).
- **Online**: both sides offer the SHA-256 of everything the version loads. Used only when equal, in
  a player room or lobby with nobody watching; never in ranked. After loading, both compare again
  and warn. Scripts are never sent.

## Limits

- Health, speeds and the move list are read when the character is created: next round.
- Other rules (burst, same move proration, the 25 / 50 / 100 Heat conditions of moves, the tag mode) are
  code, not numbers in one place: each needs its own work.
- Effects, sprites and palettes are not versioned.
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
13. "Edit rules" lists all 22 rules. Fewer: `DEBUG.txt` says which place did not match.
14. A bigger 5A hitbox, live, with the hitbox overlay on: the overlay and the hit both follow. Back
    to "As loaded", then leave training.
15. A version with only boxes, loaded with a battle, then the next battle without it.
16. `heat_cooldown`, `level_blockstun` and `decay_time` changed: the effect in training, then nothing
    left of it in the next battle and in a replay.
17. `rapid_cancel_cost` at 2500: possible from 25 Heat, and takes 25. `heat_gain` doubled: the gauge.
18. The box editor: move, resize, add, paste, undo, save, load the saved version. The view faces the
    same way as the character, on both sides, and the overlay's boxes match it.
19. Edit boxes and numbers of the same character, undo one: the other stays.
20. The move viewer on a 5A: startup, active, recovery and on block against the frame history. Then a
    sprite made longer, a hitstun added with "+", undone.
    Then a rising move (Ragna's 623C: recovery 39, on block -28) and a projectile (Es's 236A: startup
    15, -8 point blank), and the damage of that projectile changed from the move's card.
21. The move viewer with "Edit numbers" and "Edit boxes" open on the same character: all three follow.
22. The common script with another `BurstObj` damage: loads (this confirms the file is `char_e0_scr.pac`).
