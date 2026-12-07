# PocketFG V3.2.2 Experimental

Independent open-source community build based
on LSFG-Android.

## Features

- Budget-aware frame pacing.
- AMD FidelityFX CAS sharpening.
- Native packed FP16 CAS processing.
- Selectable FP16, FP32 and Hybrid precision.
- GPU timestamp profiling.
- CPU and NPU selection highlighting corrections.
- Improved image quality controls.

## Licensing and documentation

- Original GPL v3 license preserved.
- 22 packaged license and privacy documents.
- Third-party attribution documentation.
- 74 resolved runtime dependency coordinates.
- On-demand in-app license display.
- Privacy and diagnostic sharing information.
- GPU shader reproducibility documentation.
- Upstream community distribution guidance.

## Technical verification

All three ARM64 native libraries were verified
byte for byte against the previous publication
build.

The GPU post-processing shader was reproduced
exactly using shaderc v2026.4, Vulkan 1.1 and -O.

The compliance APK compiled successfully and
initial device testing was encouraging.

## Compatibility

Experimental Android ARM64 build.

Device compatibility, performance, power usage
and stability may vary.

The Android manifest version name remains
0.1.0-experimental.

## Requirements

Users must provide Lossless.dll from their own
legitimately obtained copy of Lossless Scaling,
subject to applicable software license terms.

No proprietary DLL is intentionally bundled.

## Credits

FrankBarretta — original Android application.

lsfg-vk contributors — Vulkan implementation.

AMD — FidelityFX CAS.

Additional credits and license information are
available in THIRD_PARTY_NOTICES.md.

## Disclaimer

PocketFG is independent and unofficial.

This software is experimental and provided
without warranty, subject to applicable law.

Proprietary software usage authorization remains
a separate consideration from open-source
application licensing.
