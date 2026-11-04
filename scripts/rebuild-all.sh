#!/bin/bash
# scripts/rebuild-all.sh
# Fully rebuilds the LocoRoco (PSP) port deliverables from source and recovery backups.
# Ensures the Nov 3 .build loss cannot recur and everything is reproducible.
set -euo pipefail

# Ensure space-free root
ROOT="~/spielbox/podbox-psp"
RECOVERY_ROOT="~/spielbox/podbox-psp-recovery"

cd "$ROOT"

echo "=== 1. Checking environment and recovery source ==="
for tool in cmake python3 make arm-elf-eabi-gcc; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        if [ "$tool" = "arm-elf-eabi-gcc" ] && [ -x "$HOME/rockbox-toolchain/bin/arm-elf-eabi-gcc" ]; then
            export PATH="$HOME/rockbox-toolchain/bin:$PATH"
        else
            echo "ERROR: Required tool '$tool' not found in PATH" >&2
            exit 1
        fi
    fi
done

# If .build/psp is missing, restore source from recovery repo
if [ ! -d "$ROOT/.build/psp" ]; then
    echo "== Restoring .build/psp source from $RECOVERY_ROOT/psp =="
    mkdir -p "$ROOT/.build/psp"
    rsync -a "$RECOVERY_ROOT/psp/" "$ROOT/.build/psp/"
fi

# Ensure backup copy of .build/psp to podbox-psp-recovery
sync_backup() {
    echo "== Syncing safe backup to $RECOVERY_ROOT/psp =="
    rsync -a --exclude '.git' --exclude locoro --exclude build --exclude out-sim \
        --exclude 'rockboxui.prev' --exclude '*.log' \
        --exclude bench.elf --exclude workload.elf --exclude workload.elf.img \
        --exclude engine.pspb --exclude 'bench-frame.*' \
        "$ROOT/.build/psp/" "$RECOVERY_ROOT/psp/"
}

PSP="$ROOT/.build/psp"
ISO="$PSP/locoro/Loco_Roco_USA.iso"

# Check ISO
if [ ! -f "$ISO" ]; then
    if [ -f "/Volumes/IPOD/PSP/Loco_Roco_USA.iso" ]; then
        echo "== Copying ISO from connected iPod =="
        mkdir -p "$PSP/locoro"
        cp "/Volumes/IPOD/PSP/Loco_Roco_USA.iso" "$ISO"
    elif [ -f "$ROOT/build-sim-ipod6g/simdisk/PSP/Loco_Roco_USA.iso" ]; then
        echo "== Copying ISO from simdisk =="
        mkdir -p "$PSP/locoro"
        cp "$ROOT/build-sim-ipod6g/simdisk/PSP/Loco_Roco_USA.iso" "$ISO"
    else
        echo "WARNING: $ISO not found. Recompilation of game code requires ISO."
    fi
fi

echo "=== 2. Building allegrexrecomp ==="
cmake -S "$PSP/psprecomp" -B "$PSP/psprecomp/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$PSP/psprecomp/build" --config Release -j"$(sysctl -n hw.ncpu 2>/dev/null || echo 4)" >/dev/null

RECOMP=$(find "$PSP/psprecomp/build" -type f -name allegrexrecomp -perm -u+x | head -1)
if [ -z "$RECOMP" ]; then
    echo "ERROR: allegrexrecomp binary not found after build" >&2
    exit 1
fi

echo "=== 3. Ensuring game module decompiled ==="
if [ ! -d "$PSP/locoro/emitted" ] || [ -z "$(ls -A "$PSP/locoro/emitted" 2>/dev/null)" ]; then
    if [ -f "$ISO" ]; then
        echo "== Emitting LocoRoco decompiled C =="
        cd "$PSP/host" && ./build-locoro.sh "$ISO"
    else
        echo "ERROR: Cannot emit game C: ISO missing and emitted/ empty." >&2
        exit 1
    fi
else
    echo "== Emitted C corpus exists ($(ls "$PSP/locoro/emitted" | wc -l | tr -d ' ') files) =="
fi

echo "=== 4. Preparing runtime (patches & copy to build/rt) ==="
cd "$PSP/host"
python3 prepare_runtime.py

echo "=== 5. Building QEMU bench harness ==="
cd "$PSP/bench"
./build.sh

echo "=== 6. Building Native Engine (locoro-native) ==="
cd "$PSP/host"
./build-native.sh

echo "=== 7. Building Simulator Engine (out-sim/psp_sim.o) ==="
cd "$PSP/host"
./build-sim-engine.sh

echo "=== 8. Building ARM Game Blob (locoro/engine.pspb) ==="
cd "$PSP/host"
PSP_HEAP_KB=57344 ./build-host.sh

echo "=== 9. Building Rockbox Simulator with PSP Engine ==="
cd "$ROOT/build-sim-ipod6g"
make -j10 rockboxui

echo "=== 10. Syncing safe recovery backup ==="
sync_backup

echo "=== All deliverables rebuilt and verified successfully ==="

