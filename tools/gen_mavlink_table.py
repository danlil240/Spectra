#!/usr/bin/env python3
"""Generate src/adapters/px4/mavlink/mavlink_message_table.hpp from the MAVLink XML.

The table describes every message of development.xml and what it includes
(common.xml, standard.xml, minimal.xml), which is the dialect PX4 builds: name,
CRC_EXTRA, wire sizes, which field tells instances of a message apart, and each
field's type, wire offset, unit, scale and mark for "no value".

The header is committed, so builds need neither this script nor the network.
To move to a newer MAVLink, set COMMIT below (or pass --commit), run the script,
and update the version in THIRD_PARTY_NOTICES.md:

    python tools/gen_mavlink_table.py                 # download the XML
    python tools/gen_mavlink_table.py --xml-dir DIR   # or read a local copy
    python tools/gen_mavlink_table.py --check ...     # only compare with the header

Licenses: see licenses/MAVLink-LICENSE.txt (the output carries MAVLink's MIT
terms for generated code).
"""

import argparse
import pathlib
import sys
import urllib.request
import xml.etree.ElementTree as ET

COMMIT = "4e2d89b80930fcf03b5f55b50adffa43547e1157"
COMMIT_DATE = "2026-12-01"
ROOT_XML = "development.xml"
URL = "https://raw.githubusercontent.com/mavlink/mavlink/{commit}/message_definitions/v1.0/{name}"

REPO = pathlib.Path(__file__).resolve().parent.parent
OUTPUT = REPO / "src" / "adapters" / "px4" / "mavlink" / "mavlink_message_table.hpp"

TYPES = {
    "uint8_t": ("U8", 1),
    "int8_t": ("I8", 1),
    "uint16_t": ("U16", 2),
    "int16_t": ("I16", 2),
    "uint32_t": ("U32", 4),
    "int32_t": ("I32", 4),
    "uint64_t": ("U64", 8),
    "int64_t": ("I64", 8),
    "float": ("F32", 4),
    "double": ("F64", 8),
    "char": ("Char", 1),
}

# Wire units that are a scaled form of a plain one: (factor, shown unit).
# Units not listed are shown as they are.  Times stay in us / ms, because the
# field names say so (time_usec, time_boot_ms).
UNITS = {
    "degE7": ("1e-7", "deg"),
    "degE5": ("1e-5", "deg"),
    "cdeg": ("0.01", "deg"),
    "deg/2": ("2.0", "deg"),
    "ddeg/s": ("0.1", "deg/s"),
    "mm": ("0.001", "m"),
    "cm": ("0.01", "m"),
    "dm": ("0.1", "m"),
    "dam": ("10.0", "m"),
    "mm/s": ("0.001", "m/s"),
    "cm/s": ("0.01", "m/s"),
    "dm/s": ("0.1", "m/s"),
    "m/s*5": ("0.2", "m/s"),
    "mrad/s": ("0.001", "rad/s"),
    "mV": ("0.001", "V"),
    "mA": ("0.001", "A"),
    "cA": ("0.01", "A"),
    "mG": ("0.001", "G"),
    "mgauss": ("0.001", "gauss"),
    "cdegC": ("0.01", "degC"),
    "d%": ("0.1", "%"),
    "c%": ("0.01", "%"),
}
# Scaled fields whose name repeats the wire unit keep it.
UNIT_SUFFIXES = {"mm": "_mm", "cm": "_cm", "mV": "_mv", "mA": "_ma"}
# Messages that come once per instance without instance="true" in the definition.
INSTANCE_FIELDS = {"DEBUG": "ind"}
INTEGER_LIMITS = {
    f"{sign}INT{bits}_{end}": value
    for bits in (8, 16, 32)
    for sign, end, value in (
        ("U", "MIN", 0),
        ("U", "MAX", 2**bits - 1),
        ("", "MIN", -(2 ** (bits - 1))),
        ("", "MAX", 2 ** (bits - 1) - 1),
    )
}


