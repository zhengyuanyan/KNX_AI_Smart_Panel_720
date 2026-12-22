#!/usr/bin/env python3
"""Converts the ETS application header (KNX_Smart_Panel_720.h) into the OpenKNX
style application header (components/knx_app/include/knxprod.h).

The result keeps every parameter and communication object definition of the
source header with its original name, address and value, so that the firmware
reads the ETS data exactly as ETS defines it:

  #define Number_of_pages_Max_15   4416   // raw parameter address
  #define ParamNumber_of_pages_Max_15 (knx.paramByte(Number_of_pages_Max_15))
  #define KoSwitch_control         388    // raw group object number

The two things rewritten are the ones that cannot be used as they are in this
C firmware:
  * the accessor macros (Param..., knx.paramByte()) are bound to the C facade
    of knx_facade.h instead of the OpenKNX KnxFacade class,
  * the second block of the source header defines every KoXxx accessor as
    "(knx.getGroupObject(KoXxx))", which shadows the number it refers to and
    therefore cannot be compiled; group objects are addressed by the raw
    KoXxx numbers with the knx_service API (knx_go_bind/write/read).

Usage:
    python tools/make_knxprod.py             # regenerate knxprod.h
    python tools/make_knxprod.py --check     # exit 1 when out of date
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / "KNX_Smart_Panel_720.h"
XML = ROOT / "KNX_Smart_Panel_720.xml"
OUT = ROOT / "components/knx_app/include/knxprod.h"

PARAM_SIZE = 14336  # LdCtrlRelSegment Size of the XML application

KO_RE = re.compile(r"^#define\s+(Ko\w+)\s+(\d+)\s*$")


def strip_blank_edges(lines: list[str]) -> list[str]:
    start = 0
    end = len(lines)
    while start < end and not lines[start].strip():
        start += 1
    while end > start and not lines[end - 1].strip():
        end -= 1
    return lines[start:end]


def split_header(lines: list[str]) -> dict:
    """Splits the ETS header into the sections that are carried over."""
    param_delay_start = next(i for i, l in enumerate(lines) if l.startswith("#define paramDelay"))
    param_delay_end = param_delay_start
    while param_delay_end < len(lines) and not lines[param_delay_end].rstrip().endswith(") : 0 )"):
        param_delay_end += 1
    param_delay = lines[param_delay_start : param_delay_end + 1]

    first_param = next(i for i, l in enumerate(lines) if l.startswith("#define Param"))
    comm_marker = next(
        i for i, l in enumerate(lines) if l.startswith("// Communication objects")
    )

    # Raw group object numbers: from the marker up to the first comment line
    # after the defines (the accessor block starts with "// General").
    ko_start = comm_marker
    ko_end = comm_marker + 1
    seen_define = False
    for i in range(comm_marker + 1, len(lines)):
        line = lines[i].strip()
        if line.startswith("#define Ko") and "getGroupObject" not in line:
            seen_define = True
            ko_end = i + 1
        elif seen_define:
            break

    enum_marker = next(i for i, l in enumerate(lines) if l.strip() == "// enumeration types")
    tail = lines[enum_marker:]

    return {
        "param_delay": param_delay,
        "raw_params": strip_blank_edges(lines[param_delay_end + 1 : first_param]),
        "param_accessors": strip_blank_edges(lines[first_param : comm_marker]),
        "ko_marker": lines[comm_marker].rstrip(),
        "ko_defines": strip_blank_edges(lines[ko_start + 1 : ko_end]),
        "tail": strip_blank_edges(tail),
    }


def ko_table(lines: list[str]) -> list[tuple[int, str]]:
    out = []
    for line in lines:
        m = KO_RE.match(line.strip())
        if m:
            out.append((int(m.group(2)), m.group(1)))
    return out


def app_metadata(xml_path: Path, ko_numbers: list[int]) -> dict:
    meta = {
        "name": "KNX_Smart_Panel_720",
        "order_number": "KNX_Smart_Panel_720",
        "app_number": 0,
        "app_version": 0,
        "max_ko": max(ko_numbers) if ko_numbers else 0,
    }
    if not xml_path.exists():
        return meta
    text = xml_path.read_text(encoding="utf-8", errors="replace")
    m = re.search(r"<ApplicationProgram\b[^>]*>", text)
    if m:
        head = m.group(0)
        num = re.search(r'ApplicationNumber="(\d+)"', head)
        ver = re.search(r'ApplicationVersion="(\d+)"', head)
        if num:
            meta["app_number"] = int(num.group(1))
        if ver:
            meta["app_version"] = int(ver.group(1))
    m = re.search(r'<Product\b[^>]*OrderNumber="([^"]+)"', text)
    if m:
        meta["order_number"] = m.group(1)
    for num in re.findall(r"<ComObject\b[^>]*Number=\"(\d+)\"", text):
        meta["max_ko"] = max(meta["max_ko"], int(num))
    return meta


def build(lines: list[str], xml_path: Path) -> str:
    s = split_header(lines)
    kos = ko_table(s["ko_defines"])
    meta = app_metadata(xml_path, [n for n, _ in kos])

    out: list[str] = [
        "/* Generated by tools/make_knxprod.py - do not edit.",
        " * Source: KNX_Smart_Panel_720.h (ETS application header) + KNX_Smart_Panel_720.xml.",
        " * OpenKNX style application header: parameters and group objects keep the",
        " * names, addresses and object numbers of the ETS application header. */",
        "#pragma once",
        "",
        "#include <stdbool.h>",
        "#include <stdint.h>",
        '#include "knx_facade.h"',
        "",
    ]
    out += s["param_delay"]
    out += [
        "",
        f'#define MAIN_FirmwareName "{meta["name"]}"',
        f"#define MAIN_ApplicationNumber {meta['app_number']}",
        f"#define MAIN_ApplicationVersion {meta['app_version']}",
        "#define MAIN_ApplicationEncoding iso-8859-15",
        f"#define MAIN_ParameterSize {PARAM_SIZE}",
        f"#define MAIN_MaxKoNumber {meta['max_ko']}",
        f'#define MAIN_OrderNumber "{meta["order_number"]}"',
        "",
    ]
    if not s["raw_params"] or not s["raw_params"][0].startswith("//"):
        out += ["// Parameter with single occurrence", ""]
    out += s["raw_params"]
    out += ["", "// Parameter accessors (knx.paramByte() etc. from knx_facade.h)", ""]
    out += s["param_accessors"]
    out += [
        "",
        s["ko_marker"],
        "",
    ]
    out += s["ko_defines"]
    out += [
        "",
        "/* Group objects are addressed by these numbers (knx_go_bind / knx_go_write /",
        " * knx_go_read of knx_service.h). The knx.getGroupObject() accessors of the",
        " * ETS header are not used: they shadow the numbers they refer to. */",
        "",
    ]
    out += s["tail"]
    out.append("")
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--header", type=Path, default=HEADER)
    parser.add_argument("--xml", type=Path, default=XML)
    parser.add_argument("--out", type=Path, default=OUT)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()

    text = build(args.header.read_text(encoding="utf-8").splitlines(), args.xml)
    if args.check:
        current = args.out.read_text(encoding="utf-8") if args.out.exists() else ""
        if current != text:
            print(f"{args.out} is out of date, run tools/make_knxprod.py", file=sys.stderr)
            return 1
        print(f"{args.out} is up to date")
        return 0
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {args.out.relative_to(ROOT)} ({len(text.splitlines())} lines)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
