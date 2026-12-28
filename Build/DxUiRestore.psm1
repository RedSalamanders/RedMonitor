Set-StrictMode -Version Latest

function Assert-DxUiRestorePath([string] $RepoRoot, [string] $Path) {
    $root = [IO.Path]::GetFullPath((Join-Path $RepoRoot '.build/dependencies/DxUi'))
    $full = [IO.Path]::GetFullPath($Path)
    if (-not $full.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'DxUi restore paths must be beneath .build/dependencies/DxUi.'
    }
    for ($cursor = $full; $cursor; $cursor = [IO.Path]::GetDirectoryName($cursor)) {
        try { $attributes = [IO.File]::GetAttributes($cursor) }
        catch [IO.FileNotFoundException] { continue }
        catch [IO.DirectoryNotFoundException] { continue }
        if ($attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse path refused: $cursor" }
    }
    return $full
}

function Invoke-DxUiPublication([scriptblock] $Publish, [int[]] $RetryError = @(32, 33)) {
    for ($attempt = 1; ; $attempt++) {
        try { & $Publish; return }
        catch [IO.IOException] {
            if ($attempt -ge 10 -or ($_.Exception.GetBaseException().HResult -band 0xffff) -notin $RetryError) { throw }
            Start-Sleep -Milliseconds 100
        }
    }
}

function Initialize-DxUiSourceCheckout {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $RepoRoot, [Parameter(Mandatory)][string] $Destination,
          [Parameter(Mandatory)][string] $Repository,
          [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit)

    $target = Assert-DxUiRestorePath $RepoRoot $Destination
    if (Test-Path -LiteralPath $target) { return }
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($target.ToUpperInvariant())))
    $mutex = [Threading.Mutex]::new($false, "Global\DxUiConsumer.Source.$key")
    $locked = $false
    try {
        try { $locked = $mutex.WaitOne([TimeSpan]::FromMinutes(15)) }
        catch [Threading.AbandonedMutexException] { $locked = $true }
        if (-not $locked) { throw "Timed out waiting for the pinned DxUi source at '$target'." }
        if (Test-Path -LiteralPath (Assert-DxUiRestorePath $RepoRoot $target)) { return }
        $parent = Split-Path -Parent $target
        [void][IO.Directory]::CreateDirectory($parent)
        $stage = Assert-DxUiRestorePath $RepoRoot (Join-Path $parent ('~' + [guid]::NewGuid().ToString('N').Substring(0,12)))
        [void](New-Item -ItemType Directory -Path $stage -ErrorAction Stop)
        try {
            & git.exe -c core.longpaths=true clone -c core.longpaths=true --filter=blob:none --no-checkout $Repository $stage
            if ($LASTEXITCODE -ne 0) { throw 'DxUi source clone failed.' }
            & git.exe -C $stage checkout --detach $Commit
            if ($LASTEXITCODE -ne 0) { throw 'Cannot check out the locked DxUi commit.' }
            $head = & git.exe -C $stage rev-parse HEAD
            if ($LASTEXITCODE -ne 0 -or $head -cne $Commit) { throw 'The staged DxUi checkout has a different commit.' }
            $dirty = & git.exe -C $stage --no-optional-locks status --porcelain --untracked-files=normal
            if ($LASTEXITCODE -ne 0 -or $dirty) { throw 'The staged DxUi checkout is incomplete or dirty.' }
            Invoke-DxUiPublication {
                [IO.Directory]::Move((Assert-DxUiRestorePath $RepoRoot $stage), (Assert-DxUiRestorePath $RepoRoot $target))
            }
            $stage = $null
        } finally {
            if ($stage -and (Test-Path -LiteralPath $stage)) {
                try { Remove-Item -LiteralPath (Assert-DxUiRestorePath $RepoRoot $stage) -Recurse -Force -ErrorAction Stop }
                catch { Write-Warning "Could not remove the DxUi staging directory '$stage'. $($_.Exception.Message)" }
            }
        }
    } finally {
        if ($locked) { $mutex.ReleaseMutex() }
        $mutex.Dispose()
    }
}

function Write-DxUiRestoreText {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $RepoRoot, [Parameter(Mandatory)][string] $Path,
          [Parameter(Mandatory)][string] $Text, [switch] $CreateOnly)

    $target = Assert-DxUiRestorePath $RepoRoot $Path
    if ([IO.File]::Exists($target) -and [IO.File]::ReadAllText($target) -ceq $Text) { return }
    $stage = Join-Path (Split-Path -Parent $target) ([IO.Path]::GetRandomFileName())
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($Text)
    $stream = [IO.File]::Open($stage, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        try {
            $stream.Write($bytes, 0, $bytes.Length)
            $stream.Flush($true)
        } finally { $stream.Dispose() }
        Invoke-DxUiPublication {
            $destination = Assert-DxUiRestorePath $RepoRoot $target
            try {
                if (-not $CreateOnly -and [IO.File]::Exists($destination)) { [IO.File]::Replace($stage, $destination, [NullString]::Value) }
                else { [IO.File]::Move($stage, $destination) }
            }
            catch [IO.IOException] {
                if (-not $CreateOnly -or -not [IO.File]::Exists($destination)) { throw }
                if ([IO.File]::ReadAllText($destination) -cne $Text) { throw 'Short DxUi output fingerprint collision; existing outputs were preserved.' }
            }
        } -RetryError @(2, 32, 33, 80, 183)
    } finally { [IO.File]::Delete((Assert-DxUiRestorePath $RepoRoot $stage)) }
}

Export-ModuleMember -Function Initialize-DxUiSourceCheckout, Write-DxUiRestoreText
