param(
    [ValidateSet("install", "uninstall", "status", "collect-log")]
    [string]$Action = "status",
    [ValidateSet("debug", "auto")]
    [string]$Edition = "debug",
    [string]$GameDir = "d:\心灵终结",
    [switch]$WithMap
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuiltDebugDll = Join-Path $Root "build\x86-release\SmartFireControl.dll"
$BuiltAutoDll  = Join-Path $Root "build\x86-release\SmartFireControl_Auto.dll"
$BuiltDll      = if ($Edition -eq "auto") { $BuiltAutoDll } else { $BuiltDebugDll }
$TargetDll     = Join-Path $GameDir "SmartFireControl.dll"
$StrayAutoDll  = Join-Path $GameDir "SmartFireControl_Auto.dll"
$GameLog       = Join-Path $GameDir "SmartFireControl.log"
$SyringeLog    = Join-Path $GameDir "syringe.log"
$TestMapSrc    = Join-Path $Root "tools\maps\test2_mp.map"
$TestMapDst    = Join-Path $GameDir "Maps\Custom\test2_mp.map"
$CollectedLogDir = Join-Path $Root "build\logs"

switch ($Action) {
    "install" {
        if (-not (Test-Path $BuiltDll)) {
            throw "Built DLL not found: $BuiltDll. Run scripts\build_x86.bat first."
        }
        if (-not (Test-Path $GameDir)) {
            throw "Game directory not found: $GameDir"
        }

        Write-Host "[VERIFY] Running pre-deploy four-way collision check ($Edition edition)..."
        & python (Join-Path $Root "tools\checks\check_ares_hooks.py") --game-dir $GameDir --verify-dll $BuiltDll
        if ($LASTEXITCODE -ne 0) {
            throw "Pre-deploy DLL verification failed. Aborting install."
        }

        # Guard against accidental Syringe dual-load of both DLL filenames
        if (Test-Path $StrayAutoDll) {
            Remove-Item -Path $StrayAutoDll -Force
        }

        Copy-Item -Path $BuiltDll -Destination $TargetDll -Force
        Write-Host "[OK] Deployed [$Edition]: $TargetDll"

        if ($WithMap -and (Test-Path $TestMapSrc)) {
            New-Item -ItemType Directory -Path (Split-Path $TestMapDst) -Force | Out-Null
            Copy-Item -Path $TestMapSrc -Destination $TestMapDst -Force
            Write-Host "[OK] Deployed MP test map: $TestMapDst"
        }

        Write-Host ""
        if ($Edition -eq "auto") {
            Write-Host "Auto Clean Edition deployed:"
            Write-Host "  - Starts in AllUnits automatically (zero top-left HUD / popups)."
            Write-Host "  - Subtle bottom-left status reminder only (F8 toggle mode, F7 show/hide reminder)."
            Write-Host "  - 100% wire-compatible with Debug Edition in Multiplayer."
        } else {
            Write-Host "Debug Edition deployed:"
            Write-Host "  - MP starts Off; press F8 to toggle mode (broadcasts to peers/OB)."
            Write-Host "  - F7 / Shift+F7 HUD, Shift+F12 sync ping, F9 snapshot."
        }
        Write-Host "  - Clean revert anytime: .\scripts\deploy_local_test.ps1 -Action uninstall"
    }

    "uninstall" {
        $removed = $false
        foreach ($p in @($TargetDll, $StrayAutoDll)) {
            if (Test-Path $p) {
                Remove-Item -Path $p -Force
                Write-Host "[OK] Removed: $p"
                $removed = $true
            }
        }
        if (-not $removed) {
            Write-Host "[INFO] SmartFireControl DLL is already absent (game directory clean)."
        }
    }

    "collect-log" {
        New-Item -ItemType Directory -Path $CollectedLogDir -Force | Out-Null
        $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
        if (Test-Path $GameLog) {
            $dst = Join-Path $CollectedLogDir "SmartFireControl_$stamp.log"
            Copy-Item -Path $GameLog -Destination $dst -Force
            Write-Host "[OK] Collected plugin log -> $dst"
        } else {
            Write-Host "[WARN] Not found: $GameLog"
        }
        if (Test-Path $SyringeLog) {
            $dstSyr = Join-Path $CollectedLogDir "syringe_$stamp.log"
            Copy-Item -Path $SyringeLog -Destination $dstSyr -Force
            Write-Host "[OK] Collected syringe log -> $dstSyr"
        }
    }

    "status" {
        Write-Host "Project Root : $Root"
        Write-Host "Debug DLL    : $(if (Test-Path $BuiltDebugDll) { "READY ($((Get-Item $BuiltDebugDll).Length) B)" } else { 'NOT BUILT' })"
        Write-Host "Auto DLL     : $(if (Test-Path $BuiltAutoDll) { "READY ($((Get-Item $BuiltAutoDll).Length) B)" } else { 'NOT BUILT' })"
        Write-Host "Installed DLL: $(if (Test-Path $TargetDll) { "INSTALLED ($((Get-Item $TargetDll).Length) B)" } else { 'NOT INSTALLED (clean)' })"
        Write-Host "Plugin Log   : $(if (Test-Path $GameLog) { "EXISTS ($((Get-Item $GameLog).LastWriteTime))" } else { 'none' })"
        Write-Host "MP Test Map  : $(if (Test-Path $TestMapDst) { 'PRESENT' } else { 'not copied' })"
    }
}
