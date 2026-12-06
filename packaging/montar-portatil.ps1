# Monta dist\TermChat e dist\TermChat-portatil.zip a partir do build e de tools\tor.
# Uso (na raiz do projeto):  powershell -File packaging\montar-portatil.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out  = Join-Path $root 'dist\TermChat'
if (Test-Path (Join-Path $root 'dist')) { Remove-Item -Recurse -Force (Join-Path $root 'dist') }
New-Item -ItemType Directory -Force (Join-Path $out 'tor\licencas') | Out-Null
Copy-Item (Join-Path $root 'build\termchat.exe') $out
Copy-Item -Recurse (Join-Path $root 'ui\terminal\themes') (Join-Path $out 'themes')
Copy-Item (Join-Path $root 'tools\tor\tor\tor.exe') (Join-Path $out 'tor')
foreach ($l in 'tor','openssl','libevent','zlib') { Copy-Item (Join-Path $root "tools\tor\docs\$l.txt") (Join-Path $out 'tor\licencas') }
Copy-Item (Join-Path $root 'packaging\LEIAME.txt') $out
Copy-Item (Join-Path $root 'docs\SPEC.md') $out
Push-Location (Join-Path $root 'dist')
& "$env:SystemRoot\System32\tar.exe" -a -cf TermChat-portatil.zip TermChat
Pop-Location
Write-Host "Pronto: dist\TermChat-portatil.zip"
