<#
.SYNOPSIS
    Fetches the VeraCrypt sources needed by the Android port and applies the
    local patches.

.DESCRIPTION
    Only a handful of directories of the upstream repository are required, so
    the clone is sparse and shallow. The checkout lives in
    third_party/VeraCrypt and is shared by the CMake build in
    app/src/main/cpp.

.EXAMPLE
    .\scripts\fetch_veracrypt.ps1
    .\scripts\fetch_veracrypt.ps1 -Ref v1.27.0
#>
[CmdletBinding()]
param(
    [string]$Repository = 'https://github.com/veracrypt/VeraCrypt.git',
    [string]$Ref = 'master',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'

$projectRoot = Split-Path -Parent $PSScriptRoot
$target = Join-Path $projectRoot 'third_party\VeraCrypt'
$patchDir = Join-Path $projectRoot 'patches'

# Directories the Android build compiles or includes.
$paths = @(
    '/src/Common/',
    '/src/Crypto/',
    '/src/Volume/',
    '/src/Core/',
    '/src/Platform/',
    '/src/PKCS11/',
    '/src/Boot/',
    '/src/Makefile'
)

if (Test-Path $target) {
    if ($Force) {
        Write-Host "Removing existing checkout $target"
        Remove-Item -Recurse -Force $target
    }
    else {
        Write-Host "Checkout already exists at $target"
        Write-Host "Use -Force to re-clone."
    }
}

if (-not (Test-Path $target)) {
    Write-Host "Cloning $Repository ($Ref) into $target"
    git clone --depth 1 --filter=blob:none --sparse --branch $Ref $Repository $target
    if ($LASTEXITCODE -ne 0) { throw "git clone failed" }
}

Push-Location $target
try {
    Write-Host 'Configuring sparse checkout'
    git sparse-checkout set --no-cone @paths
    if ($LASTEXITCODE -ne 0) { throw "git sparse-checkout failed" }

    if (Test-Path $patchDir) {
        Get-ChildItem -Path $patchDir -Filter '*.patch' | Sort-Object Name | ForEach-Object {
            Write-Host "Applying $($_.Name)"

            # Forward check first: if the patch still applies, it has not been
            # applied yet. The reverse check is only a fallback, because patches
            # that add new files cannot be reverse-checked while those files are
            # still untracked.
            git apply --check $_.FullName 2>$null
            if ($LASTEXITCODE -eq 0) {
                git apply $_.FullName
                if ($LASTEXITCODE -ne 0) { throw "failed to apply $($_.Name)" }
                Write-Host "  applied"
                return
            }

            git apply --reverse --check $_.FullName 2>$null
            if ($LASTEXITCODE -eq 0) {
                Write-Host "  already applied, skipping"
                return
            }

            throw "$($_.Name) neither applies nor is already applied"
        }
    }
}
finally {
    Pop-Location
}

Write-Host 'VeraCrypt sources are ready.'
Write-Host "Commit: $(git -C $target rev-parse --short HEAD)"
