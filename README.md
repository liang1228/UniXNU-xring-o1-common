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

- Static DTSI reconciled on 2026-11-24 against live `violin` hardware captures (`CNTFRQ_EL0 = 38400000` Hz across all 10 CPUs, MIDRs `0xd80` / `0xd87` / `0xd85`, `ID_AA64ISAR2_EL1` `APA3=5` `GPA3=1` QARMA3 PAuth/FPAC, EL0 `PACIA`/`AUTIA`/`PACGA` 10/10 non-trapping, and live `dwc_ufs@e1a40000` `mcq` `0x3000` range).
- Direct EL1 PAC key register (`AP*Key`) writes after exiting Android/Linux/XHEE under custom UEFI/XNU, as well as O1 XNU timer bridge & peripheral drivers, remain unverified on hardware.
- Verified devices: none yet (`violin` is in `planned` / host-validated bring-up).
