# UniXNU XRING O1 Common (`xring-o1`)

Shared UniXNU Format 2 SoC repository for Xiaomi XRING O1 (`O1` / `Franklin1`).

## Scope and Provenance

- **Target SoC**: Xiaomi XRING O1 (`2+2+4+2` 10-core CPU, GICv3 at `0xEBC00000` / `0xEBC80000`, `38.4 MHz` timer, `arm,smmu-v3`, `xring,ufs`, Immortalis-G925 Mali GPU `avalon_r49p1`).
- **Source Baseline**: [`MiCode/Xiaomi_Kernel_OpenSource`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource) branch `violin-v-oss`, commit `99a9aff00a2856f065954672660bd0fe0ad0a064` (Android V / Linux 6.6.30).
- **UniXNU Components Selected**: `ArmCpu`, `ArmDTPlatform`. Do not add Qualcomm/Adreno components (`Adreno740`, `AdrenoPM4`, `ArmSmmu4K`).

## Repository Layout

- `soc.toml`: Format 2 SoC layer metadata, component selection, config fragment, and patch series.
- `configs/xring-o1.config`: Shared XNU build flags.
- `dts/xring-o1.dtsi`: Shared XRING O1 CPU, timer, PSCI, GICv3, and disabled peripheral nodes.
- `patches/xnu/series`: XRING O1 XNU patch series (currently empty).
- `kits/`: Placeholder for shared XRING O1 kits and timer/platform headers.

## Validation Commands

Run from the sibling `UniXNU` checkout using a board repository such as `../UniXNU-violin`:

```sh
./unixnu defconfig violin_defconfig -D ../UniXNU-violin
./unixnu status --json -D ../UniXNU-violin
```

## Status & Limits

- Initial scaffolding verified statically against `violin-v-oss` (`99a9aff00a2856f065954672660bd0fe0ad0a064`).
- `cntfrq_el0 == 38400000`, EL2 (`XHEE`) PAC/PAuth register trapping across all 10 cores, and peripheral bring-up remain unverified on `violin` hardware.
- Verified devices: none yet (`violin` is in `planned` / host-scaffold bring-up).
