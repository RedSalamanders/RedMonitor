<#
.SYNOPSIS
Builds the standalone RedMonitor viewer, satellites and console tests.
.DESCRIPTION
Discovers Visual Studio and restores exact dependencies unless SkipRestore is set. Writes only .build;
does not clean source or terminate independently launched processes. Prints a colored ASCII banner and
publishes a source-bound build receipt before the green success summary. NO_COLOR disables automatic color.
.PARAMETER Platform
x64 or ARM64 target architecture.
.PARAMETER Configuration
Debug, Release or ASan Debug.
.PARAMETER SkipRestore
Use already restored exact dependencies.
.PARAMETER Clean
Clean the selected profile's first-party build outputs and invalidate its build receipt.
.PARAMETER Rebuild
Clean the selected profile's first-party build outputs before building them.
.PARAMETER MaxCpuCount
Maximum number of MSBuild workers. Zero uses the default of four.
.PARAMETER ViewerTests
Auto enables viewer test hooks in Debug/ASan and disables them in Release. Explicit true/false is receipt-bound.
.PARAMETER ProductionOnly
Build only the production viewer and satellites; excludes console test targets.
.PARAMETER Analyze
Rebuild with MSVC code analysis in .build/analysis.
.PARAMETER BuildNumber
Explicit frozen batch version component. Zero preserves the local default version.
.PARAMETER DxUiSdkInputDescriptor
Explicit independent local pinned Release SDK descriptor under this project's .build. Holds the verified
immutable reader through compilation; an exact cache miss uses the existing source recipe.
.OUTPUTS
Console progress and artifact/log/receipt paths. Build products, logs and receipts are written beneath .build.
.NOTES
Requires PowerShell 7, Git and Visual Studio 2026 C++ tools. Dependency restore uses the network unless skipped.
Native failure, warnings, metadata mismatch or source changes fail without publishing a success receipt.
No application is launched. Used by developers, test.ps1 and the project CI adapter.
.EXAMPLE
./build.ps1 -Platform x64 -Configuration Release
#>
[CmdletBinding()]
param([ValidateSet('x64','ARM64')][string] $Platform='x64',
      [ValidateSet('Debug','Release','ASan Debug')][string] $Configuration='Debug', [switch] $SkipRestore,
      [ValidateSet('Auto','true','false')][string]$ViewerTests='Auto',
      [switch]$ProductionOnly, [ValidateRange(0,65535)][int]$BuildNumber=0,
      [string]$DxUiSdkInputDescriptor='', [switch]$Analyze, [switch]$Clean, [switch]$Rebuild,
      [ValidateRange(0,256)][int]$MaxCpuCount=0)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$nativeEntryElapsed=[Diagnostics.Stopwatch]::StartNew()
