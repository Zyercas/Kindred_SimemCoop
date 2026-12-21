# End-to-end check without the real game: the launcher injects kindred.dll into the stand-in
# DarkSoulsII.exe (tests/fake_game.cpp), which writes a save and looks up the official servers.
# Usage: pwsh scripts/e2e.ps1 [-BuildDir build/mingw]
param([string]$BuildDir = "build/mingw")

$ErrorActionPreference = "Stop"
$e2e = Join-Path $BuildDir "e2e"
if (-not (Test-Path (Join-Path $e2e "kindred_launcher.exe"))) {
    Write-Error "No $e2e\kindred_launcher.exe: build first (cmake --build --preset mingw)."
}

Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $e2e "saves"), (Join-Path $e2e "fake_game_result.txt")
$env:KINDRED_NO_PROMPTS = "1"  # the stand-in exe isn't 1.03: skip the launcher's version warning
$launcher = Start-Process -FilePath (Join-Path $e2e "kindred_launcher.exe") -WorkingDirectory $e2e -PassThru -Wait
Remove-Item Env:KINDRED_NO_PROMPTS

$resultFile = Join-Path $e2e "fake_game_result.txt"
for ($i = 0; $i -lt 50 -and -not (Select-String -Quiet -Path $resultFile -Pattern "^done=1" -ErrorAction SilentlyContinue); $i++) {
    Start-Sleep -Milliseconds 200
}

$expected = @(
    "write_save=1", "attr_vanilla_name=1", "getaddrinfo_official=11001", "getaddrinfo_localhost=0",
    "GetAddrInfoW_official=11001", "gethostbyname_official=null err=11001", "done=1")
$actual = if (Test-Path $resultFile) { @(Get-Content $resultFile) } else { @() }
$saves = @(Get-ChildItem -Name (Join-Path $e2e "saves") -ErrorAction SilentlyContinue)

$ok = ($launcher.ExitCode -eq 0) -and (($actual -join "`n") -eq ($expected -join "`n")) -and
      ($saves.Count -eq 1) -and ($saves[0] -eq "DS2SOFS0001.kc2")
if ($ok) {
    Write-Host "e2e OK"
    exit 0
}
Write-Host "e2e FAILED (launcher exit $($launcher.ExitCode))"
Write-Host "result file:"; $actual | ForEach-Object { Write-Host "  $_" }
Write-Host "saves: $($saves -join ', ')"
Write-Host "log: $e2e\kindred\kindred.log"
exit 1
