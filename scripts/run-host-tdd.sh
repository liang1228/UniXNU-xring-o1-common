#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${TMPDIR:-/tmp}/xring-o1-host-tdd"
mkdir -p "${OUT}"
CFLAGS=(-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined)
FS_FLAGS=(-std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -nostdlib)

run_c() {
  local name="$1"; shift
  echo "  [TDD] ${name}"
  gcc "${CFLAGS[@]}" "$@" -o "${OUT}/${name}"
  "${OUT}/${name}"
}

run_cxx() {
  local name="$1"; shift
  echo "  [TDD-CXX] ${name}"
  g++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -x c++ "$@" -o "${OUT}/${name}"
  "${OUT}/${name}"
}

run_fs_a64() {
  local name="$1"; shift
  echo "  [FS-A64] ${name}"
  aarch64-linux-gnu-gcc "${FS_FLAGS[@]}" -mgeneral-regs-only -mno-outline-atomics -fstack-usage "$@" -c -o "${OUT}/${name}.o"
  test -z "$(aarch64-linux-gnu-nm -u "${OUT}/${name}.o")"
}

echo "=== 1. Existing Stage-8/9 SoC Driver TDDs ==="
run_c test_shng_root -I"${ROOT}/drivers/XringUfs" "${ROOT}/drivers/XringUfs/test_shng_root_core.c"
run_cxx test_shng_data -I"${ROOT}/drivers/XringUfs" "${ROOT}/drivers/XringUfs/test_shng_data_core.c"
run_c test_spi9 -I"${ROOT}/drivers/XringSpi" "${ROOT}/drivers/XringSpi/test_xring_spi9_core.c"
run_c test_pmic -I"${ROOT}/drivers/XringPmic" "${ROOT}/drivers/XringPmic/test_xring_pmic_core.c"
run_c test_nanosic -I"${ROOT}/drivers/XringPogo" "${ROOT}/drivers/XringPogo/test_nanosic_core.c"
run_c test_dwc3 -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/test_xring_dwc3_core.c"
run_c test_mali_csf -I"${ROOT}/drivers/XringMaliCsf" "${ROOT}/drivers/XringMaliCsf/XringMaliCsfCore.c" "${ROOT}/drivers/XringMaliCsf/XringMaliCsfKmdCore.c" "${ROOT}/drivers/XringMaliCsf/tests/test_xring_mali_csf_core.c"

echo "=== 2. Wave 2 Audio v1.6 ==="
run_c test_audio_v16 -I"${ROOT}/drivers/XringAudio" -I"${ROOT}/drivers/XringAudio/include" "${ROOT}/drivers/XringAudio/tests/test_audio_hw_v16.c" -lm
run_fs_a64 audio_v16_fs -DKERNEL=1 -I"${ROOT}/drivers/XringAudio" -I"${ROOT}/drivers/XringAudio/include" "${ROOT}/drivers/XringAudio/tests/test_freestanding_v16.c"

echo "=== 3. Wave 2/3 Bluetooth v2.7a (MT6639 UART + Skywalk + connv3) ==="
run_c test_bt -I"${ROOT}/drivers/XringBt" "${ROOT}/drivers/XringBt/tests/test_xring_bt_core.c"

echo "=== 4. Wave 2/3 Sensors v2.4 + Backlight Fix ==="
run_c test_sensors -I"${ROOT}/drivers/XringSensors" "${ROOT}/drivers/XringSensors/tests/test_xring_sensors.c"
run_c test_backlight_fix -I"${ROOT}/drivers/XringSensors" "${ROOT}/drivers/XringSensors/tests/test_backlight_fix.c"

echo "=== 5. Wave 2 USB Host ==="
run_c test_usbhost -I"${ROOT}/drivers/XringUsbHost" "${ROOT}/drivers/XringUsbHost/tests/test_xring_usbhost_core.c"
run_fs_a64 usbhost_fs -I"${ROOT}/drivers/XringUsbHost" "${ROOT}/drivers/XringUsbHost/tests/check_usbhost_freestanding.c"