if ($env:CI_NATIVE_BUILDS_DISABLED -eq 'true') { throw 'Native builds are forbidden in compiler-free PR checks.' }
if ($Clean -and $Rebuild) { throw 'Use one of -Clean and -Rebuild.' }
if ($Clean -and $DxUiSdkInputDescriptor) { throw 'Clean uses the selected local profile without an SDK input descriptor.' }
if ($Analyze -and ($ProductionOnly -or $DxUiSdkInputDescriptor -or $Clean -or $Rebuild)) {
    throw '-Analyze requires the ordinary source build targets.'
}
if($ProductionOnly -and ($Configuration -ne 'Release' -or $ViewerTests -eq 'true')){
    throw 'ProductionOnly requires a test-disabled Release viewer.'
}
if($DxUiSdkInputDescriptor -and $Configuration -cne 'Release'){throw 'Pinned SDK inputs require Release; use source builds for Debug/ASan.'}
Import-Module (Join-Path $PSScriptRoot 'Build/Toolchain.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'Build/BuildConsole.psm1') -ErrorAction Stop
Import-Module (Join-Path $PSScriptRoot 'Build/BuildPresentation.psm1') -ErrorAction Stop
$engineRoot=Join-Path $PSScriptRoot '.ci-engine'
Import-Module (Join-Path $engineRoot 'Tools/Modules/Ci.Policy.psm1') -ErrorAction Stop
Write-RedMonitorBuildBanner -Platform $Platform -Configuration $Configuration -ProductionOnly:$ProductionOnly
Import-Module (Join-Path $PSScriptRoot 'Build/ScopedTesting.psm1') -Scope Local
$profileLease = Enter-ScopedProfileLease -Root $PSScriptRoot -Platform $Platform -Configuration $Configuration
$lease = $null
$sdkInput=$null;$buildFailure=$null
try {
$outputRoot = Join-Path $PSScriptRoot '.build'
if ($Analyze) {
    $outputRoot = Assert-RedMonitorOutputPath (Join-Path $outputRoot 'analysis')
}
$lease=Enter-RedMonitorOperation "artifact-$Platform-$Configuration"
$output=Assert-RedMonitorOutputPath (Join-Path $outputRoot "$Platform/$Configuration")
Assert-RedMonitorOutputNotRunning $output
if (-not $Analyze) {
    $reports = Get-ScopedReportRoot -Root $PSScriptRoot -Platform $Platform -Configuration $Configuration
    foreach ($name in @('build.json', 'iteration.json')) {
        Remove-ScopedIteration -Root $PSScriptRoot -Path (Join-Path $reports $name)
    }
}
$msbuild=Get-RedMonitorMSBuild
$sdkProperties=@();$dependencyRecipe=[ordered]@{recipe='PinnedSource'}
if($DxUiSdkInputDescriptor){
    $engineRoot=Join-Path $PSScriptRoot '.ci-engine'
    Import-Module (Join-Path $engineRoot 'Tools/Modules/Ci.SdkConsumer.psm1')
    $sdkInput=Open-CiApplicationSdkInput -ProjectRoot $PSScriptRoot -Descriptor $DxUiSdkInputDescriptor -Platform $Platform -Configuration $Configuration -MSBuildPath $msbuild
    if($null -ne $sdkInput){
        foreach($path in @($sdkInput.SdkRoot,$sdkInput.LeasePath,$engineRoot)){if($path -match '[%;"\r\n]'){throw 'SDK paths contain unsupported MSBuild delimiters.'}}
        $sdkProperties=@("/p:RedMonitorDxUiSdkRoot=$($sdkInput.SdkRoot)","/p:RedMonitorDxUiSdkLease=$($sdkInput.LeasePath)","/p:RedMonitorCiEngineRoot=$engineRoot")
        if($sdkInput.Evidence.recipe -ceq 'PinnedQualifiedReleaseSdkV2'){$sdkProperties+=@('/p:CiSdkContract=QualifiedAbiV2')}
        $dependencyRecipe=$sdkInput.Evidence
        Write-Host "Using byte-verified pinned DxUi SDK input $($dependencyRecipe.inputKey)."
    }else{Write-Host 'Exact pinned SDK input unavailable; restoring the governed source recipe.'}
}
if (-not $SkipRestore -and -not $Clean) {
    if($null -ne $sdkInput){& (Join-Path $PSScriptRoot 'vcpkg-install.ps1') -Platform $Platform}
    else{Invoke-RedMonitorDependencyRestore -Platform $Platform -Asan:($Configuration -eq 'ASan Debug')}
    if(-not $? -or $LASTEXITCODE){throw 'RedMonitor dependency restore failed.'}
}
New-Item -ItemType Directory -Force -Path $output | Out-Null
$receipt=Join-Path $output 'build-receipt.json'
if(Test-Path -LiteralPath $receipt){Remove-Item -LiteralPath $receipt}
$sourceBefore=Get-RedMonitorSourceSnapshot
$identity=$sourceBefore.Identity
$started=[DateTime]::UtcNow
$viewerTestsEnabled=if($ViewerTests -eq 'Auto'){$Configuration -ne 'Release'}else{$ViewerTests -eq 'true'}
$analysisProperties = @()
if ($Analyze) {
    $analysisProperties = @('/p:RedMonitorAnalyze=true', "/p:RedMonitorOutputRoot=$outputRoot\")
    Write-Host 'MSVC code analysis' -ForegroundColor Cyan
}
$target = if ($Clean) { 'Clean' } elseif ($Rebuild) { 'Rebuild' } else { 'Build' }
$workers = if ($MaxCpuCount) { $MaxCpuCount } else { 4 }
Invoke-CiNativeCommand -FilePath $msbuild -WorkingDirectory $PSScriptRoot -Arguments (@(
    (Join-Path $PSScriptRoot 'RedMonitor.proj'),"/t:$target",'/nologo',"/m:$workers",'/v:minimal',"/p:Platform=$Platform",
    "/p:Configuration=$Configuration","/p:RedMonitorViewerTestsEnabled=$($viewerTestsEnabled.ToString().ToLowerInvariant())",
    "/p:RedMonitorProductionOnly=$($ProductionOnly.IsPresent.ToString().ToLowerInvariant())",
    "/p:RedMonitorBuildNumber=$BuildNumber","/flp:LogFile=$output/build.log;Verbosity=normal")+$sdkProperties+$analysisProperties)
if($LASTEXITCODE -ne 0){throw "RedMonitor build failed: $output/build.log"}
Assert-NativeBuildDiagnostics -LogPath (Join-Path $output 'build.log')
if ($Clean) {
    Write-Host "Cleaned RedMonitor first-party outputs for $Platform $Configuration."
    return
}
if ($Analyze) {
    $executable = Join-Path $output 'RedMonitor.exe'
    Write-NativeBuildResult -Project RedMonitor -Platform $Platform -Configuration $Configuration `
        -LogPath (Join-Path $output 'build.log') -Artifacts @($executable) -Duration $nativeEntryElapsed.Elapsed
    return
}
$version=[Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $output 'RedMonitor.exe'))
if($version.ProductName -cne 'RedMonitor' -or $version.FileBuildPart -ne $BuildNumber -or
   (($version.SpecialBuild -ceq 'RedSalamander.TestSurface=ENABLE_TESTS') -ne $viewerTestsEnabled)){
    throw 'Viewer version/test-surface metadata does not match the requested build mode.'
}
$sourceAfter=Get-RedMonitorSourceSnapshot
if($identity -cne $sourceAfter.Identity){
    $changed=@(@($sourceBefore.Files.Keys)+@($sourceAfter.Files.Keys)|Sort-Object -Unique|Where-Object {
        -not $sourceBefore.Files.ContainsKey($_) -or -not $sourceAfter.Files.ContainsKey($_) -or
        $sourceBefore.Files[$_] -cne $sourceAfter.Files[$_]
    })
    $sourceBefore|ConvertTo-Json -Depth 4|Set-Content -LiteralPath (Join-Path $output 'build-source-before.json') -Encoding utf8
    $sourceAfter|ConvertTo-Json -Depth 4|Set-Content -LiteralPath (Join-Path $output 'build-source-after.json') -Encoding utf8
    throw "Source changed during build ($($changed -join ', ')); no receipt published. Snapshots: $output/build-source-{before,after}.json"
}
if($null -ne $sdkInput){Close-CiPinnedSdkInput $sdkInput}
$artifacts=@(Get-ChildItem -LiteralPath $output -Recurse -File | Where-Object {
    ($_.DirectoryName -ieq $output -and $_.Extension -in '.exe','.dll','.pdb') -or
    $_.Name -eq 'SettingsStore.schema.json' -or $_.FullName -match '[\\/](Lang|Themes)[\\/]'
} | ForEach-Object {
    [ordered]@{path=[IO.Path]::GetRelativePath($output,$_.FullName);sha256=(Get-FileHash -LiteralPath $_.FullName).Hash}
})
[ordered]@{schemaVersion=1;passed=$true;sourceIdentity=$identity;platform=$Platform;configuration=$Configuration;viewerTestsEnabled=$viewerTestsEnabled;
  buildNumber=$BuildNumber;productionOnly=[bool]$ProductionOnly;
  dxui=Get-Content (Join-Path $PSScriptRoot 'Dependencies/DxUi.lock.json') -Raw|ConvertFrom-Json;
  dxuiRecipe=$dependencyRecipe;
  toolchainSha256=(Get-FileHash -LiteralPath $msbuild).Hash;artifacts=$artifacts;
  startedUtc=$started.ToString('o');finishedUtc=[DateTime]::UtcNow.ToString('o');runtimeExecuted=$false}|
  ConvertTo-Json -Depth 8|Set-Content -LiteralPath $receipt -Encoding utf8
Write-NativeBuildResult -Project RedMonitor -Platform $Platform -Configuration $Configuration `
    -LogPath (Join-Path $output 'build.log') -Artifacts @((Join-Path $output 'RedMonitor.exe'),$receipt) `
    -Executable (Join-Path $output 'RedMonitor.exe') -Duration $nativeEntryElapsed.Elapsed
} catch {
    $buildFailure=$_
    if (-not $Clean) {
        Write-Host "If dependencies need to be restored, run this command from the repository root."
        Write-Host "  ./restore.ps1 -Platform $Platform -Configuration '$Configuration'"
    }
    throw
}
finally {
    try{if($null -ne $sdkInput -and -not $sdkInput.Closed){Close-CiPinnedSdkInput $sdkInput}}
    catch{if($null -eq $buildFailure){throw}else{Write-Warning ('SDK close also failed: '+$_.Exception.Message)}}
    finally {
        try { if ($lease) { $lease.ReleaseMutex(); $lease.Dispose() } }
        finally { Exit-ScopedProfileLease $profileLease }
    }
}
