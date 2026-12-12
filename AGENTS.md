# XRING O1 SoC Agent Guide

This repository owns shared Xiaomi XRING O1 (`xring-o1`) hardware descriptions, shared kernel configuration fragments, XNU SoC patches, and audited XRING O1 kernel driver cores.

## Read First

- [Porting guide](https://unixnu.com/zh/porting/)
- [SoC support guide](https://unixnu.com/zh/porting/soc-support)
- [Device tree guide](https://unixnu.com/zh/porting/device-tree)
- [Component catalog](https://unixnu.com/zh/reference/components) and `UniXNU/components.toml`
- `soc.toml`, `configs/xring-o1.config`, `dts/xring-o1.dtsi`, `patches/xnu/series`

## Rules

- Keep board-specific memory maps, enabled peripherals, firmware hashes (`proprietary-files.txt`), and userspace HALs/tools in device repositories (`UniXNU-violin`).
- Keep `dts/xring-o1.dtsi` unimplemented peripherals `status = "disabled"` until audited.
- Never include Qualcomm SM8550 components (`ArmSmmu4K`, `Adreno*`, `Qcom*`) for XRING O1.
- All kernel driver cores must stay freestanding C11 (`nm -u == empty`, 0 FP/SIMD, 0 `dc ivac`, AArch64 stack `< 2048 B`) and pass `bash scripts/run-host-tdd.sh` before commit.
- Never commit OEM firmware binaries, personal paths, device serial numbers, or credentials.
