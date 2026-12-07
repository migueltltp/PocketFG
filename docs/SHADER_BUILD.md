# PocketFG Shader Build Documentation

## GPU post-processing shader

Source:
app/src/main/cpp/gpu_postprocess.comp

Compiled artifact:
app/src/main/cpp/gpu_postprocess.spv

Embedded runtime artifact:
app/src/main/cpp/gpu_postprocess_spv.hpp

Verified compiler:
shaderc v2026.4

Vulkan target: 1.1
Optimization: -O

From the repository root:

    glslc --target-env=vulkan1.1 -O \
      -Iapp/src/main/cpp \
      app/src/main/cpp/gpu_postprocess.comp \
      -o /tmp/pocketfg-postprocess.spv

Verified binary size: 53448 bytes.

SHA256:
6c70d597c9a7988cbcc0dbc7cfbddfc6cc3334823952c79d0c8a9065c0e693e5

The compiled output was verified to match the
embedded runtime shader byte for byte.

## Additional shaders

gpu_cas_fp16.comp:
The checked-in SPIR-V matches its embedded array.

pocketfg_compare.comp:
The checked-in SPIR-V matches its embedded array.

Full source-to-binary reproduction of these two
shaders remains to be verified.

## Proprietary shader resources

Lossless Scaling frame generation resources are
handled separately through the user-supplied DLL
and on-device shader extraction process.

The shader verification above does not establish
permission to use or redistribute proprietary
Lossless Scaling resources.
