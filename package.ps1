<#
.SYNOPSIS
Packages a successful exact-source viewer build and its full runtime/data closure.
.PARAMETER Platform
x64 or ARM64 target.
.PARAMETER Configuration
Release by default; Debug and ASan Debug are diagnostic packages.
.PARAMETER PassThru
Return the generated ZIP, staging and extraction paths for a verified consumer staging operation.
.PARAMETER DxUiSdkInputDescriptor
Independent local descriptor required to reopen the exact leased SDK notice payload when the build used SDK inputs.
.PARAMETER CiSmokeResultPath
Unique hosted result path beneath .build/logs/package-smoke. Records the extracted runtime check and ZIP digest.
.PARAMETER CiEngineRoot
Exact engine checkout for the hosted result writer. Defaults to .ci-engine.
#>
[CmdletBinding()]
param([ValidateSet('x64','ARM64')][string]$Platform='x64',
      [ValidateSet('Debug','Release','ASan Debug')][string]$Configuration='Release', [switch]$PassThru,
      [string]$DxUiSdkInputDescriptor='', [string]$CiSmokeResultPath='',
      [string]$CiEngineRoot=(Join-Path $PSScriptRoot '.ci-engine'))
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
Import-Module (Join-Path $PSScriptRoot 'Build/Toolchain.psm1') -Force
$lease=Enter-RedMonitorOperation "artifact-$Platform-$Configuration"
try {
$output=Join-Path $PSScriptRoot ".build/$Platform/$Configuration"
$receipt=Get-Content -LiteralPath (Join-Path $output 'build-receipt.json') -Raw|ConvertFrom-Json
if(-not $receipt.passed -or $receipt.sourceIdentity -cne (Get-RedMonitorSourceIdentity)){throw 'Build exact current source before packaging.'}
if($Configuration -eq 'Release' -and ($receipt.viewerTestsEnabled -or -not $receipt.productionOnly)){throw 'A distributable Release viewer must be built with -ProductionOnly and ViewerTests false.'}
foreach($artifact in $receipt.artifacts){
    if((Get-FileHash -LiteralPath (Assert-RedMonitorOutputPath (Join-Path $output $artifact.path))).Hash -cne $artifact.sha256){throw "Changed artifact: $($artifact.path)"}
}
$root=Assert-RedMonitorOutputPath (Join-Path $PSScriptRoot ('.build/packages/'+[guid]::NewGuid().ToString('N')))
$stage=Join-Path $root 'RedMonitor'
New-Item -ItemType Directory -Path $stage -Force|Out-Null
foreach($name in 'RedMonitor.exe','yyjson.dll','SettingsStore.schema.json','Themes'){
    Copy-Item -LiteralPath (Join-Path $output $name) -Destination $stage -Recurse
}
New-Item -ItemType Directory -Path (Join-Path $stage 'Lang')|Out-Null
Get-ChildItem -LiteralPath (Join-Path $output 'Lang') -File -Filter '*.dll'|Copy-Item -Destination (Join-Path $stage 'Lang')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Tools/Install-RedMonitor.ps1') -Destination (Join-Path $stage 'Install-RedMonitor.ps1')
if($Configuration -eq 'ASan Debug'){
    $runtimes=@(Get-ChildItem -LiteralPath $output -Filter '*asan*.dll')
    if(-not $runtimes){throw 'ASan package is missing its runtime.'}
    $runtimes|Copy-Item -Destination $stage
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'LICENSE.txt') -Destination $stage
# Preserve the exact source records referenced by the product notice in both package recipes.
$records=New-Item -ItemType Directory -Path (Join-Path $stage 'Dependencies')
foreach($record in 'Dependencies/DxUi.lock.json','Specs/SourceImport/source-origin.json'){
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $record) -Destination $records.FullName
}
$notices=[IO.File]::ReadAllText((Join-Path $PSScriptRoot 'THIRD-PARTY-NOTICES.md'))
$notices=$notices.Replace('(Specs/SourceImport/source-origin.json)','(Dependencies/source-origin.json)')
$notices=$notices.Replace('(Specs/Themes/THIRD-PARTY-NOTICES.md)','(Themes/THIRD-PARTY-NOTICES.md)')
[IO.File]::WriteAllText((Join-Path $stage 'THIRD-PARTY-NOTICES.md'),$notices)
$dxuiPin=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'Dependencies/DxUi.lock.json') -Raw|ConvertFrom-Json
$knownSdkRecipes=@('PinnedReleaseSdkV1','PinnedQualifiedReleaseSdkV2')
if($receipt.PSObject.Properties.Name -contains 'dxuiRecipe' -and $receipt.dxuiRecipe.recipe -cnotin (@('PinnedSource')+$knownSdkRecipes)){throw 'Unsupported build dependency recipe; rebuild through a reviewed reader.'}
$usedSdk=$receipt.PSObject.Properties.Name -contains 'dxuiRecipe' -and $receipt.dxuiRecipe.recipe -cin $knownSdkRecipes
if($usedSdk){
    if(-not $DxUiSdkInputDescriptor){throw 'Reopen the build SDK using -DxUiSdkInputDescriptor before packaging its exact notices.'}
    $engineRoot=Join-Path $PSScriptRoot '.ci-engine'
    Import-Module (Join-Path $engineRoot 'Tools/Modules/Ci.SdkConsumer.psm1')
    $sdk=Open-CiApplicationSdkInput -ProjectRoot $PSScriptRoot -Descriptor $DxUiSdkInputDescriptor -Platform $Platform -Configuration $Configuration -MSBuildPath (Get-RedMonitorMSBuild)
    if($null -eq $sdk){throw 'The exact SDK notice payload is unavailable; preserve the existing build and use its original inputs.'}
    $noticeFailure=$null
    try{
        if($sdk.Evidence.inputKey -cne $receipt.dxuiRecipe.inputKey -or $sdk.Evidence.manifestSha256 -cne $receipt.dxuiRecipe.manifestSha256){throw 'Package SDK differs from the actual build dependency.'}
        Copy-Item -LiteralPath (Join-Path $sdk.SdkRoot 'licenses/LICENSE.txt') -Destination (Join-Path $stage 'DxUi-LICENSE.txt')
        Copy-Item -LiteralPath (Join-Path $sdk.SdkRoot 'licenses') -Destination (Join-Path $stage 'DxUi-licenses') -Recurse
    }catch{$noticeFailure=$_;throw}
    finally{
        try{Close-CiPinnedSdkInput $sdk}catch{if($null -eq $noticeFailure){throw}else{Write-Warning ('SDK notice close also failed: '+$_.Exception.Message)}}
    }
}else{
    $dxuiSource = Join-Path $PSScriptRoot ".build/dependencies/DxUi/source/$($dxuiPin.commit)"
    $sourceCommit = & git -C $dxuiSource rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $sourceCommit -cne $dxuiPin.commit) { throw 'DxUi notice checkout differs from the production pin.' }
    $noticeChanges = & git -C $dxuiSource status --porcelain --untracked-files=all
    if ($LASTEXITCODE -ne 0 -or $noticeChanges) { throw 'The pinned DxUi source must be clean to stage notices.' }
    $identity = Get-Content -LiteralPath (Join-Path $PSScriptRoot ".build/dependencies/DxUi/DxUi.identity.$Platform.json") -Raw | ConvertFrom-Json
    if ($identity.Fingerprint -cnotmatch '^[0-9a-fA-F]{64}$') { throw 'Invalid DxUi restore fingerprint.' }
    $outputPrefix = $identity.Fingerprint.Substring(0,16)
    $dxuiOutput = Assert-RedMonitorOutputPath (Join-Path $PSScriptRoot ".build/dependencies/DxUi/$outputPrefix")
    if ([IO.File]::ReadAllText((Join-Path $dxuiOutput 'RedMonitor.restore-fingerprint.txt')).Trim() -cne $identity.Fingerprint) {
        throw 'DxUi restore output does not match the recorded fingerprint.'
    }
    $triplet = if ($Platform -eq 'ARM64') { 'arm64-windows' } else { 'x64-windows' }
    # The producer owns the complete component inventory, matching bytes and offline notice links.
    Import-Module (Join-Path $dxuiSource 'Tools/SdkNotices.psm1') -Force
    $noticeArgs = @{
        Root = $dxuiSource
        SourceCommit = $dxuiPin.commit
        InstalledRoot = (Join-Path $dxuiOutput "vcpkg_installed/$Platform/$triplet")
        Stage = (Join-Path $root 'notice-projection')
    }
    Copy-DxUiSdkNotices @noticeArgs
    $null = Assert-DxUiSdkNotices @noticeArgs
    $licenses = Join-Path $noticeArgs.Stage 'licenses'
    Copy-Item -LiteralPath $licenses -Destination (Join-Path $stage 'DxUi-licenses') -Recurse
    Copy-Item -LiteralPath (Join-Path $licenses 'LICENSE.txt') -Destination (Join-Path $stage 'DxUi-LICENSE.txt')
}
# The SDK index is relative to the license directory. Keep the conventional root copy browsable as well.
$licenseRoot = Join-Path $stage 'DxUi-licenses'
$index = [IO.File]::ReadAllText((Join-Path $licenseRoot 'THIRD-PARTY-NOTICES.md'))
foreach ($file in 'libfyaml-LICENSE.txt','libfyaml-xxHash-LICENSE.txt') {
    if (-not (Test-Path -LiteralPath (Join-Path $licenseRoot $file) -PathType Leaf) -or -not $index.Contains("]($file)")) {
        throw "The packaged DxUi notice payload is missing $file or its link."
    }
}
$rootIndex = $index -creplace '\]\((?![a-zA-Z][a-zA-Z0-9+.-]*:|#)([^\s)]+)\)', '](DxUi-licenses/$1)'
[IO.File]::WriteAllText((Join-Path $stage 'DxUi-THIRD-PARTY-NOTICES.md'), $rootIndex)
if($Configuration -eq 'Release'){
    Import-Module (Join-Path $PSScriptRoot 'Tools/VisualStudio.psm1') -Force
    $installation=Get-RedMonitorVisualStudioInstallation
    $architecture=$Platform.ToLowerInvariant()
    $crt=@(Get-ChildItem -LiteralPath (Join-Path $installation 'VC/Redist/MSVC') -Directory|Where-Object Name -match '^\d+\.\d+\.\d+$'|
        Sort-Object {[version]$_.Name} -Descending|ForEach-Object {
            Get-ChildItem -LiteralPath (Join-Path $_.FullName $architecture) -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue
        })|Select-Object -First 1
    if(-not $crt -or -not(Test-Path -LiteralPath (Join-Path $crt.FullName 'vcruntime140.dll'))){throw 'Matching distributable VC CRT is missing.'}
    Get-ChildItem -LiteralPath $crt.FullName -File -Filter '*.dll'|Copy-Item -Destination $stage
}
$triplet=if($Platform -eq 'x64'){'x64-windows'}else{'arm64-windows'}
foreach($dependency in 'wil','yyjson'){
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot ".build/vcpkg_installed/$Platform/$triplet/share/$dependency/copyright") -Destination (Join-Path $stage "$dependency-LICENSE.txt")
}
Copy-Item -LiteralPath (Join-Path $output 'build-receipt.json') -Destination $stage
$packageFiles=@(Get-ChildItem -LiteralPath $stage -Recurse -File|ForEach-Object {
    [ordered]@{path=[IO.Path]::GetRelativePath($stage,$_.FullName);sha256=(Get-FileHash -LiteralPath $_.FullName).Hash}
})
[ordered]@{schemaVersion=1;commit=(& git -C $PSScriptRoot rev-parse HEAD);apiRevision=1;platform=$Platform;configuration=$Configuration;sourceIdentity=$receipt.sourceIdentity;files=$packageFiles}|
    ConvertTo-Json -Depth 6|Set-Content -LiteralPath (Join-Path $stage 'package-receipt.json') -Encoding utf8
