<#
.SYNOPSIS
    Scans vanilla and modded Door Kickers 2 weapon XMLs (friendly & enemy firearms,
    ammo, and muzzle attachments - excluding launchers, handhelds, melee, tasers, etc.)
    for tracerTemplate entries and appends any missing ParticleSystem overrides to
    No Bullet Trails (NBT)'s effects\particles_nbt.xml.
#>
param(
    [string]$NbtXmlPath = "",
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"

# --- 1. Auto-discover Steam libraries & DK2 paths ---
function Get-SteamLibraryPaths {
    $libs = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $steamRoots = @(
        "C:\Program Files (x86)\Steam",
        "C:\Program Files\Steam",
        "C:\SteamLibrary"
    )
    try {
        $regPath = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction SilentlyContinue).SteamPath
        if ($regPath) { $steamRoots += ($regPath -replace '/', '\') }
    } catch {}

    foreach ($r in $steamRoots) {
        if (-not $r -or -not (Test-Path $r)) { continue }
        [void]$libs.Add($r)
        $vdf = Join-Path $r "steamapps\libraryfolders.vdf"
        if (Test-Path $vdf) {
            $txt = Get-Content -Raw -Encoding UTF8 $vdf -ErrorAction SilentlyContinue
            foreach ($m in [regex]::Matches($txt, '"path"\s+"([^"]+)"')) {
                $p = $m.Groups[1].Value -replace '\\\\', '\'
                if (Test-Path $p) { [void]$libs.Add($p) }
            }
        }
    }
    return @($libs)
}

$steamLibs = Get-SteamLibraryPaths
$scanRoots = [System.Collections.Generic.List[string]]::new()
$nbtCandidates = [System.Collections.Generic.List[string]]::new()

foreach ($lib in $steamLibs) {
    $gameDataEqp = Join-Path $lib "steamapps\common\DoorKickers2\data\equipment"
    if (Test-Path $gameDataEqp) { $scanRoots.Add($gameDataEqp) }

    $gameMods = Join-Path $lib "steamapps\common\DoorKickers2\mods"
    if (Test-Path $gameMods) { $scanRoots.Add($gameMods) }

    $wsRoot = Join-Path $lib "steamapps\workshop\content\1239080"
    if (Test-Path $wsRoot) {
        $scanRoots.Add($wsRoot)
        $wsNbt = Join-Path $wsRoot "3608052934\effects\particles_nbt.xml"
        if (Test-Path $wsNbt) { $nbtCandidates.Add($wsNbt) }
    }
}

$localAppData = $env:LOCALAPPDATA
if ($localAppData) {
    foreach ($rel in @(
        "KillHouseGames\DoorKickers2\mods",
        "KillHouseGames\DoorKickers2\mods_upload",
        "Packages\killhousegames.doorkickers2.sandbox\AC\KillHouseGames\DoorKickers2\mods",
        "Packages\killhousegames.doorkickers2.sandbox\AC\KillHouseGames\DoorKickers2\mods_upload"
    )) {
        $p = Join-Path $localAppData $rel
        if (Test-Path $p) { $scanRoots.Add($p) }
    }
}

# Resolve NBT particles_nbt.xml
if (-not $NbtXmlPath) {
    if ($nbtCandidates.Count -gt 0) {
        $NbtXmlPath = $nbtCandidates[0]
    } else {
        # Fallback: search scanRoots for particles_nbt.xml
        foreach ($sr in $scanRoots) {
            $found = Get-ChildItem -Path $sr -Filter "particles_nbt.xml" -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($found) { $NbtXmlPath = $found.FullName; break }
        }
    }
}

if (-not $NbtXmlPath -or -not (Test-Path $NbtXmlPath)) {
    Write-Host "[ERROR] Could not locate No Bullet Trails (particles_nbt.xml)." -ForegroundColor Red
    Write-Host "        Make sure No Bullet Trails (Workshop ID 3608052934) is installed," -ForegroundColor Yellow
    Write-Host "        or pass -NbtXmlPath '<path to particles_nbt.xml>'." -ForegroundColor Yellow
    exit 1
}

Write-Host "[INFO] NBT XML : $NbtXmlPath" -ForegroundColor Cyan
Write-Host "[INFO] Scanning $($scanRoots.Count) root(s) for vanilla & modded firearm tracerTemplates..." -ForegroundColor Cyan

# --- 2. Exclusion rules (launchers, handhelds, melee, tasers, drones, explosives) ---
$excludedCatRegex  = '(?i)\b(rpg|launcher|melee|knife|rangefinder|lesslethal|utility|handheld|breach|explosive|grenade|drone|taser|stun|rocket)\b'
$excludedNameRegex = '(?i)(AT4|RPG|CarlGustav|M320|M79|M72|MAAWS|Javelin|Panzerfaust|Bazooka|Drone|Bayonet|Knife|Melee|Taser|Stun|Flare|SmokeLauncher|Flashbang|Grenade|Claymore|SlapCharge|BreachingCharge|Rocket|Missile)'
$excludedTmplRegex = '(?i)(taser|rocket|rpg|grenade|flare|launcher|missile|lesslethal|stun|melee|drone|smoke_launcher)'

$blockPattern = [regex]::new('(?is)<(Firearm|Ammo|Muzzle)\b([^>]*)>(.*?)</\1>')
$selfClosePat = [regex]::new('(?is)<(Ammo|Muzzle)\b([^>]*)/?>')
$attrNamePat  = [regex]::new('(?i)\bname\s*=\s*"([^"]+)"')
$attrCatPat   = [regex]::new('(?i)\bcategory\s*=\s*"([^"]+)"')
$tracerPat    = [regex]::new('(?i)\btracerTemplate\s*=\s*"([^"]+)"')
$projPat      = [regex]::new('(?i)<Projectile\b')
$zeroMagPat   = [regex]::new('(?i)\broundsPerMagazine\s*=\s*"0"')

$detected = [System.Collections.Generic.Dictionary[string, string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$scannedFiles = 0

foreach ($root in $scanRoots) {
    $xmlFiles = Get-ChildItem -Path $root -Filter "*.xml" -Recurse -File -ErrorAction SilentlyContinue
    foreach ($f in $xmlFiles) {
        # Skip particle/localization/map files quickly by name
        if ($f.Name -match '(?i)^(mod|options|particles|localization|strings|gui|ui|hud)') { continue }
        $raw = $null
        try {
            $raw = [System.IO.File]::ReadAllText($f.FullName)
        } catch { continue }
        if (-not $raw -or $raw.IndexOf("tracerTemplate", [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
            continue
        }
        $scannedFiles++

        # Parse paired <Firearm>, <Ammo>, <Muzzle> blocks
        foreach ($bm in $blockPattern.Matches($raw)) {
            $tag   = $bm.Groups[1].Value
            $attrs = $bm.Groups[2].Value
            $body  = $bm.Groups[3].Value

            if ($body.IndexOf("tracerTemplate", [System.StringComparison]::OrdinalIgnoreCase) -lt 0 -and
                $attrs.IndexOf("tracerTemplate", [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
                continue
            }

            $catVal  = if ($attrCatPat.IsMatch($attrs))  { $attrCatPat.Match($attrs).Groups[1].Value }  else { "" }
            $nameVal = if ($attrNamePat.IsMatch($attrs)) { $attrNamePat.Match($attrs).Groups[1].Value } else { "" }

            if ($catVal -and $catVal -match $excludedCatRegex)   { continue }
            if ($nameVal -and $nameVal -match $excludedNameRegex) { continue }
            if ($tag -ieq "Firearm") {
                if ($projPat.IsMatch($body))    { continue }
                if ($zeroMagPat.IsMatch($body)) { continue }
            }

            $combined = $attrs + " " + $body
            foreach ($tm in $tracerPat.Matches($combined)) {
                $tName = $tm.Groups[1].Value.Trim()
                if (-not $tName) { continue }
                if ($tName -match $excludedTmplRegex) { continue }
                if (-not $detected.ContainsKey($tName)) {
                    $detected[$tName] = $f.Name
                }
            }
        }

        # Also catch self-closing <Ammo ... tracerTemplate="..."/> or <Muzzle ... tracerTemplate="..."/>
        foreach ($sm in $selfClosePat.Matches($raw)) {
            $attrs = $sm.Groups[2].Value
            if ($attrs.IndexOf("tracerTemplate", [System.StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
            $nameVal = if ($attrNamePat.IsMatch($attrs)) { $attrNamePat.Match($attrs).Groups[1].Value } else { "" }
            if ($nameVal -and $nameVal -match $excludedNameRegex) { continue }
            foreach ($tm in $tracerPat.Matches($attrs)) {
                $tName = $tm.Groups[1].Value.Trim()
                if (-not $tName) { continue }
                if ($tName -match $excludedTmplRegex) { continue }
                if (-not $detected.ContainsKey($tName)) {
                    $detected[$tName] = $f.Name
                }
            }
        }
    }
}

Write-Host "[INFO] Scanned $scannedFiles weapon XML file(s). Found $($detected.Count) firearm tracerTemplate(s)." -ForegroundColor Cyan

# --- 3. Compare against existing entries in particles_nbt.xml ---
$nbtRaw = [System.IO.File]::ReadAllText($NbtXmlPath)
$existing = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($em in [regex]::Matches($nbtRaw, '(?i)<ParticleSystem\b[^>]*\bname\s*=\s*"([^"]+)"')) {
    [void]$existing.Add($em.Groups[1].Value.Trim())
}

$missing = [System.Collections.Generic.List[string]]::new()
foreach ($k in ($detected.Keys | Sort-Object)) {
    if (-not $existing.Contains($k)) {
        $missing.Add($k)
    }
}

if ($missing.Count -eq 0) {
    Write-Host ""
    Write-Host "[OK] All $($detected.Count) detected firearm tracer templates are already covered by NBT!" -ForegroundColor Green
    exit 0
}

Write-Host ""
Write-Host "[NEW] Found $($missing.Count) missing firearm tracer template(s) to add to NBT:" -ForegroundColor Yellow
foreach ($m in $missing) {
    Write-Host "  + $m  (from $($detected[$m]))" -ForegroundColor Yellow
}

if ($DryRun) {
    Write-Host ""
    Write-Host "[DRY-RUN] No files were modified." -ForegroundColor Cyan
    exit 0
}

# --- 4. Backup and append missing entries to particles_nbt.xml ---
$bakPath = "$NbtXmlPath.bak_$(Get-Date -Format 'yyyyMMdd_HHmmss')"
Copy-Item -LiteralPath $NbtXmlPath -Destination $bakPath -Force
Write-Host ""
Write-Host "[BACKUP] Created: $bakPath" -ForegroundColor Gray

$sb = [System.Text.StringBuilder]::new()
[void]$sb.AppendLine("")
[void]$sb.AppendLine("    <!-- Auto-detected by Tracer Customization (Scan_NBT_Tracers.bat) on $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') -->")
foreach ($m in $missing) {
    $escaped = [System.Security.SecurityElement]::Escape($m)
    [void]$sb.AppendLine("    <ParticleSystem name=`"$escaped`" poolSize=`"1`">")
    [void]$sb.AppendLine("    </ParticleSystem>")
}

$closeIdx = $nbtRaw.LastIndexOf("</Particles>", [System.StringComparison]::OrdinalIgnoreCase)
if ($closeIdx -lt 0) {
    Write-Host "[ERROR] Could not find </Particles> closing tag in $NbtXmlPath." -ForegroundColor Red
    exit 1
}

$updatedXml = $nbtRaw.Substring(0, $closeIdx) + $sb.ToString() + $nbtRaw.Substring($closeIdx)
[System.IO.File]::WriteAllText($NbtXmlPath, $updatedXml, [System.Text.UTF8Encoding]::new($false))

Write-Host "[OK] Added $($missing.Count) tracer template(s) to $NbtXmlPath!" -ForegroundColor Green
