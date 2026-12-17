#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    echo "[!] Требуются права root для работы с NFQUEUE и nftables/iptables."
    exec sudo "$0" "$@"
fi

while true; do
    clear || true
    echo "==================================================================="
    echo "            KILL F#CK DPI - Автономный C++ обход ТСПУ (Linux)"
    echo "==================================================================="
    echo "  YouTube 4K  *  Discord  *  CS2 / FACEIT / Xplay  *  NFQUEUE + Raw"
    echo "-------------------------------------------------------------------"
    echo "  [1] Запустить обход DPI в консоли (Ctrl+C для остановки)"
    echo "  [2] Установить и запустить службу systemd"
    echo "  [3] Остановить и удалить службу systemd"
    echo "  [4] Очистить правила nftables/iptables (восстановление сети)"
    echo "  [5] Проверить доступность (YouTube, Discord, Rutracker)"
    echo "  [0] Выход"
    echo "==================================================================="
    read -rp "Выберите действие [0-5]: " choice

    case "$choice" in
        1)
            if [[ ! -x ./dpi_bypass ]]; then
                echo "[!] Бинарник ./dpi_bypass не найден. Запустите ./build.sh"
                read -rp "Нажмите Enter..." _
                continue
            fi
            ./dpi_bypass --console
            read -rp "Нажмите Enter для возврата в меню..." _
            ;;
        2)
            if [[ ! -x ./dpi_bypass ]]; then
                echo "[!] Бинарник ./dpi_bypass не найден. Запустите ./build.sh"
                read -rp "Нажмите Enter..." _
                continue
            fi
            ./dpi_bypass --install
            read -rp "Нажмите Enter..." _
            ;;
        3)
            ./dpi_bypass --uninstall || true
            read -rp "Нажмите Enter..." _
            ;;
        4)
            if [[ -x ./dpi_bypass ]]; then
                ./dpi_bypass --cleanup
            else
                nft delete table inet kill_fuck_dpi 2>/dev/null || true
                iptables -t mangle -D OUTPUT -j KILL_FUCK_DPI 2>/dev/null || true
                iptables -t mangle -F KILL_FUCK_DPI 2>/dev/null || true
                iptables -t mangle -X KILL_FUCK_DPI 2>/dev/null || true
                ip6tables -t mangle -D OUTPUT -j KILL_FUCK_DPI 2>/dev/null || true
                ip6tables -t mangle -F KILL_FUCK_DPI 2>/dev/null || true
                ip6tables -t mangle -X KILL_FUCK_DPI 2>/dev/null || true
                echo "[OK] Правила netfilter очищены."
            fi
            read -rp "Нажмите Enter..." _
            ;;
        5)
            ./verify.sh || true
            read -rp "Нажмите Enter..." _
            ;;
        0)
            exit 0
            ;;
        *)
            echo "[!] Неверный выбор."
            sleep 1
            ;;
    esac
done