def crc_accumulate(data, crc):
    """MAVLink's X.25 CRC (CRC-16/MCRF4XX)."""
    for b in data:
        tmp = (b ^ (crc & 0xFF)) & 0xFF
        tmp = (tmp ^ (tmp << 4)) & 0xFF
        crc = ((crc >> 8) ^ (tmp << 8) ^ (tmp << 3) ^ (tmp >> 4)) & 0xFFFF
    return crc


def number(text, enums):
    """A value in the definitions: a number, a limit such as UINT16_MAX or an enum entry."""
    if text in INTEGER_LIMITS:
        return float(INTEGER_LIMITS[text])
    if text in enums:
        return float(enums[text])
    return float(int(text, 16)) if text.lower().startswith("0x") else float(text)


def invalid_mark(text, ctype, enums):
    """(MavNoValue, raw value) for the `invalid` attribute of a field.

    https://mavlink.io/en/guide/xml_schema.html#invalid.  NaN needs no mark: it is
    decoded as it is.
    """
    if not text or ctype == "char" or "," in text:
        return None
    array = text.startswith("[")
    text = text.strip("[]")
    if text.endswith(":"):
        if text[:-1].lower() != "nan":
            sys.exit(f"invalid={text!r} is not known")
        return "NanFirst", 0.0
    value = number(text, enums)
    if value != value:
        return None
    # A quaternion or a velocity may have a 0 in it: "[0]" of floats is an array of zeros.
    return ("AllMarked" if array and ctype in ("float", "double") else "Marked"), value


class Field:
    def __init__(self, node, extension, enums):
        text = node.get("type")
        self.name = node.get("name")
        self.extension = extension
        self.array_len = 0
        if "[" in text:
            text, length = text.rstrip("]").split("[")
            self.array_len = int(length)
        self.ctype = "uint8_t" if text == "uint8_t_mavlink_version" else text
        self.tag, self.size = TYPES[self.ctype]
        self.wire_size = self.size * max(self.array_len, 1)
        self.offset = 0

        self.unit = node.get("units", "")
        self.scale = "1.0"
        suffix = UNIT_SUFFIXES.get(self.unit)
        if self.unit in UNITS and not (suffix and self.name.lower().endswith(suffix)):
            self.scale, self.unit = UNITS[self.unit]
        elif node.get("multiplier"):
            num, _, den = node.get("multiplier").partition("/")
            self.scale = repr(float(num) / float(den) if den else float(num))
        self.mark = invalid_mark(node.get("invalid"), self.ctype, enums)
        self.instance = node.get("instance") == "true"


class Message:
    def __init__(self, node, enums):
        self.id = int(node.get("id"))
        self.name = node.get("name")
        self.fields = []  # in the order of the definition
        extension = False
        for child in node:
            if child.tag == "extensions":
                extension = True
            elif child.tag == "field":
                self.fields.append(Field(child, extension, enums))

        own = INSTANCE_FIELDS.get(self.name)
        self.instance = next(
            (i for i, f in enumerate(self.fields) if f.instance or f.name == own), None
        )

        # On the wire the base fields are ordered by the size of their type,
        # largest first; extension fields follow in the order they are defined.
        base = sorted((f for f in self.fields if not f.extension), key=lambda f: -f.size)
        ext = [f for f in self.fields if f.extension]
        at = 0
        for f in base + ext:
            f.offset = at
            at += f.wire_size
        self.min_len = sum(f.wire_size for f in base)
        self.max_len = at
        if self.max_len > 255:
            sys.exit(f"{self.name}: payload of {self.max_len} bytes")

        crc = crc_accumulate((self.name + " ").encode(), 0xFFFF)
        for f in base:
            crc = crc_accumulate(f"{f.ctype} {f.name} ".encode(), crc)
            if f.array_len:
                crc = crc_accumulate(bytes([f.array_len]), crc)
        self.crc_extra = (crc & 0xFF) ^ (crc >> 8)


