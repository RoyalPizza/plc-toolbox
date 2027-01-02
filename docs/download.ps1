# Downloads the third-party reference documents into docs\downloaded\.
# That folder is git-ignored: these are other people's documents, kept locally only.
# What each one is for: docs\downloaded.md.
#
# Usage:  powershell -ExecutionPolicy Bypass -File docs\download.ps1 [-Force]
#
# Files already present are skipped unless -Force is given. Every PDF also gets a .txt
# sibling (pdftotext -layout) when pdftotext is available, so it can be grepped.

param([switch]$Force)

$ErrorActionPreference = "Stop"
$Root = Join-Path $PSScriptRoot "downloaded"

$Rockwell = "https://literature.rockwellautomation.com/idc/groups/literature/documents"
$OpENer   = "https://raw.githubusercontent.com/EIPStackGroup/OpENer/master"
$Abb      = "https://search.abb.com/library/Download.aspx?LanguageCode=en&DocumentPartId=&Action=Launch&DocumentID="
$Wshark   = "https://raw.githubusercontent.com/wireshark/wireshark/master/epan/dissectors"
$WsharkPn = "https://raw.githubusercontent.com/wireshark/wireshark/master/plugins/epan/profinet"
$Siemens  = "https://cache.industry.siemens.com/dl/files"

