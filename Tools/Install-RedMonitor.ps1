<#
.SYNOPSIS
Installs a separately packaged production Release RedMonitor into a standard application folder.
.DESCRIPTION
Verifies the package and staged installation before replacing the destination. Running viewers block
replacement. The previous installation stays available for rollback. Older managed backups are
retired after successful installation when their receipt, contents and ownership can be verified.
.PARAMETER PackageDirectory
Extracted RedMonitor package containing package-receipt.json. Defaults to this script's directory in the ZIP.
.PARAMETER Scope
CurrentUser uses LocalAppData/Programs/RedMonitor. LocalMachine uses ProgramFiles/RedMonitor and needs write rights.
.PARAMETER TestInstallDirectory
Harness-only destination below an identified source checkout's .build.
.PARAMETER TestCheckoutRoot
RedMonitor source checkout that owns the contained test destination. Required for the packaged script
in a contained test. The source Tools script can resolve its checkout directly.
.PARAMETER TestFailAfterBackup
Injects a rollback fault in a contained test after the previous installation has been moved.
#>
[CmdletBinding()]
param(
    [string]$PackageDirectory = $PSScriptRoot,
    [ValidateSet('CurrentUser','LocalMachine')][string]$Scope = 'CurrentUser',
    [string]$TestInstallDirectory = '',
    [string]$TestCheckoutRoot = '',
    [switch]$TestFailAfterBackup
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$ownershipName = '.redmonitor-install.json'

function Assert-NoReparse([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    for ($component = $full; $component; $component = [IO.Path]::GetDirectoryName($component)) {
        $item = Get-Item -LiteralPath $component -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Reparse installation path: $component"
        }
    }
    $full
}

function Read-InstallPackage([string]$Directory) {
    $root = (Assert-NoReparse $Directory).TrimEnd('\')
    $receipt = Assert-NoReparse (Join-Path $root 'package-receipt.json')
    $receiptHash = (Get-FileHash -LiteralPath $receipt).Hash
    $manifest = Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json
    if ($manifest.schemaVersion -ne 1 -or $manifest.configuration -cne 'Release' -or $manifest.apiRevision -ne 1 -or
        $manifest.commit -cnotmatch '^[0-9a-f]{40}$' -or $manifest.platform -notin 'x64','ARM64') {
        throw 'Not a supported Release package.'
    }
    if ($manifest.platform -eq 'ARM64' -and [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'Arm64') {
        throw 'An ARM64 viewer requires an ARM64 Windows installation.'
    }

    $names = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $files = @(foreach ($entry in $manifest.files) {
        $relative = ([string]$entry.path).Replace('\','/')
        if (!$relative -or $relative -match '(^/|:|(^|/)\.\.?(/|$)|//|/$)' -or $relative -in @('package-receipt.json', $ownershipName) -or
            $entry.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or !$names.Add($relative)) {
            throw 'Unsafe or duplicate package path.'
        }
        $file = Assert-NoReparse (Join-Path $root $relative)
        if (!$file.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) -or
            !(Test-Path -LiteralPath $file -PathType Leaf) -or (Get-FileHash -LiteralPath $file).Hash -ine $entry.sha256) {
            throw "Changed/missing package file: $relative"
        }
        [pscustomobject]@{ source = $file; relative = $relative }
    })
    $required = @('RedMonitor.exe','yyjson.dll','SettingsStore.schema.json','LICENSE.txt','DxUi-LICENSE.txt',
        'DxUi-THIRD-PARTY-NOTICES.md','wil-LICENSE.txt','yyjson-LICENSE.txt','vcruntime140.dll')
    $required += @('cs-CZ','fr-FR','ja-JP','sk-SK' | ForEach-Object { "Lang/RedSalamanderMonitor-$_.dll" })
    foreach ($name in $required) {
        if (!$names.Contains($name)) { throw "Incomplete package: $name" }
    }
    if (!@($names | Where-Object { $_ -like 'Themes/*' }).Count) { throw 'Missing theme closure.' }
    $version = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $root 'RedMonitor.exe'))
    if ($version.ProductName -cne 'RedMonitor' -or $version.IsDebug -or $version.IsSpecialBuild -or $version.SpecialBuild) {
        throw 'The helper must be a production Release RedMonitor image.'
    }
    [pscustomobject]@{ files = $files; receipt = $receipt; receiptHash = $receiptHash }
}

function Remove-VerifiedBackup([string]$BackupPath, [string]$Destination) {
    $backupRoot = Assert-NoReparse $BackupPath
    $ownerPath = Assert-NoReparse (Join-Path $backupRoot $ownershipName)
    if (!(Test-Path -LiteralPath $ownerPath -PathType Leaf)) { return }
    $owner = Get-Content -LiteralPath $ownerPath -Raw | ConvertFrom-Json
    if ($owner.schemaVersion -ne 1 -or $owner.destination -ine $Destination) { return }
    $backupPackage = Read-InstallPackage $backupRoot
    if ($owner.receiptSha256 -ine $backupPackage.receiptHash) { return }

    # Validate the complete closure before removing any file. Added files, changed payloads
    # and reparse components keep the backup available. Remove directories without recursion.
    $files = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in $backupPackage.files.source) { [void]$files.Add($file) }
    [void]$files.Add($backupPackage.receipt)
    [void]$files.Add($ownerPath)
    $expectedDirectories = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in $files) {
        for ($expected = [IO.Path]::GetDirectoryName($file); $expected -ine $backupRoot; $expected = [IO.Path]::GetDirectoryName($expected)) {
            [void]$expectedDirectories.Add($expected)
        }
    }
    $directories = [Collections.Generic.List[string]]::new()
    $directories.Add($backupRoot)
    for ($index = 0; $index -lt $directories.Count; ++$index) {
        foreach ($entry in Get-ChildItem -LiteralPath (Assert-NoReparse $directories[$index]) -Force) {
            if (!$entry.FullName.StartsWith($backupRoot + '\', [StringComparison]::OrdinalIgnoreCase) -or
                ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return }
            if ($entry.PSIsContainer) {
                if (!$expectedDirectories.Contains($entry.FullName)) { return }
                $directories.Add($entry.FullName)
            }
            elseif (!$files.Contains($entry.FullName)) { return }
        }
    }
    foreach ($process in @(Get-Process -Name RedMonitor -ErrorAction SilentlyContinue)) {
        if ($process.Path -ieq (Join-Path $backupRoot 'RedMonitor.exe')) { return }
    }
    foreach ($file in $files) { [IO.File]::Delete((Assert-NoReparse $file)) }
    for ($index = $directories.Count - 1; $index -ge 0; --$index) {
        [IO.Directory]::Delete((Assert-NoReparse $directories[$index]), $false)
    }
    Write-Host "Retired managed backup: $backupRoot"
}