def load_messages(read_xml, name, seen, enums, messages):
    if name in seen:
        return
    seen.append(name)
    root = ET.fromstring(read_xml(name))
    for include in root.findall("include"):
        load_messages(read_xml, include.text.strip(), seen, enums, messages)
    for entry in root.iterfind("./enums/enum/entry"):
        if (entry.get("value") or "").isdigit():
            enums[entry.get("name")] = int(entry.get("value"))
    for node in root.iterfind("./messages/message"):
        m = Message(node, enums)
        if m.id in messages:
            sys.exit(f"duplicate message id {m.id}: {m.name}, {messages[m.id].name}")
        messages[m.id] = m


def render(messages, files, commit, date):
    out = [
        "#pragma once",
        "",
        "// Generated by tools/gen_mavlink_table.py. Do not edit.",
        "//",
        f"// Source: https://github.com/mavlink/mavlink commit {commit}",
        f"// ({date}), message_definitions/v1.0: {', '.join(files)}.",
        "// Generated from the MAVLink message definitions, under MAVLink's MIT terms for",
        "// generated code: licenses/MAVLink-LICENSE.txt.",
        "",
        '#include "mavlink_dialect.hpp"',
        "",
        "// clang-format off",
        "",
        "namespace spectra::px4::mavlink_table",
        "{",
        "",
        "using enum MavFieldType;",
        "using enum MavNoValue;",
        "",
        "// name, unit, scale, type, array length (0: scalar), wire offset, and how the",
        "// sender marks that there is no value; in the order of the message definition.",
        "inline constexpr MavFieldDef k_fields[] = {",
    ]
    rows = []
    index = 0
    for m in sorted(messages.values(), key=lambda m: m.id):
        out.append(f"    // {m.name}")
        for f in m.fields:
            mark = f", {f.mark[0]}, {f.mark[1]!r}" if f.mark else ""
            out.append(
                f'    {{"{f.name}", "{f.unit}", {f.scale}, {f.tag}, {f.array_len}, {f.offset}{mark}}},'
            )
        instance = f", {m.instance}" if m.instance is not None else ""
        rows.append(
            f'    {{"{m.name}", {m.id}, {index}, {len(m.fields)}, {m.crc_extra}, '
            f"{m.min_len}, {m.max_len}{instance}}},"
        )
        index += len(m.fields)
    out += [
        "};",
        "",
        "// name, id, first field, field count, CRC_EXTRA, payload size without and with",
        "// extension fields, and the field that tells instances apart; sorted by id.",
        "inline constexpr MavMessageDef k_messages[] = {",
        *rows,
        "};",
        "",
        "}   // namespace spectra::px4::mavlink_table",
        "",
        "// clang-format on",
        "",
    ]
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--xml-dir", type=pathlib.Path, help="read the XML files from here")
    parser.add_argument("--commit", default=COMMIT, help="mavlink/mavlink commit to use")
    parser.add_argument("--date", default=COMMIT_DATE, help="date of that commit")
    parser.add_argument("--check", action="store_true", help="fail if the header differs")
    args = parser.parse_args()

    def read_xml(name):
        if args.xml_dir:
            return (args.xml_dir / name).read_bytes()
        with urllib.request.urlopen(URL.format(commit=args.commit, name=name)) as response:
            return response.read()

    files, messages = [], {}
    load_messages(read_xml, ROOT_XML, files, {}, messages)
    text = render(messages, files, args.commit, args.date)

    if args.check:
        if OUTPUT.read_text(encoding="utf-8") != text:
            sys.exit(f"{OUTPUT} is not what this script generates")
        print("up to date")
        return
    OUTPUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"{len(messages)} messages, {sum(len(m.fields) for m in messages.values())} fields")


if __name__ == "__main__":
    main()
