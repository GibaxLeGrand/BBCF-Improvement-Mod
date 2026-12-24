# Script version tests

    tests\scripts\run.ps1 -Files <folder with char_XX_scr.pac files>

Needs Visual Studio 2022 with the C++ tools, not the game. Runs under AddressSanitizer.

- `script_tests`: archives, script parsing and comparing (damaged input included), the online
  agreement with delays, the editor's command table. With `-Files`, also every real script there.
- `sim_tests` (only with `-Files`, which needs `rg` and `jn`): the library, the preload and the live
  swap against a stand-in for the game's memory. It cannot tell whether BBCF.exe really looks like
  that: `docs/ScriptVersions.md` has the list to go through in the game.

`opcode_sizes.txt` is (command, size) as listed by the bbscript project's BBCF database. In the game
the sizes come from BBCF.exe itself.