# Folder under docs\downloaded\, file name, URL.
$Files = @(
    @("rockwell", "843-um001_-en-p.pdf",      "$Rockwell/um/843-um001_-en-p.pdf"),
    @("rockwell", "843-in001_-en-p.pdf",      "$Rockwell/in/843-in001_-en-p.pdf"),
    @("rockwell", "843es-pp001_-en-p.pdf",    "$Rockwell/pp/843es-pp001_-en-p.pdf"),
    @("rockwell", "safety-at183_-en-p.pdf",   "$Rockwell/at/safety-at183_-en-p.pdf"),
    @("rockwell", "1734-um011_-en-p.pdf",     "$Rockwell/um/1734-um011_-en-p.pdf"),
    @("rockwell", "1734-um014_-en-p.pdf",     "$Rockwell/um/1734-um014_-en-p.pdf"),
    @("rockwell", "1734-in590_-en-p.pdf",     "$Rockwell/in/1734-in590_-en-p.pdf"),
    @("rockwell", "1734-in040_-en-p.pdf",     "$Rockwell/in/1734-in040_-en-p.pdf"),
    @("rockwell", "1756-in050_-en-p.pdf",     "$Rockwell/in/1756-in050_-en-p.pdf"),
    @("rockwell", "enet-in002_-en-p.pdf",     "$Rockwell/in/enet-in002_-en-p.pdf"),
    @("rockwell", "1756-td003_-en-e.pdf",     "$Rockwell/td/1756-td003_-en-e.pdf"),
    @("rockwell", "enet-um001_-en-p.pdf",     "$Rockwell/um/enet-um001_-en-p.pdf"),
    @("rockwell", "1756-um022_-en-p.pdf",     "$Rockwell/um/1756-um022_-en-p.pdf"),
    @("rockwell", "enet-um006_-en-p.pdf",     "$Rockwell/um/enet-um006_-en-p.pdf"),
    @("rockwell", "enet-rm002_-en-p.pdf",     "$Rockwell/rm/enet-rm002_-en-p.pdf"),
    @("rockwell", "enet-at002_-en-p.pdf",     "$Rockwell/at/enet-at002_-en-p.pdf"),

    @("odva", "PUB00213R0_EtherNetIP_Developers_Guide.pdf",
              "https://www.odva.org/wp-content/uploads/2020/05/PUB00213R0_EtherNetIP_Developers_Guide.pdf"),
    @("odva", "PUB00123R1_CIP_and_Family_of_CIP_Networks.pdf",
              "https://www.odva.org/wp-content/uploads/2020/06/PUB00123R1_Common-Industrial_Protocol_and_Family_of_CIP_Networks.pdf"),

    @("abb", "AC500_V3_PLC_Automation_Manual_3ADR010583.pdf", "$Abb3ADR010583"),
    @("abb", "AC500_V3_Hardware_Manual_3ADR010278.pdf", "$Abb3ADR010278"),
    @("abb", "AC500_V3_System_Manual_3ADR011074.pdf", "$Abb3ADR011074"),
    @("abb", "AC500-S_Safety_User_Manual_V1.3.2_3ADR025091M0212.pdf", "$Abb3ADR025091M0212"),

    @("siemens", "PROFINET_with_STEP7_V18_49948856.pdf", "$Siemens/856/49948856/att_897210/v1/profinet_step7_v18_function_manual_en-US_en-US.pdf"),
    @("siemens", "Communication_Function_Manual_109767623.pdf", "$Siemens/623/109767623/att_986633/v1/Communication_Fct_en-US.pdf"),
    @("siemens", "PNIO_DevKits_Interface_V4.7.0_109782249.pdf", "$Siemens/249/109782249/att_1040117/v1/Interface_Description_PN_IO_DevKits_V4.7.0.pdf"),
    @("siemens", "PRONETA_V3.2_67460624.pdf", "$Siemens/624/67460624/att_1072470/v1/PRONETA_Documentation_V3_2_en.pdf"),

    @("rfc", "rfc826.txt",  "https://www.rfc-editor.org/rfc/rfc826.txt"),
    @("rfc", "rfc5227.txt", "https://www.rfc-editor.org/rfc/rfc5227.txt"),
    @("rfc", "rfc894.txt",  "https://www.rfc-editor.org/rfc/rfc894.txt"),
    @("rfc", "rfc919.txt",  "https://www.rfc-editor.org/rfc/rfc919.txt"),
    @("rfc", "rfc922.txt",  "https://www.rfc-editor.org/rfc/rfc922.txt"),
    @("rfc", "rfc951.txt",  "https://www.rfc-editor.org/rfc/rfc951.txt"),
    @("rfc", "rfc1533.txt", "https://www.rfc-editor.org/rfc/rfc1533.txt"),
    @("rfc", "rfc1542.txt", "https://www.rfc-editor.org/rfc/rfc1542.txt"),
    @("rfc", "rfc2131.txt", "https://www.rfc-editor.org/rfc/rfc2131.txt"),
    @("rfc", "rfc2132.txt", "https://www.rfc-editor.org/rfc/rfc2132.txt"),
    @("rfc", "rfc3396.txt", "https://www.rfc-editor.org/rfc/rfc3396.txt"),

    @("opener", "LICENSE.txt",            "$OpENer/license.txt"),
    @("opener", "cipcommon.c",            "$OpENer/source/src/cip/cipcommon.c"),
    @("opener", "cipconnectionmanager.h", "$OpENer/source/src/cip/cipconnectionmanager.h"),
    @("opener", "cipethernetlink.c",      "$OpENer/source/src/cip/cipethernetlink.c"),
    @("opener", "cipethernetlink.h",      "$OpENer/source/src/cip/cipethernetlink.h"),
    @("opener", "cipidentity.c",          "$OpENer/source/src/cip/cipidentity.c"),
    @("opener", "cipidentity.h",          "$OpENer/source/src/cip/cipidentity.h"),
    @("opener", "cipmessagerouter.c",     "$OpENer/source/src/cip/cipmessagerouter.c"),
    @("opener", "ciptcpipinterface.c",    "$OpENer/source/src/cip/ciptcpipinterface.c"),
    @("opener", "ciptcpipinterface.h",    "$OpENer/source/src/cip/ciptcpipinterface.h"),
    @("opener", "ciptypes.h",             "$OpENer/source/src/cip/ciptypes.h"),
    @("opener", "cpf.c",                  "$OpENer/source/src/enet_encap/cpf.c"),
    @("opener", "cpf.h",                  "$OpENer/source/src/enet_encap/cpf.h"),
    @("opener", "encap.c",                "$OpENer/source/src/enet_encap/encap.c"),
    @("opener", "encap.h",                "$OpENer/source/src/enet_encap/encap.h"),

    @("wireshark", "packet-cip.c",  "$Wshark/packet-cip.c"),
    @("wireshark", "packet-cip.h",  "$Wshark/packet-cip.h"),
    @("wireshark", "packet-dhcp.c", "$Wshark/packet-dhcp.c"),
    @("wireshark", "packet-enip.c", "$Wshark/packet-enip.c"),
    @("wireshark", "packet-enip.h", "$Wshark/packet-enip.h"),
    @("wireshark", "packet-pn-dcp.c", "$WsharkPn/packet-pn-dcp.c"),
    @("wireshark", "packet-dcerpc-pn-io.c", "$WsharkPn/packet-dcerpc-pn-io.c"),

    @("", "ieee-oui.csv", "https://standards-oui.ieee.org/oui/oui.csv")
)

