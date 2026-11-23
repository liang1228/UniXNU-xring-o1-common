# XRING O1 SoC Agent Guide

This repository owns shared Xiaomi XRING O1 (`xring-o1`) hardware descriptions, shared kernel configuration fragments, XNU SoC patches, and future shared SoC kits.

## Read First

- [Porting guide](https://unixnu.com/zh/porting/)
- [SoC support guide](https://unixnu.com/zh/porting/soc-support)
- [Device tree guide](https://unixnu.com/zh/porting/device-tree)
- [Component catalog](https://unixnu.com/zh/reference/components) and `UniXNU/components.toml`
- `soc.toml`, `configs/xring-o1.config`, `dts/xring-o1.dtsi`

## Rules

- Keep board-specific memory ranges, enabled peripherals, reserved memory, firmware paths, and panel/touch/power configuration in device repositories (`UniXNU-violin`), not here.
- Keep `dts/xring-o1.dtsi` unimplemented peripherals `status = "disabled"` until an audited Darwin driver and board wiring are ready.
- Never include Qualcomm SM8550 components (`ArmSmmu4K`, `Adreno*`, `Qcom*`) for XRING O1; XRING O1 uses ARM `smmu-v3` and Mali Immortalis-G925 (`avalon_r49p1`).
- Record exact upstream source commits whenever copying register bases, interrupts, or reset/clock sequences from `Xiaomi_Kernel_OpenSource`.
