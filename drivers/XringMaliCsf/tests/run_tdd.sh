#!/usr/bin/env bash
set -euo pipefail

SRC="/mnt/e/workspace/projects/unixnu-violin/source/UniXNU-xring-o1-common/drivers/XringMaliCsf"
OUT="/opt/unixnu-out/stage9-gpu/stage9b1-tdd"
mkdir -p "$OUT"

echo "=== Host TDD Build & Run (ASan + UBSan) ==="
PATH="/usr/bin:/bin" gcc -std=c11 -O2 -Wall -Wextra -Werror \
    -fsanitize=address,undefined \
    -I"$SRC" \
    "$SRC/XringMaliCsfCore.c" \
    "$SRC/XringMaliCsfKmdCore.c" \
    "$SRC/tests/test_xring_mali_csf_core.c" \
    -o "$OUT/test_core"

if [ -f "/opt/unixnu-out/stage9-gpu/firmware/mali_csffw.bin" ]; then
    "$OUT/test_core" "/opt/unixnu-out/stage9-gpu/firmware/mali_csffw.bin"
else
    "$OUT/test_core"
fi

echo "=== Freestanding AArch64 Object Compile Check ==="
aarch64-linux-gnu-gcc -std=c11 -ffreestanding -nostdlib \
    -fno-pic -fno-pie -fno-jump-tables -mgeneral-regs-only \
    -O2 -Wall -Wextra -Werror \
    -I"$SRC" -c "$SRC/XringMaliCsfCore.c" -o "$OUT/XringMaliCsfCore.o"
aarch64-linux-gnu-gcc -std=c11 -ffreestanding -nostdlib \
    -fno-pic -fno-pie -fno-jump-tables -mgeneral-regs-only \
    -O2 -Wall -Wextra -Werror \
    -I"$SRC" -c "$SRC/XringMaliCsfKmdCore.c" -o "$OUT/XringMaliCsfKmdCore.o"
echo "FREESTANDING_AARCH64_OBJ=OK"
