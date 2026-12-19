param(
    [Parameter(Mandatory = $true)]
    [string]$Repo,

    [Parameter(Mandatory = $true)]
    [string]$Tag,

    [string]$ReleaseName = "",
    [string]$Notes = "BMW NBT EVO ID6 QNX 6.5.0 ARMv7 CarLink package",
    [string]$AssetPath = "d:\anti\car\headunit\nbt-carlink-qnx-armv7.tar.gz",
    [string]$Token = ""
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $AssetPath)) {
    throw "未找到车机包文件：$AssetPath，请先在 WSL QNX-Dev 中完成编译。"
}

if ([string]::IsNullOrWhiteSpace($Token)) {
    $sec = Read-Host "请输入具备该仓库 Contents(Read & Write) 权限的 GitHub Token (输入时隐藏)" -AsSecureString
    $bstr = [System.Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec)
    try {
        $Token = [System.Runtime.InteropServices.Marshal]::PtrToStringAuto($bstr)
    } finally {
        [System.Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr)
    }
}

$Token = $Token.Trim()
if ([string]::IsNullOrWhiteSpace($Token)) {
    throw "GitHub Token 不能为空。"
}

$Repo = $Repo.Trim().Trim('/')
if ([string]::IsNullOrWhiteSpace($ReleaseName)) {
    $ReleaseName = "NBT-CarLink $Tag"
}

$headers = @{
    "Authorization"        = "Bearer $Token"
    "Accept"               = "application/vnd.github+json"
    "X-GitHub-Api-Version" = "2022-11-28"
    "User-Agent"           = "NBT-CarLink-Publisher/0.8"
}

$apiBase = "https://api.github.com/repos/$Repo"

Write-Host "[1/2] 检查或创建 Release: $Repo @ $Tag ..." -ForegroundColor Cyan
$release = $null
try {
    $release = Invoke-RestMethod -Uri "$apiBase/releases/tags/$Tag" -Headers $headers -Method Get
    Write-Host "已存在同名 Release (ID=$($release.id))，将复用并更新附件。" -ForegroundColor Yellow
} catch {
    $payload = @{
        tag_name   = $Tag
        name       = $ReleaseName
        body       = $Notes
        draft      = $false
        prerelease = $false
    } | ConvertTo-Json -Depth 4
    $release = Invoke-RestMethod -Uri "$apiBase/releases" -Headers $headers -Method Post -ContentType "application/json; charset=utf-8" -Body ([System.Text.Encoding]::UTF8.GetBytes($payload))
    Write-Host "已创建新 Release (ID=$($release.id))。" -ForegroundColor Green
}

$fileInfo = Get-Item $AssetPath
$assetName = $fileInfo.Name

# Delete existing asset with same name if re-uploading
if ($release.assets) {
    foreach ($existing in $release.assets) {
        if ($existing.name -eq $assetName) {
            Write-Host "移除旧同名附件 $assetName (AssetID=$($existing.id))..." -ForegroundColor Yellow
            Invoke-RestMethod -Uri "$apiBase/releases/assets/$($existing.id)" -Headers $headers -Method Delete | Out-Null
        }
    }
}

$uploadUrl = ($release.upload_url -replace '\{\?.*\}$', '') + "?name=$([System.Uri]::EscapeDataString($assetName))"
Write-Host "[2/2] 正在上传 $assetName ($([math]::Round($fileInfo.Length / 1KB, 1)) KB) ..." -ForegroundColor Cyan

$uploadHeaders = @{
    "Authorization" = "Bearer $Token"
    "Accept"        = "application/vnd.github+json"
    "User-Agent"    = "NBT-CarLink-Publisher/0.8"
    "Content-Type"  = "application/gzip"
}

$bytes = [System.IO.File]::ReadAllBytes($fileInfo.FullName)
$uploaded = Invoke-RestMethod -Uri $uploadUrl -Headers $uploadHeaders -Method Post -Body $bytes

Write-Host ""
Write-Host "发布成功！" -ForegroundColor Green
Write-Host "Release 页面：$($release.html_url)"
Write-Host "附件名称：$($uploaded.name) ($([math]::Round($uploaded.size / 1KB, 1)) KB)"
Write-Host "现在打开手机 App -> 刷新在线车机包列表，即可看到 $Tag 并提前下载到本机！" -ForegroundColor Green
