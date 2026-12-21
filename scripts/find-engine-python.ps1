# Print the full path of the Unreal Engine's bundled python.exe for the project this plugin is in.
# Used by gameiq_query.cmd / gameiq_query.sh when no Python 3 is on PATH. Exit 1 when none is found.
#
# Order: an engine above the plugin folder (the plugin installed inside an engine, or a project inside
# an engine source tree), then the .uproject above the plugin, resolved through its EngineAssociation
# (launcher registry, source-build registry, Program Files) by Resolve-GameIQEngine.

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "GameIQCommon.ps1")

# UE 5.9 keeps Python in a versioned folder; 5.8 and older do not.
$relatives = @("3.13\Win64", "Win64") | ForEach-Object { "Engine\Binaries\ThirdParty\Python3\$_\python.exe" }
$pluginDir = Split-Path $PSScriptRoot -Parent

$dir = $pluginDir
while ($dir) {
    foreach ($relative in $relatives) {
        $candidate = Join-Path $dir $relative
        if (Test-Path $candidate -PathType Leaf) { Write-Output $candidate; exit 0 }
    }
    $dir = Split-Path $dir -Parent
}

$dir = $pluginDir
while ($dir) {
    $uproject = @(Get-ChildItem -Path $dir -Filter "*.uproject" -File -ErrorAction SilentlyContinue) | Select-Object -First 1
    if ($uproject) {
        try {
            $engine = Resolve-GameIQEngine $uproject.FullName
            foreach ($relative in $relatives) {
                $candidate = Join-Path $engine $relative
                if (Test-Path $candidate -PathType Leaf) { Write-Output $candidate; exit 0 }
            }
        } catch {}
        break
    }
    $dir = Split-Path $dir -Parent
}
exit 1
