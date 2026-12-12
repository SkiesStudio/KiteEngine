"""Verify M50 structured buffer offsets and descriptor bindings in both compiler outputs."""

import os
import re
import subprocess
import tempfile
from pathlib import Path

SHADERS = Path(__file__).resolve().parents[1] / "Engine/Resources/Shaders"
FIELDS = ("MaxDrawDistance", "MinScreenSizePx", "FadeStartDistance", "CullFlags")


def check(shader, entry, binding):
    with tempfile.TemporaryDirectory() as tmp:
        listing = Path(tmp) / "shader.txt"
        for fmt in ("DXIL", "SPIR-V"):
            sdk = Path(os.environ.get("VULKAN_SDK", ".")) / "Bin" / "dxc.exe"
            command = [str(sdk) if sdk.exists() else "dxc", "-T", "cs_6_0", "-E", entry, "-Fc", str(listing),
                       "-Fo", str(Path(tmp) / "shader.bin"), str(SHADERS / shader)]
            if fmt == "SPIR-V":
                command.extend(("-spirv", "-fspv-target-env=vulkan1.3", "-fvk-use-dx-layout"))
            subprocess.run(command, check=True)
            text = listing.read_text(encoding="utf-8")
            if fmt == "DXIL":
                patterns = [rf"g_CullMeta\s+texture\s+struct\s+r/o.*t{binding},space8\s+1\b",
                            r"\$Element;.*Size:\s+16\b"]
                patterns.extend(rf"{field};.*Offset:\s+{i * 4}\b" for i, field in enumerate(FIELDS))
            else:
                patterns = [r"OpDecorate %g_CullMeta DescriptorSet 8\b",
                            rf"OpDecorate %g_CullMeta Binding {binding}\b",
                            r"OpDecorate %_runtimearr_GPUInstanceCullMeta ArrayStride 16\b"]
                for i, field in enumerate(FIELDS):
                    patterns.extend([rf'OpMemberName %GPUInstanceCullMeta {i} "{field}"',
                                     rf"OpMemberDecorate %GPUInstanceCullMeta {i} Offset {i * 4}\b"])
            for pattern in patterns:
                if not re.search(pattern, text):
                    raise ValueError(f"{fmt} {entry} reflection mismatch for {pattern}")
            print(f"{fmt} {entry} t{binding} space8 stride=16 offsets=0,4,8,12 PASS")


if __name__ == "__main__":
    check("GPUFrustumLODCull.hlsl", "EvaluateAndBlockScanCS", 3)
    check("BVHTraverseLevel.hlsl", "CSSeedRootQueue", 25)
    check("BVHTraverseLevel.hlsl", "ClusterDAGInstancePreCullCS", 25)
