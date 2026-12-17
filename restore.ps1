<#
.SYNOPSIS
Restores exact standalone RedMonitor and DxUi dependencies.
.DESCRIPTION
Writes only the repository-owned .build tree; never uses or changes a sibling checkout.
.PARAMETER Platform
x64 or ARM64 target architecture.
.PARAMETER Configuration
Selects Debug, Release, or ASan Debug dependencies. Defaults to Debug.
.EXAMPLE
./restore.ps1 -Platform ARM64 -Configuration 'ASan Debug'
#>
[CmdletBinding()]
param(
    [ValidateSet('x64','ARM64')][string]$Platform='x64',
    [ValidateSet('Debug','Release','ASan Debug')][string]$Configuration='Debug'
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
Import-Module (Join-Path $PSScriptRoot 'Build/Toolchain.psm1') -Force
Invoke-RedMonitorDependencyRestore -Platform $Platform -Asan:($Configuration -eq 'ASan Debug')