# The Npcap SDK is a zip. Everything but the import libraries is kept.
$NpcapUrl = "https://npcap.com/dist/npcap-sdk-1.16.zip"

# Windows 10 and later ship curl.exe. It is used instead of Invoke-WebRequest because
# some of these sites refuse PowerShell's user agent.
function Download($url, $path) {
    & curl.exe --silent --show-error --fail --location --user-agent "curl/8.0" --output "$path.part" "$url"
    if ($LASTEXITCODE -ne 0) {
        if (Test-Path "$path.part") { Remove-Item "$path.part" }
        return $false
    }
    Move-Item -Force "$path.part" $path
    return $true
}

$pdftotext = Get-Command pdftotext -ErrorAction SilentlyContinue
if (-not $pdftotext -and (Test-Path "$env:ProgramFiles\Git\mingw64\bin\pdftotext.exe")) {
    $pdftotext = Get-Item "$env:ProgramFiles\Git\mingw64\bin\pdftotext.exe"
}
if (-not $pdftotext) { Write-Host "pdftotext not found: PDFs get no .txt sibling." }

$failed = @()

foreach ($f in $Files) {
    $dir  = Join-Path $Root $f[0]
    $path = Join-Path $dir $f[1]
    New-Item -ItemType Directory -Force $dir | Out-Null

    if ((Test-Path $path) -and -not $Force) {
        Write-Host "have  $($f[0])\$($f[1])"
    } elseif (Download $f[2] $path) {
        Write-Host "got   $($f[0])\$($f[1])"
    } else {
        Write-Host "FAIL  $($f[0])\$($f[1])  $($f[2])"
        $failed += $f[2]
        continue
    }

    $txt = [IO.Path]::ChangeExtension($path, ".txt")
    if ($pdftotext -and $path.EndsWith(".pdf") -and ((-not (Test-Path $txt)) -or $Force)) {
        & $pdftotext.Source -layout $path $txt
    }
}

$npcap = Join-Path $Root "npcap"
if ((Test-Path $npcap) -and -not $Force) {
    Write-Host "have  npcap"
} else {
    $zip = Join-Path $env:TEMP "npcap-sdk.zip"
    if (Download $NpcapUrl $zip) {
        if (Test-Path $npcap) { Remove-Item -Recurse -Force $npcap }
        Expand-Archive -Force $zip $npcap
        Remove-Item $zip
        if (Test-Path "$npcap\Lib") { Remove-Item -Recurse -Force "$npcap\Lib" }
        Write-Host "got   npcap"
    } else {
        Write-Host "FAIL  npcap  $NpcapUrl"
        $failed += $NpcapUrl
    }
}

Write-Host ""
Write-Host "Not downloadable, get by hand if wanted:"
Write-Host "  rockwell\1756-in603c-en-p.pdf  old 1756-EN2T install instructions (2010). Gone from"
Write-Host "                                 Rockwell's library; 1756-in050 replaces it."

if ($failed.Count -gt 0) {
    Write-Host ""
    Write-Host "$($failed.Count) download(s) failed. Run again later; files already here are kept."
    exit 1
}
