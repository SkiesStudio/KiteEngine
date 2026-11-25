import pathlib
import sys

def main() -> int:
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    data = src.read_bytes()
    if dst.exists() and dst.stat().st_mtime >= src.stat().st_mtime:
        existing = dst.read_text(encoding="utf-8", errors="ignore")
        if f"/* byte_count={len(data)} */" in existing:
            return 0
    dst.parent.mkdir(parents=True, exist_ok=True)
    lines = [f"#pragma once", f"#include <cstdint>", f"/* byte_count={len(data)} */", "namespace Axle::Detail {"]
    lines.append(f"inline constexpr uint8_t kEmbeddedRobotoMediumTTF[{len(data)}] = {{")
    for off in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in data[off:off + 16])
        comma = "," if (off + 16) < len(data) else ""
        lines.append(f"    {chunk}{comma}")
    lines.append("};")
    lines.append("}")
    dst.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
