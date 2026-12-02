# Alpakit for PortalHub: Dev by default, -Release for all targets including servers.
# Alpakit's cook loads every plugin under Mods/GameFeatures,
# and one game feature mod without its FGGameFeatureData asset fails the cook for all of them
# (exit 25, Plugin_Missing_GameFeatureData). Such mods' junctions are unlinked for the run and
# put back afterwards, even if the run fails or the window is interrupted.
param([switch]$Release)

$gameFeatures = "C:\SF\SML\Mods\GameFeatures"
$unlinked = @()

foreach ($dir in Get-ChildItem $gameFeatures -Directory -Force) {
    $uplugin = Join-Path $dir.FullName "$($dir.Name).uplugin"
    if ($dir.LinkType -ne "Junction" -or -not (Test-Path $uplugin)) { continue }
    if ((Get-Content $uplugin -Raw) -notmatch '"BuiltInInitialFeatureState"') { continue }
    if (Test-Path (Join-Path $dir.FullName "Content\$($dir.Name).uasset")) { continue }

    $unlinked += [pscustomobject]@{ Link = $dir.FullName; Target = [string]$dir.Target }
    Write-Host "Unlinking $($dir.Name) for this run (no game feature data asset)." -ForegroundColor Yellow
    cmd /c rmdir "$($dir.FullName)"
}

try {
    & C:\SF\scripts\alpakit.ps1 -Mod PortalHub -Release:$Release
} finally {
    foreach ($u in $unlinked) {
        cmd /c mklink /J "$($u.Link)" "$($u.Target)" | Out-Null
        Write-Host "Relinked $(Split-Path $u.Link -Leaf)." -ForegroundColor DarkGray
    }
}
