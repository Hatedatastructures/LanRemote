[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$Wix,
    [Parameter(Mandatory)][string]$FirewallExtension,
    [string]$OutputDirectory,
    [string]$UtilExtension
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
$Archive = (Resolve-Path -LiteralPath $Archive).Path
$Wix = (Resolve-Path -LiteralPath $Wix).Path
$FirewallExtension = (Resolve-Path -LiteralPath $FirewallExtension).Path
if ($UtilExtension) {
    $UtilExtension = (Resolve-Path -LiteralPath $UtilExtension).Path
} else {
    $SiblingUtil = Join-Path (Split-Path -Parent $FirewallExtension) 'WixToolset.Util.wixext.dll'
    $UtilExtension = if (Test-Path -LiteralPath $SiblingUtil -PathType Leaf) { $SiblingUtil }
        else { 'WixToolset.Util.wixext' }
}
if (!$OutputDirectory) { $OutputDirectory = Join-Path $Repo 'dist\windows' }
$Output = [IO.Directory]::CreateDirectory($OutputDirectory).FullName
$Stage = [IO.Directory]::CreateDirectory((Join-Path $Output ('.installer-' + [Guid]::NewGuid().ToString('N')))).FullName
try {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($Archive, $Stage)
    $App = Join-Path $Stage 'LanRemote'
    foreach ($File in 'LanRemote.exe', 'LanRemoteReceiverService.exe', 'LanRemoteReceiverAgent.exe',
        'flutter_windows.dll', 'sha256.json', 'runtime-manifest.json') {
        if (!(Test-Path -LiteralPath (Join-Path $App $File) -PathType Leaf)) {
            throw "The Windows Flutter release archive must contain $File."
        }
    }
    $Version = (Get-Content -LiteralPath (Join-Path $App 'runtime-manifest.json') -Raw | ConvertFrom-Json).version
    if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw 'Expected the packaged client version in major.minor.patch format.' }
    $Inventory = @(Get-Content -LiteralPath (Join-Path $App 'sha256.json') -Raw | ConvertFrom-Json)
    $Files = Get-ChildItem -LiteralPath $App -Recurse -File
    $Checksums = @{}
    foreach ($Entry in $Inventory) { $Checksums.Add($Entry.path, $Entry.sha256) }
    foreach ($File in $Files) {
        $Relative = $File.FullName.Substring($App.Length + 1).Replace('\', '/')
        if ($Relative -eq 'sha256.json') { continue }
        if ($Checksums[$Relative] -ine (Get-FileHash -LiteralPath $File.FullName).Hash) {
            throw "Package checksum mismatch for $Relative."
        }
        $Checksums.Remove($Relative)
    }
    if ($Checksums.Count) { throw 'The release ZIP is missing files listed in its inventory.' }

    $Ns = 'http://wixtoolset.org/schemas/v4/wxs'
    $Xml = [xml]"<Wix xmlns='$Ns'><Fragment /></Wix>"
    $Fragment = $Xml.DocumentElement.FirstChild
    $DirectoryRef = $Xml.CreateElement('DirectoryRef', $Ns)
    $DirectoryRef.SetAttribute('Id', 'LanRemoteInstall')
    $null = $Fragment.AppendChild($DirectoryRef)
    $Group = $Xml.CreateElement('ComponentGroup', $Ns)
    $Group.SetAttribute('Id', 'Payload')
    $null = $Fragment.AppendChild($Group)
    $Directories = @{ $App = $DirectoryRef }
    $Hasher = [Security.Cryptography.SHA256]::Create()
    try {
        function PathId([string]$Prefix, [string]$Path) {
            $Bytes = [Text.Encoding]::UTF8.GetBytes($Path.ToUpperInvariant())
            $Digest = [BitConverter]::ToString($Hasher.ComputeHash($Bytes)).Replace('-', '')
            return $Prefix + $Digest.Substring(0, 25)
        }
        foreach ($Folder in Get-ChildItem -LiteralPath $App -Recurse -Directory | Sort-Object FullName) {
            $Directory = $Xml.CreateElement('Directory', $Ns)
            $Directory.SetAttribute('Id', (PathId 'Folder' $Folder.FullName.Substring($App.Length + 1)))
            $Directory.SetAttribute('Name', $Folder.Name)
            $null = $Directories[$Folder.Parent.FullName].AppendChild($Directory)
            $Directories.Add($Folder.FullName, $Directory)
        }
        foreach ($File in $Files) {
            if ($File.DirectoryName -eq $App -and $File.Name -in
                'LanRemote.exe','LanRemoteReceiverService.exe','LanRemoteReceiverAgent.exe') { continue }
            $Relative = $File.FullName.Substring($App.Length + 1)
            $Id = PathId 'File' $Relative
            $Component = $Xml.CreateElement('Component', $Ns)
            $Component.SetAttribute('Id', $Id)
            $Component.SetAttribute('Guid', '*')
            $Entry = $Xml.CreateElement('File', $Ns)
            $Entry.SetAttribute('Id', $Id)
            $Entry.SetAttribute('Source', $File.FullName)
            $Entry.SetAttribute('KeyPath', 'yes')
            $null = $Component.AppendChild($Entry)
            $null = $Directories[$File.DirectoryName].AppendChild($Component)
            $Reference = $Xml.CreateElement('ComponentRef', $Ns)
            $Reference.SetAttribute('Id', $Id)
            $null = $Group.AppendChild($Reference)
        }
    } finally { $Hasher.Dispose() }
    $Payload = Join-Path $Stage 'Payload.wxs'
    $Xml.Save($Payload)
    $Name = "LanRemote-$Version-win11-x64.msi"
    $TemporaryMsi = Join-Path $Stage $Name
    # 每次构建生成独立 ProductCode，配合 MajorUpgrade(AllowSameVersionUpgrades=yes) 确保双击覆盖同版本时必然执行完整卸载替换并重启服务。
    $ProductCode = '{' + [Guid]::NewGuid().ToString('D').ToUpperInvariant() + '}'
    $Args = @('build', '-arch', 'x64', '-d', "ProductVersion=$Version", '-d', "ProductCode=$ProductCode",
        '-d', "PayloadDir=$App",
        '-ext', $FirewallExtension, '-ext', $UtilExtension, '-intermediateFolder', (Join-Path $Stage 'wixobj'),
        '-o', $TemporaryMsi, (Join-Path $Repo 'Packaging\Windows\Receiver.wxs'), $Payload)
    if ([IO.Path]::GetExtension($Wix) -eq '.dll') { & dotnet --roll-forward Major $Wix @Args }
    else { & $Wix @Args }
    if ($LASTEXITCODE -ne 0) { throw 'Windows Installer build failed.' }
    $Hash = (Get-FileHash -LiteralPath $TemporaryMsi).Hash.ToLowerInvariant()
    $Msi = Join-Path $Output $Name
    Move-Item -Force -LiteralPath $TemporaryMsi -Destination $Msi
    "$Hash  $Name" | Set-Content -LiteralPath "$Msi.sha256" -Encoding ascii
    Write-Host "Windows installer written to $Msi"
} finally {
    $Resolved = (Resolve-Path -LiteralPath $Stage).Path
    if ((Split-Path -Parent $Resolved) -eq $Output -and (Split-Path -Leaf $Resolved) -match '^\.installer-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $Resolved -Recurse -Force
    }
}
