param(
    [switch]$AutoStart,
    [int]$TimeoutSec = 5
)

$ErrorActionPreference = "Continue"

Write-Host "===================================================================" -ForegroundColor Cyan
Write-Host "         KILL F#CK DPI - Автоматический тест доступности           " -ForegroundColor Cyan
Write-Host "===================================================================" -ForegroundColor Cyan
Write-Host ""

# ---------------------------------------------------------
# 1. Проверка активности процесса dpi_bypass.exe
# ---------------------------------------------------------
Write-Host "[*] Шаг 1: Проверка наличия активного процесса dpi_bypass.exe..."
$proc = Get-Process -Name "dpi_bypass" -ErrorAction SilentlyContinue
if ($proc -is [array]) { $proc = $proc[0] }

$startedByScript = $false
if (-not $proc) {
    if ($AutoStart) {
        Write-Host "[!] Процесс dpi_bypass.exe не запущен. Попытка автозапуска (-AutoStart)..." -ForegroundColor Yellow
        $exePaths = @(
            (Join-Path $PSScriptRoot "dpi_bypass.exe"),
            (Join-Path $PSScriptRoot "bin\dpi_bypass.exe"),
            (Join-Path (Get-Location) "dpi_bypass.exe"),
            (Join-Path (Get-Location) "bin\dpi_bypass.exe")
        )
        $exeFound = $null
        foreach ($p in $exePaths) {
            if (Test-Path $p) {
                $exeFound = $p
                break
            }
        }

        if ($exeFound) {
            Write-Host "[+] Найден бинарник: $exeFound. Запуск в фоновом режиме..." -ForegroundColor Cyan
            $proc = Start-Process -FilePath $exeFound -ArgumentList "--console" -PassThru -WindowStyle Hidden
            Start-Sleep -Seconds 2
            $startedByScript = $true
        } else {
            Write-Host "[ОШИБКА ВЕРИФИКАЦИИ] Бинарник dpi_bypass.exe не найден для автозапуска!" -ForegroundColor Red
            exit 1
        }
    } else {
        Write-Host "-------------------------------------------------------------------" -ForegroundColor Red
        Write-Host "[ОШИБКА ВЕРИФИКАЦИИ] Процесс dpi_bypass.exe НЕ запущен!" -ForegroundColor Red
        Write-Host "Верификация не может быть выполнена: обход DPI не активен." -ForegroundColor Red
        Write-Host "Запустите dpi_bypass.exe перед запуском верификации, либо используйте флаг -AutoStart." -ForegroundColor Yellow
        Write-Host "-------------------------------------------------------------------" -ForegroundColor Red
        exit 1
    }
}

if (-not $proc -or $proc.HasExited) {
    Write-Host "[ОШИБКА ВЕРИФИКАЦИИ] Не удалось запустить или обнаружить процесс dpi_bypass.exe!" -ForegroundColor Red
    exit 1
}

Write-Host "[+] Процесс dpi_bypass.exe АКТИВЕН (PID: $($proc.Id), Рабочий набор: $([math]::Round($proc.WorkingSet64 / 1MB, 2)) MB)" -ForegroundColor Green

# ---------------------------------------------------------
# 2. Проверка драйвера перехвата пакетов WinDivert в ядре
# ---------------------------------------------------------
Write-Host "[*] Шаг 2: Проверка состояния драйвера WinDivert в ядре Windows..."
$drivers = Get-Service -Name 'WinDivert','WinDivert14' -ErrorAction SilentlyContinue
if ($drivers | Where-Object Status -eq 'Running') {
    Write-Host "[+] Служба WinDivert запущена." -ForegroundColor Green
} else {
    Write-Host "[!] Не удалось подтвердить состояние WinDivert. Проверьте статус в окне приложения." -ForegroundColor Yellow
}

# ---------------------------------------------------------
# 3. Функциональные тесты десинхронизации (TCP 80/443)
# ---------------------------------------------------------
Write-Host ""
Write-Host "[*] Шаг 3: Проверка ответа HTTPS..."

$targets = @(
    @{ Name = "YouTube Web"; Url = "https://www.youtube.com" },
    @{ Name = "Google Video CDN"; Url = "https://redirector.googlevideo.com" },
    @{ Name = "Discord API"; Url = "https://discord.com/api/v9" },
    @{ Name = "Discord Gateway"; Url = "https://gateway.discord.gg" },
    @{ Name = "Заблокированные сайты (Rutracker)"; Url = "https://rutracker.org" },
    @{ Name = "Xplay.gg Платформа"; Url = "https://xplay.gg" }
)

$failCount = 0
$httpErrors = 0

foreach ($t in $targets) {
    Write-Host -NoNewline "[*] Проверка $($t.Name)... "
    $elapsed = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        $res = Invoke-WebRequest -Uri $t.Url -Method Head -TimeoutSec $TimeoutSec -UseBasicParsing -ErrorAction Stop
        Write-Host "HTTP $($res.StatusCode) за $($elapsed.ElapsedMilliseconds) мс" -ForegroundColor Green
    } catch {
        if ($_.Exception.Response) {
            $code = [int]$_.Exception.Response.StatusCode
            Write-Host "HTTP $code за $($elapsed.ElapsedMilliseconds) мс — сервер ответил с ошибкой" -ForegroundColor Yellow
            $httpErrors++
        } else {
            Write-Host "ОШИБКА ($($_.Exception.Message))" -ForegroundColor Red
            $failCount++
        }
    }
}

# ---------------------------------------------------------
# 4. Контроль процесса после проверки
# ---------------------------------------------------------
Write-Host ""
Write-Host "[*] Шаг 4: Проверка процесса после запросов..."
$procFinal = Get-Process -Id $proc.Id -ErrorAction SilentlyContinue
if (-not $procFinal -or $procFinal.HasExited) {
    Write-Host "[ОШИБКА ВЕРИФИКАЦИИ] Процесс dpi_bypass.exe аварийно завершился во время тестирования!" -ForegroundColor Red
    $failCount++
} else {
    Write-Host "[+] Процесс dpi_bypass.exe стабилен (PID: $($procFinal.Id), Threads: $($procFinal.Threads.Count))" -ForegroundColor Green
}

# Завершаем фоновый процесс, если он был поднят скриптом
if ($startedByScript) {
    Write-Host "[*] Остановка фонового процесса dpi_bypass.exe, запущенного скриптом..." -ForegroundColor Cyan
    if (-not $proc.HasExited) { Stop-Process -InputObject $proc -ErrorAction Stop }
}

Write-Host ""
Write-Host "===================================================================" -ForegroundColor Cyan
if ($failCount -gt 0) {
    Write-Host " [ИТОГ ВЕРИФИКАЦИИ] ОБНАРУЖЕНЫ ОШИБКИ (Всего сбоев: $failCount)" -ForegroundColor Red
    Write-Host "===================================================================" -ForegroundColor Cyan
    exit 1
} else {
    Write-Host " Все узлы ответили по HTTPS. Ответов с ошибкой HTTP: $httpErrors." -ForegroundColor Cyan
    Write-Host " Доступность видео, голоса и игровых UDP-серверов не проверялась."
    Write-Host "===================================================================" -ForegroundColor Cyan
    exit 0
}
