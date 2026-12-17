#!/usr/bin/env bash
set -u

echo "==================================================================="
echo "         KILL F#CK DPI - Проверка доступности (Linux)"
echo "==================================================================="

if ! pgrep -x dpi_bypass >/dev/null 2>&1; then
    echo "[!] Процесс dpi_bypass не запущен. Запустите: sudo ./dpi_bypass --console"
    exit 1
fi

echo "[+] Процесс dpi_bypass активен."

if ! command -v curl >/dev/null 2>&1; then
    echo "[!] curl не установлен, установите curl для проверки HTTP/HTTPS."
    exit 1
fi

targets=(
    "YouTube Web|https://www.youtube.com"
    "Google Video CDN|https://redirector.googlevideo.com"
    "Discord API|https://discord.com/api/v9"
    "Discord Gateway|https://gateway.discord.gg"
    "Rutracker|https://rutracker.org"
)

fail=0
for item in "${targets[@]}"; do
    name="${item%%|*}"
    url="${item##*|}"
    printf "[*] Проверка %s... " "$name"
    code=$(curl -s -o /dev/null -w "%{http_code}" --max-time 5 -I "$url" || true)
    if [[ "$code" != "000" && -n "$code" ]]; then
        echo "OK ($code)"
    else
        echo "ОШИБКА"
        fail=$((fail + 1))
    fi
done

echo "==================================================================="
if [[ "$fail" -gt 0 ]]; then
    echo " [ИТОГ] Обнаружены ошибки: $fail"
    exit 1
else
    echo " [ИТОГ] Все проверки успешно пройдены!"
    exit 0
fi