if ($TestInstallDirectory) {
    if (!$TestCheckoutRoot -and (Split-Path $PSScriptRoot -Leaf) -ieq 'Tools') {
        $TestCheckoutRoot = Split-Path $PSScriptRoot
    }
    if (!$TestCheckoutRoot) { throw 'A packaged contained install requires -TestCheckoutRoot.' }
    $checkout = Assert-NoReparse $TestCheckoutRoot
    $project = Get-Content -LiteralPath (Assert-NoReparse (Join-Path $checkout '.ci/project.json')) -Raw | ConvertFrom-Json
    if ($project.repository -cne 'RedSalamanders/RedMonitor' -or !(Test-Path -LiteralPath (Join-Path $checkout 'RedMonitor.sln') -PathType Leaf)) {
        throw 'The contained install requires a RedMonitor source checkout.'
    }
    $testRoot = (Assert-NoReparse (Join-Path $checkout '.build')).TrimEnd('\') + '\'
    $destination = Assert-NoReparse $TestInstallDirectory
    if (!$destination.StartsWith($testRoot, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Harness installation must stay under source .build.'
    }
} else {
    if ($TestCheckoutRoot -or $TestFailAfterBackup) { throw 'Test options require a contained test destination.' }
    $base = if ($Scope -eq 'CurrentUser') {
        Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Programs'
    } else {
        [Environment]::GetFolderPath('ProgramFiles')
    }
    if (!$base) { throw 'Standard application folder unavailable.' }
    $destination = Assert-NoReparse (Join-Path $base 'RedMonitor')
}

$package = Read-InstallPackage $PackageDirectory
$parent = Split-Path $destination
[void][IO.Directory]::CreateDirectory($parent)
$lockPath = Assert-NoReparse ($destination + '.install.lock')
$installLease = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::Write, [IO.FileShare]::None)
try {
    foreach ($process in @(Get-Process -Name RedMonitor -ErrorAction SilentlyContinue)) {
        if ($process.Path -ieq (Join-Path $destination 'RedMonitor.exe')) {
            throw "Close viewer PID $($process.Id) before updating this installation."
        }
    }
    $stage = Assert-NoReparse (Join-Path $parent ('.RedMonitor-stage-' + [guid]::NewGuid().ToString('N')))
    [void][IO.Directory]::CreateDirectory($stage)
    foreach ($file in $package.files) {
        $target = Assert-NoReparse (Join-Path $stage $file.relative)
        [void][IO.Directory]::CreateDirectory((Split-Path $target))
        Copy-Item -LiteralPath $file.source -Destination $target
    }
    Copy-Item -LiteralPath $package.receipt -Destination $stage
    $staged = Read-InstallPackage $stage
    if ($staged.receiptHash -cne $package.receiptHash) { throw 'Staged installation receipt changed.' }
    [ordered]@{ schemaVersion = 1; destination = $destination; receiptSha256 = $staged.receiptHash } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $stage $ownershipName) -Encoding utf8

    $backup = $null
    if (Test-Path -LiteralPath (Assert-NoReparse $destination)) {
        $backup = Assert-NoReparse ($destination + '.previous-' + [guid]::NewGuid().ToString('N'))
        [IO.Directory]::Move($destination, $backup)
    }
    $stagePublished = $false
    try {
        if ($TestFailAfterBackup) { throw 'Injected contained install failure after backup.' }
        [IO.Directory]::Move($stage, $destination)
        $stagePublished = $true
        $installed = Read-InstallPackage $destination
        if ($installed.receiptHash -cne $package.receiptHash) { throw 'Installed receipt changed.' }
    } catch {
        if ($stagePublished) { [IO.Directory]::Move((Assert-NoReparse $destination), (Assert-NoReparse $stage)) }
        if ($backup -and !(Test-Path -LiteralPath $destination)) { [IO.Directory]::Move($backup, $destination) }
        throw
    }

    $backupLeaf = [regex]::Escape((Split-Path $destination -Leaf)) + '\.previous-[0-9a-f]{32}$'
    foreach ($older in Get-ChildItem -LiteralPath $parent -Directory -Force) {
        if ($older.Name -notmatch ('^' + $backupLeaf) -or $older.FullName -ieq $backup) { continue }
        try { Remove-VerifiedBackup $older.FullName $destination }
        catch { Write-Warning "Could not retire managed backup $($older.FullName): $($_.Exception.Message)" }
    }
    Write-Host "Installed Release RedMonitor: $destination"
    if ($backup) { Write-Host "Previous installation retained: $backup" }
} finally {
    $installLease.Dispose()
}
