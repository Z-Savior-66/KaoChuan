#!/usr/bin/env python3
"""Check the linked CH32V407 ELF, including vector words and symbol bindings.

An enabled IRQ left as a weak startup alias links successfully, but hangs on the
first interrupt. Run this on the actual delivery ELF, not on individual objects.
"""
import argparse
from pathlib import Path
import struct
import sys

# IRQn in ch32v4x7.h already includes the 16 core vector entries.
REQUIRED = {
    "NMI_Handler": 2, "HardFault_Handler": 3,
    "TIM2_IRQHandler": 44, "TIM3_IRQHandler": 45,
    "TIM4_IRQHandler": 46, "USART2_IRQHandler": 54,
    "USART3_IRQHandler": 55, "TIM5_IRQHandler": 66, "TIM6_IRQHandler": 70,
    "ETH_IRQHandler": 77, "USBHS1_IRQHandler": 83,
    "DMA1_Channel2_IRQHandler":28,"DMA1_Channel3_IRQHandler":29,
    "DMA1_Channel6_IRQHandler":32,"DMA1_Channel7_IRQHandler":33,
}


def check(path):
    data = Path(path).read_bytes()
    if data[:6] != b"\x7fELF\x01\x01":
        raise ValueError("expected ELF32 little endian")
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    shoff, shentsize, shnum = header[6], header[11], header[12]
    sections = [struct.unpack_from("<10I", data, shoff + i * shentsize)
                for i in range(shnum)]
    symbols = {}
    functions = []
    for sec in sections:
        if sec[1] != 2:  # SHT_SYMTAB
            continue
        strings = sections[sec[6]]
        table = data[strings[4]:strings[4] + strings[5]]
        for pos in range(sec[4], sec[4] + sec[5], sec[9]):
            name, addr, size, info, other, index = struct.unpack_from("<IIIBBH", data, pos)
            end = table.index(0, name)
            label = table[name:end].decode()
            symbols[label] = (addr, info >> 4, index)
            if (info & 15) == 2 and size and 0 < index < len(sections):
                functions.append((label, addr, size, index))
    start = symbols["_start"][0]
    errors = []
    for name, vector in REQUIRED.items():
        symbol = symbols.get(name)
        if symbol is None or symbol[1] != 1 or symbol[2] == 0:
            errors.append(f"{name}: missing strong global handler ({symbol})")
            continue
        vector_addr = start + vector * 4
        sec = next((s for s in sections if s[1] == 1 and s[3] <= vector_addr
                    and vector_addr + 4 <= s[3] + s[5]), None)
        if sec is None:
            errors.append(f"{name}: vector is outside file-backed sections")
            continue
        actual = struct.unpack_from("<I", data, sec[4] + vector_addr - sec[3])[0]
        if actual != symbol[0] or not (sections[symbol[2]][2] & 4):
            errors.append(f"{name}: vector {actual:#x} != executable handler {symbol[0]:#x}")
    # The compiler accepts these standard RISC-V CSRs, but this CH32V407
    # traps on mcycle at runtime. Check actual instructions in linked
    # functions, not byte patterns in strings/data or just the source text.
    for name, addr, size, index in functions:
        sec = sections[index]
        if sec[1] != 1 or not (sec[2] & 4):
            continue
        offset = addr - sec[3]
        if offset < 0 or offset + size > sec[5]:
            continue
        code = data[sec[4] + offset:sec[4] + offset + size]
        pos = 0
        while pos + 2 <= len(code):
            half = int.from_bytes(code[pos:pos + 2], 'little')
            if half & 3 != 3:
                pos += 2
                continue
            if pos + 4 > len(code):
                break
            word = int.from_bytes(code[pos:pos + 4], 'little')
            if word & 127 == 0x73 and (word >> 12) & 7 and word >> 20 in (0xB00, 0xB80):
                errors.append(f'{name}: unsupported cycle-counter CSR at {addr + pos:#x}: {word:08x}')
            pos += 4
    return errors


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf")
    args = parser.parse_args()
    failures = check(args.elf)
    for failure in failures:
        print("FAIL:", failure)
    if not failures:
        print(f"PASS: {len(REQUIRED)} enabled/core interrupt vectors have strong handlers; no unsupported cycle-counter CSR")
    sys.exit(bool(failures))
