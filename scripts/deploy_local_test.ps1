param(
    [ValidateSet("install", "uninstall", "status", "collect-log")]
    [string]$Action = "status",
    [string]$GameDir = "d:\心灵终结",
    [switch]$WithMap
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuiltDll = Join-Path $Root "build\x86-release\SmartFireControl.dll"
$TargetDll = Join-Path $GameDir "SmartFireControl.dll"
$GameLog = Join-Path $GameDir "SmartFireControl.log"
$SyringeLog = Join-Path $GameDir "syringe.log"
$TestMapSrc = Join-Path $Root "tools\Game Map\test.map"
$TestMapDst = Join-Path $GameDir "Maps\Custom\test.map"
$CollectedLogDir = Join-Path $Root "build\logs"

switch ($Action) {
    "install" {
        if (-not (Test-Path $BuiltDll)) {
            throw "Built DLL not found: $BuiltDll. Run scripts\build_x86.bat first."
        }
        if (-not (Test-Path $GameDir)) {
            throw "Game directory not found: $GameDir"
        }

        Write-Host "[VERIFY] Running pre-deploy four-way collision check..."
        & python (Join-Path $Root "tools\check_ares_hooks.py") --game-dir $GameDir --verify-dll $BuiltDll
        if ($LASTEXITCODE -ne 0) {
            throw "Pre-deploy DLL verification failed. Aborting install."
        }

        Copy-Item -Path $BuiltDll -Destination $TargetDll -Force
        Write-Host "[OK] Deployed: $TargetDll"

        if ($WithMap -and (Test-Path $TestMapSrc)) {
            New-Item -ItemType Directory -Path (Split-Path $TestMapDst) -Force | Out-Null
            Copy-Item -Path $TestMapSrc -Destination $TestMapDst -Force
            Write-Host "[OK] Deployed test map: $TestMapDst"
        }

        Write-Host ""
        Write-Host "Next steps (OFFLINE SKIRMISH / CAMPAIGN ONLY):"
        Write-Host "  1. Launch MO 3.3.6 Skirmish (e.g. Custom map test.map)."
        Write-Host "  2. Verify top-left HUD shows 'SFC [SEL/ALL/OFF] | ...' (F7 toggle HUD, F8 cycle mode)."
        Write-Host "  3. Press [F9] after selecting units / during combat to dump snapshot to SmartFireControl.log."
        Write-Host "  4. Run: .\scripts\deploy_local_test.ps1 -Action collect-log"
        Write-Host "  5. Clean revert anytime: .\scripts\deploy_local_test.ps1 -Action uninstall"
    }

    "uninstall" {
        if (Test-Path $TargetDll) {
            Remove-Item -Path $TargetDll -Force
            Write-Host "[OK] Removed: $TargetDll (game directory clean)"
        } else {
            Write-Host "[INFO] $TargetDll is already absent."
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
        Write-Host "Built DLL    : $(if (Test-Path $BuiltDll) { "READY ($((Get-Item $BuiltDll).Length) B)" } else { 'NOT BUILT' })"
        Write-Host "Installed DLL: $(if (Test-Path $TargetDll) { 'INSTALLED' } else { 'NOT INSTALLED (clean)' })"
        Write-Host "Plugin Log   : $(if (Test-Path $GameLog) { "EXISTS ($((Get-Item $GameLog).LastWriteTime))" } else { 'none' })"
        Write-Host "Test Map Dst : $(if (Test-Path $TestMapDst) { 'PRESENT' } else { 'not copied' })"
    }
}