$zip=Join-Path $root "RedMonitor-$Platform-$($Configuration.Replace(' ','-')).zip"
Compress-Archive -Path "$stage/*" -DestinationPath $zip
if ($CiSmokeResultPath) {
    Import-Module (Join-Path $CiEngineRoot 'Tools/Modules/Ci.PackageSmoke.psm1')
    $smokeHash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
}
$smokeStatus = 'failed'
try {
    $extracted=Join-Path $root 'extracted'
    Expand-Archive -LiteralPath $zip -DestinationPath $extracted
    foreach($file in $packageFiles){
        if((Get-FileHash -LiteralPath (Join-Path $extracted $file.path)).Hash -cne $file.sha256){throw "Package extraction changed $($file.path)"}
    }
    foreach($notice in 'THIRD-PARTY-NOTICES.md','DxUi-THIRD-PARTY-NOTICES.md','DxUi-licenses/THIRD-PARTY-NOTICES.md'){
        $page=Join-Path $extracted $notice
        $links=[regex]::Matches([IO.File]::ReadAllText($page),'\]\((?![a-zA-Z][a-zA-Z0-9+.-]*:|#)([^\s)]+)\)')
        foreach($link in $links){
            $relative=$link.Groups[1].Value
            $destination=[IO.Path]::GetFullPath($relative,(Split-Path -Parent $page))
            if(-not $destination.StartsWith($extracted+'\',[StringComparison]::OrdinalIgnoreCase) -or
                -not (Test-Path -LiteralPath $destination -PathType Leaf)){
                throw "Broken local notice link in $notice to $relative"
            }
        }
    }
    if(Test-Path -LiteralPath (Join-Path $extracted 'Common.dll')){
        throw 'Standalone package contains a legacy shared DLL.'
    }
    if($Configuration -eq 'Release' -and ($Platform -eq 'x64' -or [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64')){
        $smokeLocalAppData=Join-Path $root 'smoke-localappdata'
        $exePath=Join-Path $extracted 'RedMonitor.exe'
        $invokeSmoke={
            param([string[]]$SmokeArgs,[int]$ExpectedExit,[string]$Label)
            $start=[Diagnostics.ProcessStartInfo]::new($exePath)
            foreach($arg in $SmokeArgs){$start.ArgumentList.Add($arg)}
            $start.WorkingDirectory=$extracted
            $start.UseShellExecute=$false;$start.CreateNoWindow=$true
            $start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
            $start.Environment['PATH']=Join-Path $env:SystemRoot 'System32'
            $start.Environment['LOCALAPPDATA']=$smokeLocalAppData
            $process=[Diagnostics.Process]::new();$process.StartInfo=$start
            try{
                if(-not $process.Start()){throw "Could not launch extracted smoke: $Label"}
                $stdout=$process.StandardOutput.ReadToEndAsync();$stderr=$process.StandardError.ReadToEndAsync()
                if(-not $process.WaitForExit(30000)){$process.Kill($true);$process.WaitForExit();throw "Owned smoke timed out: $Label"}
                $outText=$stdout.GetAwaiter().GetResult()
                $errText=$stderr.GetAwaiter().GetResult()
                if($process.ExitCode -ne $ExpectedExit){
                    throw "Extracted smoke '$Label' exited $($process.ExitCode), expected $ExpectedExit.`n$outText$errText"
                }
                if(Test-Path -LiteralPath $smokeLocalAppData){
                    $created=@(Get-ChildItem -LiteralPath $smokeLocalAppData -Recurse -Force -ErrorAction SilentlyContinue)
                    if($created.Count -gt 0){throw "Extracted smoke '$Label' wrote to isolated LOCALAPPDATA."}
                }
                [pscustomobject]@{stdout=$outText;stderr=$errText}
            }finally{$process.Dispose()}
        }
        $contract=& $invokeSmoke @('--runtime-contract') 0 'runtime-contract'
        [IO.File]::WriteAllText((Join-Path $root 'runtime-contract.log'),$contract.stdout+$contract.stderr)
        $help=& $invokeSmoke @('--help') 0 'help'
        [IO.File]::WriteAllText((Join-Path $root 'help.log'),$help.stdout+$help.stderr)
        if($help.stdout -notmatch 'RedMonitor' -or $help.stdout -notmatch '--runtime-contract'){
            throw 'Extracted --help output is missing expected RedMonitor production switches.'
        }
        foreach($forbidden in @('--crash-probe','--failure-report-self-test','--chrome-selftest','--monitor-scrollback-selftest','--monitor-etw-burst-','--perf')){
            if($help.stdout.Contains($forbidden,[StringComparison]::OrdinalIgnoreCase)){
                throw "Extracted Production Release --help leaked gated switch: $forbidden"
            }
        }
        $refusedSwitches=@(
            '--crash-probe',
            '--crash-probe-worker',
            '--crash-probe-watcher-allocation',
            '--crash-probe-layout-allocation',
            '--crash-probe-dxui',
            '--failure-report-self-test',
            '--chrome-selftest',
            '--monitor-scrollback-selftest',
            '--monitor-etw-burst-mode=latency',
            '--monitor-etw-burst-count=10',
            '--monitor-etw-burst-size=64',
            '--perf',
            '--perf=smoke.jsonl'
        )
        foreach($switch in $refusedSwitches){
            $null=& $invokeSmoke @($switch) 2 "refuse-$switch"
        }
        $smokeStatus = 'passed'
    } else {
        $smokeStatus = 'skipped'
    }
} finally {
    if ($CiSmokeResultPath) {
        Write-CiPackageSmokeResult -Root $PSScriptRoot -Path $CiSmokeResultPath -Platform $Platform -Status $smokeStatus `
            -RunnableArchive $zip -RunnableSha256 $smokeHash
    }
}
Write-Host "Package: $zip"
if($PassThru){[pscustomobject]@{zip=$zip;stage=$stage;extracted=$extracted}}
} finally {$lease.ReleaseMutex();$lease.Dispose()}
