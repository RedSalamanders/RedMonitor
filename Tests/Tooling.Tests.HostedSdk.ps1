<# .SYNOPSIS Executes the actual adapter build/package branches with controlled SDK availability; no native work. #>
[CmdletBinding()]param()
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent
$tokens=$null;$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'Tools/Invoke-ProjectCi.ps1'),[ref]$tokens,[ref]$errors)
if($errors.Count){throw 'Adapter syntax failed.'}
$build=@($ast.FindAll({param($n) $n -is [Management.Automation.Language.IfStatementAst] -and $n.Extent.Text.StartsWith("if (`$Phase -in @('ReleaseTestBuild','Qualification','Production'))")},$true))
$package=@($ast.FindAll({param($n) $n -is [Management.Automation.Language.IfStatementAst] -and $n.Extent.Text.StartsWith("if (`$Phase -eq 'Production')") -and $n.Extent.Text.Contains("Run 'package.ps1'")},$true))
if($build.Count -ne 1 -or $package.Count -ne 1){throw 'Expected one actual build and production package branch.'}
$fixture=Join-Path $repo ('.build/hosted-sdk-controls/'+[guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory((Join-Path $fixture 'Dependencies'))
[void][IO.Directory]::CreateDirectory((Join-Path $fixture '.build/packages'))
Copy-Item (Join-Path $repo 'Dependencies/DxUi.lock.json') (Join-Path $fixture 'Dependencies/DxUi.lock.json')
$stage=[scriptblock]::Create(@'
param($Phase,$Configuration,$Platform,$Available,$root,$Probe)
$profile=@('-Platform',$Platform,'-Configuration',$Configuration);$number='123';$EngineRoot='controlled-engine';$context=@{fixture=$true}
function Import-Module {param($Name) if(-not $Name.EndsWith('Ci.SdkPreparation.psm1')){throw 'Unexpected SDK module.'};$Probe.imports++}
function Initialize-CiPinnedSdkInput {
    param($Context,$SourceCommit,$ApiRevision)
    $Probe.prepares++;$Probe.source=$SourceCommit;$Probe.api=$ApiRevision
    if($Available){return 'C:/synthetic workspace/.build/descriptor.json'}
}
function Run {param($Script,$CommandArguments) $Probe.commands.Add(@{script=$Script;arguments=@($CommandArguments)})}
function Write-CiProductionReceipt {param($Context,$Archives,$TestModeDisabled,$SmokePassed) $Probe.receipts++}
'@ + $build[0].Extent.Text + "`n" + $package[0].Extent.Text)
$count=0
foreach($phase in @('Static','ReleaseTestBuild','ReleaseTest','Production','Qualification')){
    foreach($configuration in @('Debug','Release','ASan Debug')){foreach($platform in @('x64','ARM64')){foreach($available in @($true,$false)){
        $probe=@{imports=0;prepares=0;source='';api=0;commands=[Collections.Generic.List[object]]::new();receipts=0}
        & $stage $phase $configuration $platform $available $fixture $probe
        $eligible=$configuration -ceq 'Release' -and $phase -cin @('ReleaseTestBuild','Production')
        if($probe.prepares -ne [int]$eligible -or $probe.imports -ne [int]$eligible){throw "Wrong SDK preparation role/profile: $phase/$configuration/$platform"}
        if($eligible -and ($probe.source -cne 'f2e328a0a26a18ca66bf4b2aea77bf010c9515e1' -or $probe.api -ne 4)){throw 'Adapter changed its actual lock.'}
        $expectedCommands=if($phase -ceq 'Production'){2}elseif($phase -cin @('ReleaseTestBuild','Qualification')){1}else{0}
        if($probe.commands.Count -ne $expectedCommands){throw 'Build/package command coverage changed.'}
        foreach($command in $probe.commands){
            $hasDescriptor='-DxUiSdkInputDescriptor' -cin $command.arguments
            if($hasDescriptor -ne ($eligible -and $available)){throw 'SDK hit/miss was not preserved through actual command arguments.'}
            if($hasDescriptor -and 'C:/synthetic workspace/.build/descriptor.json' -cnotin $command.arguments){throw 'SDK descriptor argument was split or substituted.'}
        }
        $count++
    }}}
}
Write-Host "PASS hosted SDK adapter: $count actual role/profile/architecture/availability combinations; no native qualification."

$fullSelection = @($ast.EndBlock.Statements | Where-Object {
    $_ -is [Management.Automation.Language.AssignmentStatementAst] -and $_.Left.Extent.Text -ceq '$manualFull'
})
$qualificationExit = @($ast.EndBlock.Statements | Where-Object {
    $_ -is [Management.Automation.Language.IfStatementAst] -and $_.Extent.Text.Contains('Explicit native qualification finished.')
})
if ($fullSelection.Count -ne 1 -or $qualificationExit.Count -ne 1) { throw 'Expected the real manual qualification routing.' }
$text = $ast.Extent.Text
$first = $fullSelection[0].Extent.StartOffset
$last = $qualificationExit[0].Extent.EndOffset
$manual = [scriptblock]::Create(@'
param($Platform,$Configuration,$QualificationScope,$root,$ManualCalls)
$Phase = 'Qualification'
$context = @{ fixture = $true }
$number = '123'
$profile = @('-Platform',$Platform,'-Configuration',$Configuration)
$evidenceDirectory = Join-Path $root '.build/test-runs'
[void][IO.Directory]::CreateDirectory($evidenceDirectory)
function Run {
    param($Script, $CommandArguments)
    $ManualCalls.Add(@{script=$Script;arguments=@($CommandArguments)})
    if ($Script -ceq 'test.ps1' -and 'ContainedInstallation' -cin $CommandArguments) {
        $installRun = [IO.Directory]::CreateDirectory((Join-Path $root '.build/installation-tests/exact'))
        $receiptPath = Join-Path $installRun.FullName 'receipt.json'
        @{passed=$true;packageReceiptSha256=('1'*64)} | ConvertTo-Json | Set-Content -LiteralPath $receiptPath
        [IO.File]::SetLastWriteTimeUtc($receiptPath, [DateTime]::UtcNow.AddDays(-1))
    }
}
function Invoke-CiAssertionProbe {
    param($Context,$Executable,$ExpectedExitCode)
    $ManualCalls.Add(@{script='assertion';arguments=@($Executable,$ExpectedExitCode)})
}
'@ + [Environment]::NewLine + $text.Substring($first, $last - $first))
foreach ($platform in 'x64','ARM64') {
    foreach ($configuration in 'Debug','Release','ASan Debug') {
        foreach ($scope in 'Normal','Full') {
            $run = Join-Path $fixture "$platform-$($configuration.Replace(' ','-'))-$scope"
            $fullRelease = $scope -ceq 'Full' -and $configuration -ceq 'Release'
            if ($fullRelease) {
                $previous = [IO.Directory]::CreateDirectory((Join-Path $run '.build/installation-tests/previous'))
                $previousReceipt = Join-Path $previous.FullName 'receipt.json'
                @{passed=$true;packageReceiptSha256=('2'*64)} | ConvertTo-Json | Set-Content -LiteralPath $previousReceipt
                [IO.File]::SetLastWriteTimeUtc($previousReceipt, [DateTime]::UtcNow.AddDays(1))
            }
            $sequence = [Collections.Generic.List[object]]::new()
            & $manual $platform $configuration $scope $run $sequence
            $expected = if ($fullRelease) { 'test.ps1,assertion,build.ps1,test.ps1' } else { 'test.ps1,assertion' }
            if (($sequence.script -join ',') -cne $expected -or ('-IncludeLiveEtw' -cin $sequence[0].arguments) -ne ($scope -ceq 'Full')) {
                throw "Incorrect qualification sequence for $platform $configuration $scope."
            }
            if ($fullRelease) {
                if ('-ProductionOnly' -cnotin $sequence[2].arguments -or 'false' -cnotin $sequence[2].arguments -or
                    'ContainedInstallation' -cnotin $sequence[3].arguments) {
                    throw "Full Release did not run the separate production installation check for $platform."
                }
                $retained = Get-Content -LiteralPath (Join-Path $run ".build/test-runs/contained-installation-$platform.json") -Raw | ConvertFrom-Json
                if ($retained.packageReceiptSha256 -cne ('1' * 64)) {
                    throw "Full Release did not retain the current installation receipt for $platform."
                }
            }
        }
    }
}
Write-Host 'PASS 12 actual manual qualification routes and their separate evidence.'
