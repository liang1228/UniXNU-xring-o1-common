# UniXNU XRING O1 Common (`xring-o1`)

Shared UniXNU Format 2 SoC repository for Xiaomi XRING O1 (`O1` / `Franklin1`).

## Hardware & Provenance

- **SoC**: Xiaomi XRING O1 (`2x Cortex-A520 + 6x Cortex-A725 + 2x Cortex-X925`, 10-core `arm64e`, GIC-700 at `0xEBC00000`/`0xEBC80000`, `38.4 MHz` generic timer scaled to `24.0 MHz`, ARM `SMMUv3`, UFS 4.1 `dwc_ufs@0xE1A40000`, ARM Immortalis-G925 MC16 `PAN_ARCH=13` CSF GPU).
- **Vendor Reference Baseline**: [`MiCode/Xiaomi_Kernel_OpenSource`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource) (`violin-v-oss`, commit `99a9aff00a2856f065954672660bd0fe0ad0a064`).
- **UniXNU Components Selected**: `ArmCpu`, `ArmDTPlatform` (do not include Qualcomm `Adreno*` or `ArmSmmu4K` components).

## Driver & Patch Inventory

| Directory / File | Scope |
| --- | --- |
| `drivers/ArmCpu/` | XRING O1 GIC-700 10-core SMP + PSCI 1.1 SMC bring-up |
| `drivers/XringUfs/` | UFS 4.1 (`XringUfsRoot` RO `SHNGROOT v2` + range-fenced `SHNGDATA` store) |
| `drivers/XringMaliCsf/` | Immortalis-G925 MC16 Mali CSF v13 KMD + `AGXAccelerator` ABI |
| `drivers/XringAudio/` | XRING O1 audio engine v1.6 + CS35L42 4-woofer HPF/WD protection |
| `drivers/XringWifi/` | PCIe + MediaTek MT6639 Wi-Fi 7 core / STA / crypto / NVRAM |
| `drivers/XringBt/` | MT6639 UART Bluetooth + `connv3` arbiter core |
| `drivers/XringSensors/` | SensorHub IMU/ALS/Stylus + KTZ8866A backlight-fix core |
| `drivers/XringDwc3/` | DWC3 USB2-HS Device, CDC diagnostics, file/screen mirror & Dual-CDC `hotd` bridge |
| `drivers/XringUsbHost/` | DWC3 USB Host controller core & runtime driver |
| `drivers/XringVcodec/` | VC9000E/VC9000D hardware video codec + Media SMMUv3 core |
| `drivers/XringPower/` | Low-battery guard + SC6601A / PD / MiPPS FastCharge v2.2 |
| `drivers/XringPerf/` | 120 Hz DVFS v9.2, DPU TBU v2.1, frame-deadline & USB TX pacing |
| `drivers/XringGpio/`, `XringI2c/`, `XringSpi/`, `XringPmic/`, `XringBattery/`, `XringPogo/` | Base SoC bus, FF-A `xsp1` SPI9, SPMI PMIC, fuel-gauge & Hall/Pogo drivers |
| `patches/xnu/` | `01` SMP MPIDR mask, `02` `MAX_CPUS=10`, `03` 38.4 MHz RT quantum fix, `04` division-free `38.4 -> 24.0 MHz` timebase scaling |

## Host TDD Verification

Run the full freestanding + GCC ASan/UBSan test suite on Linux:

```sh
bash scripts/run-host-tdd.sh
```

To also run the optional MT6639 OEM firmware download subtest, export `VIOLIN_MT6639_FW_DIR` pointing to locally extracted vendor firmware binaries (never committed to Git).

## Format 2 Integration

```sh
./unixnu defconfig violin_defconfig -D ../UniXNU-violin --local-module soc:xring-o1=../UniXNU-xring-o1-common
./unixnu status --json -D ../UniXNU-violin --local-module soc:xring-o1=../UniXNU-xring-o1-common
```

## Verified Devices

- Xiaomi Pad 7S Pro (`violin` / O81A): see [`liang1228/UniXNU-violin`](https://github.com/liang1228/UniXNU-violin).

## License

`BSD-2-Clause-Patent` — see [LICENSE](LICENSE).
