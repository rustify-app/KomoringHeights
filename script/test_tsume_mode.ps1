param(
  [string]$Engine = (Join-Path $PSScriptRoot "..\source\KomoringHeights-by-gcc.exe"),
  # 逆算創作（tsume_compose）で 7 手の作品を実際に作る試験も行う（数分かかる）
  [switch]$Compose
)

$ErrorActionPreference = "Stop"
$enginePath = (Resolve-Path -LiteralPath $Engine).Path
$tempJson = Join-Path ([System.IO.Path]::GetTempPath()) ("komoring-tsume-" + [guid]::NewGuid() + ".jsonl")
$tempCompose = Join-Path ([System.IO.Path]::GetTempPath()) ("komoring-compose-" + [guid]::NewGuid() + ".sfen")
try {
  $commands = @"
usi
setoption name USI_Hash value 256
isready
position sfen 4k4/9/4G4/9/9/9/9/9/9 b R 1
user tsume_save 3 100000 $tempJson
user tsume_load $tempJson 3 100000
position sfen 4k4/9/4G4/9/9/9/9/9/9 b 18p4l4n4s3g2brR 1
user tsume_verify 3 100000
position sfen 5k3/9/5G3/9/9/9/9/9/9 b R 1
user tsume_verify 3 100000
position sfen Bk7/2G6/9/9/9/9/9/9/9 b - 1
user tsume_verify 1 100000
# Regression fixture derived from mtmt's published work wxwd7o8rzl:
# https://tsumeshogi.com/problems/wxwd7o8rzl
# A futile interposition is excluded from the legal defence set; observing such
# a pseudo-reply must not make an otherwise complete work imperfect.
position sfen 8B/5+RgSk/9/9/7L+p/9/9/9/9 b Nrb3g3s3n3l17p 1
user tsume_verify 9 20000000
# A mathematically perfect but mechanical chasing mate must not pass the
# publication-quality aesthetic gate.
position sfen 9/6k2/9/5B3/9/9/9/9/9 b GS2rb3g3s4n4l18p 1
user tsume_verify 9 5000000
user tsume_generate 5 1 rejected.sfen
user tsume_compose 8 1 rejected.sfen
user tsume_compose 9 1 rejected.sfen no-such-theme
user tsume_avoid no-such-file.sfen
user tsume_avoid clear
position sfen 7K1/9/9/9/9/9/9/9/7k1 w - 1
user tsume_verify 3 1000
position startpos
user tsume_solve
quit
"@ | & $enginePath
  $text = $commands -join "`n"

  if ($text -notmatch "usiok" -or $text -notmatch "readyok") { throw "USI handshake failed" }
  if ($text -notmatch "\[tsume_generate\]") { throw "short-generation guard failed" }
  if (($commands | Select-String -Pattern "\[tsume_compose\] .*\(invalid (ply|theme)\)" -AllMatches).Matches.Count -ne 2) {
    throw "tsume_compose argument validation failed"
  }
  if ($text -notmatch "\[tsume_avoid\] 1 files" -or $text -notmatch "\[tsume_avoid\] 0 files") {
    throw "tsume_avoid registration failed"
  }
  if (($commands | Select-String -Pattern "\[tsume\] position error" -AllMatches).Matches.Count -ne 2) {
    throw "invalid-position validation failed"
  }
  if (($commands | Select-String -Pattern "checkmate R\*5b 5a4a 5b4b\+" -AllMatches).Matches.Count -ne 3) {
    throw "save/load mate reproduction failed"
  }
  if ($text -notmatch "checkmate nomate") { throw "legacy solve regression failed" }

  $records = $commands | Where-Object { $_ -match "tsume_json " } | ForEach-Object {
    ($_ -replace '^.*tsume_json ', '') | ConvertFrom-Json
  }
  if ($records.Count -ne 6) { throw "expected six JSON records" }
  if ($records[0].id -ne $records[1].id -or
      $records[0].canonicalId -ne $records[1].canonicalId -or
      $records[0].matePly -ne $records[1].matePly) { throw "JSON round-trip mismatch" }
  if ($records[0].canonicalId -ne $records[2].canonicalId) { throw "hand-order canonicalization mismatch" }
  if ($records[0].canonicalId -ne $records[3].canonicalId) { throw "mirror canonicalization mismatch" }
  if (-not $records[4].complete -or -not $records[4].unique -or -not $records[4].perfect -or
      -not $records[4].futileInterposition -or $records[4].matePly -ne 9) {
    throw "futile-interposition perfection regression"
  }
  if (-not $records[5].complete -or -not $records[5].perfect -or $records[5].aestheticPass -or
      $records[5].chaseRatio -lt 0.75 -or $records[5].aestheticReasons -notcontains "mechanical chasing mate") {
    throw "aesthetic chasing-mate gate regression"
  }
  if ($null -eq $records[0].scores.totalScore -or $null -eq $records[0].attacks -or
      $null -eq $records[0].reasons) { throw "required JSON fields missing" }
  if ($records[0].defenderHand -ne "r2b3g4s4n4l18p") { throw "39-piece reserve reconstruction failed" }
  if ($records[0].verifier -ne "exhaustive" -or $null -eq $records[0].aestheticMetrics.interpositions -or
      $null -eq $records[0].aestheticMetrics.limitedDrops) { throw "verifier / technique fields missing" }
  # 合駒の解析: 無駄合の局面（作意に合駒は現れない）
  if ($records[4].aestheticMetrics.interpositions -ne 0) { throw "futile interposition counted as interposition" }

  if ($Compose) {
    $composeOut = @"
usi
setoption name USI_Hash value 256
isready
user tsume_compose 7 1 $tempCompose any 600 12345
quit
"@ | & $enginePath
    $works = @(Get-Content -LiteralPath ($tempCompose + ".jsonl") -ErrorAction SilentlyContinue |
      ForEach-Object { $_ | ConvertFrom-Json })
    if ($works.Count -ne 1) { throw "tsume_compose produced no 7-ply work" }
    $w = $works[0]
    if ($w.verifier -ne "dfpn" -or $w.matePly -ne 7 -or -not $w.perfect -or -not $w.aestheticPass) {
      throw "tsume_compose work is not a verified 7-ply composition"
    }
    # 作品を tsume_answer で解き直し、作意どおりの完全作であることを確かめる
    $check = @"
usi
setoption name USI_Hash value 256
isready
position sfen $($w.sfen)
user tsume_answer 1000 10000 $($w.usi)
quit
"@ | & $enginePath
    $answer = ($check | Where-Object { $_ -match "tsume_answer \{" } | Select-Object -First 1) -replace '^.*tsume_answer ', '' |
      ConvertFrom-Json
    if (-not $answer.perfect -or -not $answer.sameAsIntended) { throw "composed work failed re-verification" }
    Write-Output "tsume_compose: $($w.sfen) $($w.usi)"
  }
  Write-Output "tsume mode regression: PASS"
}
finally {
  if (Test-Path -LiteralPath $tempJson) { Remove-Item -LiteralPath $tempJson }
  foreach ($f in @($tempCompose, ($tempCompose + ".jsonl"))) {
    if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f }
  }
}
