# Script version tests

    tests\scripts\run.ps1 -Files <folder with char_XX_scr.pac files>

Needs Visual Studio 2022 with the C++ tools, not the game. Runs under AddressSanitizer.

- `script_tests`: archives, script parsing and comparing (damaged input included), the online
  agreement with delays, the editor's command table, the move viewer's frame data on moves written
  for it. With `-Files`, also every real script there.
- `sim_tests` (only with `-Files`, which needs the scripts of `rg`, `jn`, `es`, `ha`, `e0`
  and the boxes of `es`, `ha`, `e0`): the library, the preload, the live
  swap, the box editor, the move viewer (six normals of `es` and `ha` against their known frame
  data, a projectile
  and its edits in the script of the objects, a landing) and the rules against a stand-in for the game's memory. It cannot tell whether BBCF.exe really looks like
  that: `docs/ScriptVersions.md` has the list to go through in the game.

`rule_places.txt` holds the instructions `SystemRules.cpp` changes, encoded from the disassembly.
`opcode_sizes.txt` is (command, size) as listed by the bbscript project's BBCF database. In the game
the sizes come from BBCF.exe itself.