echo "=== 6. Wave 2/3 VCodec v2.6 + D5500 + Media SMMUv3 ==="
run_c test_vcodec -I"${ROOT}/drivers/XringVcodec" "${ROOT}/drivers/XringVcodec/tests/test_xring_vcodec.c"
run_fs_a64 vcodec_fs -I"${ROOT}/drivers/XringVcodec" "${ROOT}/drivers/XringVcodec/tests/check_vcodec_freestanding.c"

echo "=== 7. Wave 2 Power (LowBat + FastCharge v2.2) ==="
run_c test_lowbat -I"${ROOT}/drivers/XringPower" "${ROOT}/drivers/XringPower/tests/test_xring_lowbat_core.c"
run_fs_a64 lowbat_fs -I"${ROOT}/drivers/XringPower" "${ROOT}/drivers/XringPower/tests/check_lowbat_freestanding.c"
run_c test_fc22 -I"${ROOT}/drivers/XringPower" -I"${ROOT}/drivers/XringBattery" "${ROOT}/drivers/XringPower/tests/test_xring_fastcharge_v22.c"
run_fs_a64 fc22_fs -I"${ROOT}/drivers/XringPower" -I"${ROOT}/drivers/XringBattery" "${ROOT}/drivers/XringPower/tests/check_fc22_freestanding.c"

echo "=== 8. Wave 2/3 Perf 120Hz (v2.3 -> v2.7 PM v9.5 + Mali KMD v2.6b) ==="
run_c test_perf120_v23 -I"${ROOT}/drivers/XringPerf/include" -I"${ROOT}/drivers/XringPerf/tests" "${ROOT}/drivers/XringPerf/tests/test_perf120_v23.c"
run_c test_wave30_v24 -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30_v24.c"
run_c test_wave30b_v25 -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30b_v25.c"
run_c test_wave30d_v26a -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30d_v26a.c"
run_c test_wave30e_v26b -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30e_v26b.c"
run_c test_wave30h_v27 -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30h_v27.c"
run_fs_a64 perf120_v27_fs -I"${ROOT}/drivers/XringPerf/include" "${ROOT}/drivers/XringPerf/tests/test_wave30h_v27_freestanding.c"

echo "=== 9. Wave 2 DWC3 CDC / File / Screen / Dual-CDC hotd ==="
run_c test_dwc3_cdc -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/tests/test_xring_dwc3_cdc_core.c"
run_c test_usb_file -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/tests/test_xring_usb_file_core.c"
run_c test_usb_screen -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/tests/test_xring_usb_screen_core.c"
run_c test_usb_hotd -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/tests/test_xring_usb_hotd_core.c"
run_fs_a64 usb_hotd_fs -I"${ROOT}/drivers/XringDwc3" "${ROOT}/drivers/XringDwc3/tests/check_usb_hotd_freestanding.c"

echo "=== 10. Wave 2 Wi-Fi (PCIe + MT6639) ==="
run_c test_pcie -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_xring_pcie_core.c"
run_c test_mt6639_core -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_xring_mt6639_core.c"
run_c test_mt6639_crypto -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_xring_mt6639_crypto.c"
run_c test_mt6639_sta -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_xring_mt6639_sta.c"
run_c test_wifi_chan -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_wifi_channel_info.c"
run_c test_wifi_filt -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_wifi_filter_monitor_events.c"
run_c test_wifi_rssi -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_wifi_rssi_bounds.c"
run_c test_wifi_scan -I"${ROOT}/drivers/XringWifi" "${ROOT}/drivers/XringWifi/tests/test_wifi_scan_policy.c"

echo "=== 11. Wave 3.0 XNU Kernel Patch Cores ==="
run_c test_sh_inner -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_sh_inner_core.c"
run_fs_a64 sh_inner_fs -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_sh_inner_freestanding.c"
run_c test_xnu_perf -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_xnu_perf_core.c"
run_fs_a64 xnu_perf_fs -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_xnu_perf_freestanding.c"
run_c test_sched_x925 -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_sched_x925_core.c"
run_fs_a64 sched_x925_fs -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/check_x925_freestanding.c"
run_c test_cryptex_vfs -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_cryptex_vfs.c"
run_c test_cryptex_sr -I"${ROOT}/patches/xnu/include" "${ROOT}/patches/xnu/tests/test_cryptex_sr.c"

echo "[UniXNU-xring-o1-common] ALL HOST TDD + AARCH64 FREESTANDING CHECKS PASS"
