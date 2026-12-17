#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

echo "==================================================================="
echo "            Build KILL F#CK DPI (Linux C++17)"
echo "==================================================================="

CXX_BIN=""
if command -v g++ >/dev/null 2>&1; then
    CXX_BIN="g++"
elif command -v clang++ >/dev/null 2>&1; then
    CXX_BIN="clang++"
else
    echo "[ERROR] Neither g++ nor clang++ found. Install build-essential / gcc-c++."
    exit 1
fi

echo "[*] Compiling with $CXX_BIN -> ./dpi_bypass..."
"$CXX_BIN" -std=c++17 -O2 -Wall -Wextra -pthread -Iinclude \
    src/main.cpp \
    src/ProtocolParser.cpp \
    src/DesyncEngine.cpp \
    src/ConfigManager.cpp \
    src/HostlistManager.cpp \
    src/ServiceController.cpp \
    src/LinuxPacketDriver.cpp \
    -o dpi_bypass

chmod +x dpi_bypass
echo ""
echo "==================================================================="
echo "[OK] Build successful: ./dpi_bypass created!"
echo "Run: sudo ./start.sh  (or sudo ./dpi_bypass --console)"
echo "==================================================================="
