# Builds and runs the script tests: tests\scripts\run.ps1 [-Files <folder with char_XX_scr.pac>] [-Only <test>]
param([string]$Files = "", [ValidateSet("", "script_tests", "sim_tests")][string]$Only = "")
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$out = "$root\build\script_tests"
New-Item -ItemType Directory -Force $out | Out-Null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -version "[17.0,18.0)" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio 2022 with the C++ tools was not found" }
$common = "src\Game\Scripts\ScriptFormat.cpp", "src\Game\Scripts\ScriptTuner.cpp", "src\Game\Scripts\MoveCard.cpp", "depends\miniz\miniz.c"
$tests = @{
	script_tests = @("tests\scripts\script_tests.cpp", "tests\scripts\stubs.cpp") + $common
	sim_tests = @("tests\scripts\sim_tests.cpp", "src\Game\Scripts\ScriptLibrary.cpp", "src\Game\Scripts\ScriptPreload.cpp",
		"src\Game\Scripts\ScriptHotSwap.cpp", "src\Game\Scripts\SystemRules.cpp", "src\Game\Scripts\BoxEditor.cpp", "src\Game\Player.cpp") + $common
}
$includes = ("src", "depends\imgui", "depends\miniz", "depends\detour", "depends\directx_sdk\Include",
	"depends\steam_api\public\steam", "depends\miniaudio" | ForEach-Object { "/I`"$root\$_`"" }) -join " "
$failed = 0
# The simulation needs real scripts.
foreach ($test in @("script_tests") + @(if ($Files) { "sim_tests" })) {
	if ($Only -and $test -ne $Only) { continue }
	$sources = $tests[$test] | ForEach-Object { "`"$root\$_`"" }
	$run = ".\$test.exe `"$root\tests\scripts\opcode_sizes.txt`""
	if ($Files) { $run += " `"$Files`"" }
	if ($test -eq "sim_tests") {
		$work = "$out\game"
		if (Test-Path $work) { Remove-Item -Recurse -Force $work }
		New-Item -ItemType Directory $work | Out-Null
		$run += " `"$work`" `"$root\tests\scripts\rule_places.txt`""
	}
	New-Item -ItemType Directory -Force "$out\$test" | Out-Null
	# Through a file: PowerShell 5.1 does not pass nested quotes to cmd intact.
	@"
@call "$vs\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul
@cd /d "$out\$test"
@cl /nologo /MP4 /W3 /EHsc /Zi /Od /MT /fsanitize=address /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS $includes $($sources -join ' ') /Fe:$test.exe /link /LIBPATH:"$root\depends\directx_sdk\Lib\x86" /LIBPATH:"$root\depends\steam_api\redistributable_bin" || exit /b 1
@$run
"@ | Set-Content -Encoding Default "$out\$test.cmd"
	& "$out\$test.cmd"
	if ($LASTEXITCODE) { $failed = 1 }
}
exit $failed
