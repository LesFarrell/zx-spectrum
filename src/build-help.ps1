param(
    [string]$Destination = (Join-Path (Split-Path -Parent $PSScriptRoot) 'redist/help')
)

$ErrorActionPreference = 'Stop'
$source = Join-Path (Split-Path -Parent $PSScriptRoot) 'docs/help'
$encoding = [Text.Encoding]::GetEncoding(1252)
$pages = @(Get-ChildItem -LiteralPath $source -Filter '*.html' -File | Sort-Object Name)
if (!$pages.Count) {
    throw "No manual pages found in $source"
}

$index = foreach ($page in $pages) {
    $html = [IO.File]::ReadAllText($page.FullName, $encoding)
    $title = [regex]::Match($html, '(?is)<title>(.*?)</title>').Groups[1].Value
    $body = [regex]::Match($html, '(?is)<body\b[^>]*>(.*?)</body>').Groups[1].Value
    $body = $body -replace '(?is)<(nav|script|form)\b[^>]*>.*?</\1>', ' '
    $body = $body -replace '(?is)<[^>]+>', ' '
    $text = ([Net.WebUtility]::HtmlDecode($body) -replace '\s+', ' ').Trim()
    if (!$title -or !$text) {
        throw "Missing manual title or body in $($page.Name)"
    }
    [pscustomobject]@{
        title = [Net.WebUtility]::HtmlDecode($title)
        url = $page.Name
        text = $text
    }
}

$destinationPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
New-Item -ItemType Directory -Path $destinationPath -Force | Out-Null
Copy-Item -LiteralPath $pages.FullName -Destination $destinationPath
Copy-Item -LiteralPath (Join-Path $source 'help.css'), (Join-Path $source 'search.js') -Destination $destinationPath
$json = ConvertTo-Json -InputObject @($index) -Compress
[IO.File]::WriteAllText((Join-Path $destinationPath 'search-index.js'),
    "window.zxHelpPages = $json;`n", [Text.UTF8Encoding]::new($false))
