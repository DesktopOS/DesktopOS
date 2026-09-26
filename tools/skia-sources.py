#!/usr/bin/env python3
"""Read the literal source lists exported by the pinned Skia checkout."""

import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])
groups = {
    "core": [
        "skia_core_sources",
        "skia_encode_srcs",
        "skia_no_encode_jpeg_srcs",
        "skia_no_encode_png_srcs",
        "skia_no_encode_webp_srcs",
    ],
    "effects": ["skia_effects_sources", "skia_colorfilters_sources"],
    "effects_imagefilters": ["skia_effects_imagefilter_sources"],
    "utils": ["skia_utils_private"],
    "sksl": [
        "skia_sksl_core_sources",
        "skia_sksl_core_module_sources",
        "skia_sksl_graphite_modules_sources",
        "skia_sksl_pipeline_sources",
        "skia_sksl_codegen_sources",
    ],
    "gpu": ["skia_shared_gpu_sources", "skia_shared_vk_sources", "skia_vma_sources"],
    "graphite": ["skia_graphite_sources", "skia_graphite_vk_sources"],
    "ports": ["skia_ports_sources"],
    "pathops": ["skia_pathops_sources"],
    "codec": ["skia_codec_shared", "skia_codec_decode_bmp"],
}
paths = set()
for filename, names in groups.items():
    text = (root / "gn" / (filename + ".gni")).read_text()
    for name in names:
        match = re.search(r"^" + name + r"\s*=\s*\[([^\]]*)\]", text, re.M)
        if not match:
            raise SystemExit(f"Missing literal source list: {name}")
        entries = re.findall(r'"([^"\n]+)"', match[1])
        residue = re.sub(r'"[^"\n]+"|,|\s+', "", match[1])
        if residue:
            raise SystemExit(f"Non-literal source list: {name}")
        for entry in entries:
            path = entry.replace("$_src/", "src/").replace("$_include/", "include/")
            if "$" in path or not (root / path).is_file():
                raise SystemExit(f"Invalid source: {path}")
            if path.endswith(".cpp") and "/mac/" not in path and "/win/" not in path:
                paths.add(path)
paths.update(
    [
        "src/ports/SkDiscardableMemory_none.cpp",
        "src/ports/SkMemory_malloc.cpp",
        "src/ports/SkOSFile_posix.cpp",
        "src/ports/SkLog_stdio.cpp",
        "src/sfnt/SkOTTable_name.cpp",
        "src/sfnt/SkOTUtils.cpp",
        "src/codec/SkAndroidCodec.cpp",
        "src/codec/SkAndroidCodecAdapter.cpp",
        "src/codec/SkSampledCodec.cpp",
        "src/gpu/vk/vulkanmemoryallocator/VulkanMemoryAllocatorWrapper.cpp",
        "modules/skcms/skcms.cc",
        "modules/skcms/src/skcms_TransformBaseline.cc",
    ]
)
for path in sorted(paths):
    if not (root / path).is_file():
        raise SystemExit(f"Missing source: {path}")
    print(root / path)
