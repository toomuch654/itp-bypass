# Rebuilds both binaries and compares their SHA-256 with SHA256SUMS.txt.
# Requires MSYS2 UCRT64 toolchain (g++ 16.2.0, windres) at C:\msys64\ucrt64\bin
# or on PATH.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $root
try {
    & cmd /c build.bat
    if ($LASTEXITCODE -ne 0) { throw "build.bat failed (exit $LASTEXITCODE)" }

    $ok = $true
    Get-Content (Join-Path $root "SHA256SUMS.txt") | ForEach-Object {
        if ($_ -match '^([0-9a-fA-F]{64})\s+(.+)$') {
            $expected = $Matches[1].ToLower()
            $rel = $Matches[2].Trim()
            $path = Join-Path $root ($rel -replace '/', '\')
            $actual = (Get-FileHash -Algorithm SHA256 $path).Hash.ToLower()
            if ($actual -ne $expected) {
                Write-Host "MISMATCH $rel"
                Write-Host "  expected $expected"
                Write-Host "  actual   $actual"
                $ok = $false
            } else {
                Write-Host "OK       $rel  $actual"
            }
        }
    }
    if (-not $ok) {
        Write-Host "Hashes differ: check that MSYS2 UCRT64 g++ is 16.2.0 (the pinned toolchain)."
        exit 1
    }
    Write-Host "Reproducible build verified."
} finally {
    Pop-Location
}
