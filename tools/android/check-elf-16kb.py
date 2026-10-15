"""检查 APK 内每个原生库的 ELF LOAD 段是否符合 16 KB 页对齐要求。

规则（Android 官方 16 KB 页支持文档与 check_elf_alignment.sh）：
  * 每个 PT_LOAD 段的 p_align 必须 >= 16384；
  * 每个 PT_LOAD 段必须满足 p_vaddr % p_align == p_offset % p_align。

用法：
  python tools/android/check-elf-16kb.py apps/android/app/build/outputs/apk/debug/app-debug.apk

Android 16 会在安装与启动时检查 APK 内每个原生库是否满足上述条件，与设备实际页
大小无关；不满足时系统会弹出兼容性提示。NDK r27 默认按 4 KB 链接，需要在 CMake
参数中开启 ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES（见 apps/android/app/build.gradle.kts）。

退出码：0 表示全部合规，1 表示存在不合规的库或 APK 内没有原生库。
"""

import struct
import sys
import zipfile

PT_LOAD = 1


def load_segments(data: bytes):
    if data[:4] != b"\x7fELF":
        return None
    is64 = data[4] == 2
    little = data[5] == 1
    endian = "<" if little else ">"
    if is64:
        e_phoff = struct.unpack_from(endian + "Q", data, 0x20)[0]
        e_phentsize = struct.unpack_from(endian + "H", data, 0x36)[0]
        e_phnum = struct.unpack_from(endian + "H", data, 0x38)[0]
        # p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align
        fmt = endian + "IIQQQQQQ"
        off_index, vaddr_index, align_index = 2, 3, 7
    else:
        e_phoff = struct.unpack_from(endian + "I", data, 0x1C)[0]
        e_phentsize = struct.unpack_from(endian + "H", data, 0x2A)[0]
        e_phnum = struct.unpack_from(endian + "H", data, 0x2C)[0]
        # p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align
        fmt = endian + "IIIIIIII"
        off_index, vaddr_index, align_index = 1, 2, 6
    segments = []
    for index in range(e_phnum):
        offset = e_phoff + index * e_phentsize
        fields = struct.unpack_from(fmt, data, offset)
        if fields[0] == PT_LOAD:
            segments.append({
                "align": fields[align_index],
                "offset": fields[off_index],
                "vaddr": fields[vaddr_index],
            })
    return segments


def main(path: str) -> int:
    failures = 0
    with zipfile.ZipFile(path) as archive:
        names = sorted(n for n in archive.namelist() if n.startswith("lib/") and n.endswith(".so"))
        if not names:
            print("APK 中没有原生库")
            return 1
        for name in names:
            data = archive.read(name)
            segments = load_segments(data)
            if segments is None:
                print(f"{name}: 不是 ELF 文件")
                failures += 1
                continue
            problems = []
            for seg in segments:
                align = seg["align"] or 1
                if align < 16384:
                    problems.append(f"p_align=0x{align:x} < 0x4000")
                elif seg["vaddr"] % align != seg["offset"] % align:
                    problems.append(
                        f"vaddr%align=0x{seg['vaddr'] % align:x} != offset%align=0x{seg['offset'] % align:x}")
            detail = ", ".join(f"align=0x{s['align']:x} off=0x{s['offset']:x} va=0x{s['vaddr']:x}"
                               for s in segments)
            if problems:
                failures += 1
                print(f"不合规 {name}: {'; '.join(problems)} | {detail}")
            else:
                print(f"合规   {name}: {detail}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
