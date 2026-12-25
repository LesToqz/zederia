# Copies the documents that go with the installer into one folder, with links that lead somewhere
# there. In the source tree they point to files in other folders: a document installed beside them is
# linked as that, LICENSE and NOTICE as the text files one folder up, the website's pictures at the
# website, and any other file of the source on GitHub, as it is in this version.
#   scripts/stage-docs.ps1 -Out build\package\stage\docs -Version 1.1.5
# Stops when a document still has a link to a file that is not there. Used by scripts/package.ps1.
param(
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$Version
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$documents = @('README.md', 'docs/MANUAL.md', 'docs/AGENT_GUIDE.md', 'docs/RELEASE_NOTES.md', 'docs/PARAMETERS.md')
$utf8 = New-Object System.Text.UTF8Encoding($false)
# A Markdown link's target, or an HTML src or href; not a web address, a mail address or a place in the document.
$link = [regex]'(?<before>\]\(|\b(?:src|href)=")(?<path>(?!https?:|mailto:|#)[^)"#\s]+)(?<rest>#[^)"\s]*)?'

New-Item -ItemType Directory -Force (Join-Path $Out 'images') | Out-Null
Copy-Item -Force (Join-Path $root 'plugin\brand\png\zederia-128.png') (Join-Path $Out 'images\zederia-128.png')

foreach ($document in $documents) {
    $from = Join-Path $root $document
    if (-not (Test-Path $from)) { throw "$document is missing" }
    $folder = Split-Path -Parent $from
    $text = $link.Replace([System.IO.File]::ReadAllText($from), [System.Text.RegularExpressions.MatchEvaluator] {
            param($found)
            $file = [System.IO.Path]::GetFullPath((Join-Path $folder $found.Groups['path'].Value))
            if (-not $file.StartsWith("$root\") -or -not (Test-Path -LiteralPath $file)) { return $found.Value } # the check below names it
            $source = $file.Substring($root.Length + 1).Replace('\', '/')
            $target = if ($documents -contains $source) { Split-Path -Leaf $source }
            elseif ($source -eq 'LICENSE' -or $source -eq 'NOTICE') { "../$source.txt" }
            elseif ($source -eq 'plugin/brand/png/zederia-128.png') { 'images/zederia-128.png' }
            elseif ($source -like 'website/*') { "https://lestoqz.github.io/zederia/$($source.Substring(8))" }
            else { "https://github.com/LesToqz/zederia/blob/v$Version/$source" }
            return $found.Groups['before'].Value + $target + $found.Groups['rest'].Value
        })
    [System.IO.File]::WriteAllText((Join-Path $Out (Split-Path -Leaf $document)), $text, $utf8)
}

# LICENSE.txt and NOTICE.txt are installed one folder up (installer/zederia.iss).
$dead = foreach ($document in $documents) {
    $name = Split-Path -Leaf $document
    foreach ($found in $link.Matches([System.IO.File]::ReadAllText((Join-Path $Out $name)))) {
        $path = $found.Groups['path'].Value
        if ($path -ne '../LICENSE.txt' -and $path -ne '../NOTICE.txt' -and -not (Test-Path -LiteralPath (Join-Path $Out $path))) { "$name -> $path" }
    }
}
if ($dead) { throw "links that lead nowhere in the installed documents: $($dead -join ', ')" }
