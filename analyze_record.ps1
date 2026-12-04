# analyze_record.ps1 - 分析 --record 生成的逐帧 CSV，定位「甩鼠标就卡」
#
# 用法：  .\analyze_record.ps1 .\fps.csv
#
# 判定思路（不猜，全部从数据算）：
#   1. 先按 loopMs 找长帧，看它们集中在什么状态
#   2. 把每帧按 mouseEvents 分档（0 / 1-3 / 4-10 / 11-30 / 31+）
#      对比各档的 loopMs p50/p95/max。若 p95 随事件数单调上升，
#      就坐实「鼠标事件越多越卡」，再看是 poll 段还是别的段吃掉的。
#   3. 分位数用排序后取下标，不用均值（长帧会被均值抹平）

param([Parameter(Mandatory=$true)][string]$Path)

if (-not (Test-Path $Path)) { Write-Host "找不到文件: $Path" -ForegroundColor Red; exit 1 }

$rows = @(Import-Csv $Path)
if ($rows.Count -eq 0) { Write-Host "CSV 里没有数据行" -ForegroundColor Red; exit 1 }

$n = $rows.Count

function Pct($arr, $q) {
    if ($arr.Count -eq 0) { return 0 }
    $s = @($arr | Sort-Object)
    $i = [int][math]::Floor($q * ($s.Count - 1))
    return $s[$i]
}

function MaxOf($arr) {
    if ($arr.Count -eq 0) { return 0 }
    return ($arr | Measure-Object -Maximum).Maximum
}

$loop = @($rows | ForEach-Object { [double]$_.loopMs })
$ev   = @($rows | ForEach-Object { [int]$_.mouseEvents })
$px   = @($rows | ForEach-Object { [double]$_.mousePixels })

Write-Host ""
Write-Host "=== 总览 ===" -ForegroundColor Cyan
Write-Host ("  帧数                     : {0}" -f $n)
Write-Host ("  loopMs p50/p95/p99/max   : {0:N2} / {1:N2} / {2:N2} / {3:N2}" -f (Pct $loop 0.50), (Pct $loop 0.95), (Pct $loop 0.99), (MaxOf $loop))
$withEv = @($ev | Where-Object { $_ -gt 0 }).Count
Write-Host ("  有鼠标事件的帧           : {0} ({1:N1}%)" -f $withEv, (100.0 * $withEv / $n))
Write-Host ("  每帧事件数 p50/p95/max   : {0} / {1} / {2}" -f (Pct $ev 0.50), (Pct $ev 0.95), (MaxOf $ev))
Write-Host ("  每帧像素   p50/p95/max   : {0:N1} / {1:N1} / {2:N1}" -f (Pct $px 0.50), (Pct $px 0.95), (MaxOf $px))

Write-Host ""
Write-Host "=== 按每帧鼠标事件数分档（关键表）===" -ForegroundColor Cyan
Write-Host "  档位             帧数    loop p50   p95     max    poll p95  phys p95"
Write-Host "  --------------   ----    --------  ------  ------  --------  --------"

$bands = @(
    @{ lo = 0;  hi = 0;       label = "0 (没动鼠标)" },
    @{ lo = 1;  hi = 3;       label = "1-3" },
    @{ lo = 4;  hi = 10;      label = "4-10" },
    @{ lo = 11; hi = 30;      label = "11-30" },
    @{ lo = 31; hi = 9999999; label = "31+" }
)

$summ = @()
foreach ($b in $bands) {
    $sel = @($rows | Where-Object { $e = [int]$_.mouseEvents; $e -ge $b.lo -and $e -le $b.hi })
    if ($sel.Count -eq 0) {
        Write-Host ("  {0,-14}   {1,6}    (无样本)" -f $b.label, 0)
        continue
    }
    $l  = @($sel | ForEach-Object { [double]$_.loopMs })
    $pl = @($sel | ForEach-Object { [double]$_.pollMs })
    $ph = @($sel | ForEach-Object { [double]$_.physMs })
    $mx = MaxOf $l
    Write-Host ("  {0,-14}   {1,6}  {2,8:N2}  {3,6:N2}  {4,6:N2}  {5,8:N2}  {6,8:N2}" -f $b.label, $sel.Count, (Pct $l 0.50), (Pct $l 0.95), $mx, (Pct $pl 0.95), (Pct $ph 0.95))
    $summ += [pscustomobject]@{ label = $b.label; count = $sel.Count; p50 = (Pct $l 0.50); p95 = (Pct $l 0.95); max = $mx }
}

