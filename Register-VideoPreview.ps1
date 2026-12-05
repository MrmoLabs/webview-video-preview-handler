[CmdletBinding()]
param([switch]$Uninstall)

$ErrorActionPreference = 'Stop'
$handler = '{8EBA39E2-E4AE-4C0D-9C3B-5F1D8A7E2B4C}'
$previewInterface = '{8895b1c6-b41f-4c1c-a562-0d564250836f}'
$previewHost = '{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}'
$name = 'WebView2 Video Preview Handler'
$dll = Join-Path $PSScriptRoot 'bin\WebViewVideoPreview.dll'
$classKey = "Software\Classes\CLSID\$handler"
$serverKey = "$classKey\InprocServer32"
$extensions = '.mp4', '.m4v', '.mkv', '.mov', '.webm', '.3gp', '.3g2'
$optionalExtensions = @('.avi')
$extensions += $optionalExtensions
$listKey = 'Software\Microsoft\Windows\CurrentVersion\PreviewHandlers'
$registry = [Microsoft.Win32.Registry]::CurrentUser

function Read-RegistryValue($Root, [string]$Key, [string]$ValueName = '') {
    $opened = $Root.OpenSubKey($Key)
    if ($opened) {
        try { $opened.GetValue($ValueName) } finally { $opened.Dispose() }
    }
}

function Write-RegistryValue([string]$Key, [string]$ValueName, [string]$Value) {
    $opened = $registry.CreateSubKey($Key)
    try { $opened.SetValue($ValueName, $Value, 'String') } finally { $opened.Dispose() }
}

$owner = Read-RegistryValue $registry $serverKey
if ($Uninstall) {
    if ($owner -ne $dll) {
        throw 'This copy does not own the current-user preview handler registration.'
    }

    foreach ($extension in $extensions) {
        $extensionKey = "Software\Classes\$extension\shellex\$previewInterface"
        if ((Read-RegistryValue $registry $extensionKey) -eq $handler) {
            $registry.DeleteSubKey($extensionKey, $false)
        }
    }
    $listed = $registry.OpenSubKey($listKey, $true)
    if ($listed) {
        try { $listed.DeleteValue($handler, $false) } finally { $listed.Dispose() }
    }
    $registry.DeleteSubKeyTree($classKey, $false)
} else {
    if (!(Test-Path -LiteralPath $dll -PathType Leaf)) {
        throw 'Build the x64 preview handler before registering it.'
    }
    $classes = [Microsoft.Win32.Registry]::ClassesRoot
    $effectiveServer = Read-RegistryValue $classes "CLSID\$handler\InprocServer32"
    if ($effectiveServer -and $effectiveServer -ne $dll) {
        throw 'The preview handler class is already registered to another DLL. No values were changed.'
    }
    $availableExtensions = foreach ($extension in $extensions) {
        $conflict = $false
        $associations = $extension, (Read-RegistryValue $classes $extension), "SystemFileAssociations\$extension"
        foreach ($association in $associations) {
            if (!$association) { continue }
            $existing = Read-RegistryValue $classes "$association\shellex\$previewInterface"
            if ($existing -and $existing -ne $handler) {
                if ($extension -notin $optionalExtensions) {
                    throw "A different preview handler is already registered for $extension. No values were changed."
                }
                Write-Warning "Keeping the existing preview handler for $extension."
                $conflict = $true
                break
            }
        }
        if (!$conflict) { $extension }
    }

    Write-RegistryValue $classKey '' $name
    Write-RegistryValue $classKey 'AppID' $previewHost
    Write-RegistryValue $serverKey '' $dll
    Write-RegistryValue $serverKey 'ThreadingModel' 'Apartment'
    Write-RegistryValue $listKey $handler $name
    foreach ($extension in $availableExtensions) {
        Write-RegistryValue "Software\Classes\$extension\shellex\$previewInterface" '' $handler
    }
}

Add-Type -Name PreviewAssociation -Namespace ExplorerVideoPreview -MemberDefinition @'
    [System.Runtime.InteropServices.DllImport("shell32.dll")]
    internal static extern void SHChangeNotify(int eventId, uint flags, System.IntPtr item1, System.IntPtr item2);
    public static void Refresh() => SHChangeNotify(0x08000000, 0, System.IntPtr.Zero, System.IntPtr.Zero);
'@
[ExplorerVideoPreview.PreviewAssociation]::Refresh()