$withData = @($summ | Where-Object { $_.count -ge 20 })
if ($withData.Count -ge 2) {
    $first = $withData[0]
    $last  = $withData[-1]
    Write-Host ""
    Write-Host "=== 判定 ===" -ForegroundColor Cyan
    $ratio = 0
    if ($first.p95 -gt 0) { $ratio = $last.p95 / $first.p95 }
    Write-Host ("  最低档 p95 = {0:N2}ms，最高档 p95 = {1:N2}ms，倍数 = {2:N2}x" -f $first.p95, $last.p95, $ratio)
    if ($ratio -ge 1.5) {
        Write-Host "  => 帧耗时随鼠标事件数显著上升，与「甩鼠标就卡」吻合" -ForegroundColor Yellow
    } elseif ($ratio -ge 1.15) {
        Write-Host "  => 有上升趋势但不显著，需看长帧明细" -ForegroundColor Yellow
    } else {
        Write-Host "  => 帧耗时与鼠标事件数基本无关" -ForegroundColor Green
    }
}

Write-Host ""
Write-Host "=== 最慢的 20 帧 ===" -ForegroundColor Cyan
Write-Host "  frame   loopMs  pollMs  physMs  chunkMs  events  pixels  maxDx    yaw"
$worst = @($rows | Sort-Object { [double]$_.loopMs } -Descending | Select-Object -First 20)
foreach ($r in $worst) {
    Write-Host ("  {0,6}  {1,6:N2}  {2,6:N2}  {3,6:N2}  {4,7:N2}  {5,6}  {6,6:N1}  {7,5:N1}  {8,7:N2}" -f `
        $r.frame, [double]$r.loopMs, [double]$r.pollMs, [double]$r.physMs, [double]$r.chunkMs, `
        $r.mouseEvents, [double]$r.mousePixels, [double]$r.mouseMaxDx, [double]$r.yaw)
}

$long = @($rows | Where-Object { [double]$_.loopMs -gt 8.0 })
Write-Host ""
Write-Host "=== 长帧（loopMs > 8ms）归因 ===" -ForegroundColor Cyan
Write-Host ("  共 {0} 帧 ({1:N2}%)" -f $long.Count, (100.0 * $long.Count / $n))
if ($long.Count -gt 0) {
    $pollSum  = ($long | ForEach-Object { [double]$_.pollMs }  | Measure-Object -Sum).Sum
    $physSum  = ($long | ForEach-Object { [double]$_.physMs }  | Measure-Object -Sum).Sum
    $chunkSum = ($long | ForEach-Object { [double]$_.chunkMs } | Measure-Object -Sum).Sum
    $loopSum  = ($long | ForEach-Object { [double]$_.loopMs }  | Measure-Object -Sum).Sum
    Write-Host ("  poll 段              : {0:N1}%" -f (100.0 * $pollSum / $loopSum))
    Write-Host ("  phys 段              : {0:N1}%" -f (100.0 * $physSum / $loopSum))
    Write-Host ("  chunk 段             : {0:N1}%" -f (100.0 * $chunkSum / $loopSum))
    Write-Host ("  其余(HUD/命令/其他)  : {0:N1}%" -f (100.0 * ($loopSum - $pollSum - $physSum - $chunkSum) / $loopSum))
    $longEv = @($long | Where-Object { [int]$_.mouseEvents -gt 0 }).Count
    Write-Host ("  长帧中带鼠标事件的   : {0} / {1}" -f $longEv, $long.Count)
}
Write-Host ""
