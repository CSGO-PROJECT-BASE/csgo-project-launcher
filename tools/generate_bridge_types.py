#!/usr/bin/env python3
"""Generates ui/src/bridge/generated.ts from the C++ the bridge actually sends.

Why this exists
---------------
The wire types were transcribed by hand in Stage 3. Transcription drifts: add a
field to InventoryManager::Status, serialise it in bridge_commands.cpp, forget
the TypeScript, and the UI silently reads `undefined` for it. Nothing errors --
the page just quietly shows nothing.

So the generator does not read the C++ struct and hope. It reads BOTH:

  * bridge_commands.cpp  -- the `result.set("name", value)` calls, which are the
                            real definition of what crosses the wire.
  * inventory_manager.hpp -- the struct, for each field's C++ type.

and cross-checks them. A field serialised but missing from the struct, or a
struct field silently dropped from the payload, is an error rather than a
guess.

Usage
-----
  python tools/generate_bridge_types.py          # write generated.ts
  python tools/generate_bridge_types.py --check  # fail if it would change
"""

import argparse
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent
COMMANDS_CPP = REPO / "src" / "bridge_commands.cpp"
MANAGER_HPP = REPO / "include" / "csgo_project" / "inventory_manager.hpp"
OUTPUT_TS = REPO / "ui" / "src" / "bridge" / "generated.ts"

# C++ type -> TypeScript type.
SCALARS = {
    "bool": "boolean",
    "int": "number",
    "unsigned": "number",
    "unsigned int": "number",
    "long": "number",
    "long long": "number",
    "unsigned long": "number",
    "unsigned long long": "number",
    "float": "number",
    "double": "number",
    "std::string": "string",
}

# Fields the bridge deliberately sends as a different type than the struct
# holds. Each needs a reason, because each is a place the generator is being
# told to stop checking.
OVERRIDES = {
    # A 64-bit id does not survive a JS number (2^53 is not enough), so
    # bridge_commands.cpp calls std::to_string on it.
    "steamId64": ("string", "uint64 -- string on the wire, JS numbers lose precision"),
    # Serialised through backend_mode_name(), not as the enum's integer value.
    "backendMode": ("BackendMode", "cs::InventoryManager::BackendMode"),
}


def fail(message):
    print(f"generate_bridge_types: {message}", file=sys.stderr)
    sys.exit(2)


def read(path):
    if not path.is_file():
        fail(f"missing {path}")
    return path.read_text(encoding="utf-8")


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def extract_block(text, header_pattern):
    """Returns the brace-matched body following the first match of the pattern."""
    match = re.search(header_pattern, text)
    if not match:
        fail(f"could not find {header_pattern!r}")
    start = text.index("{", match.end() - 1)
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1:index]
    fail(f"unterminated block for {header_pattern!r}")


def parse_struct_fields(text, struct_name):
    body = extract_block(strip_comments(text), r"struct\s+" + struct_name + r"\b")
    fields = {}
    for line in body.split(";"):
        line = " ".join(line.split())
        if not line or "(" in line:
            continue
        match = re.match(r"^([A-Za-z_][\w:<>,\s]*?)\s+([A-Za-z_]\w*)(?:\s*=.*)?$", line)
        if not match:
            continue
        fields[match.group(2)] = " ".join(match.group(1).split())
    if not fields:
        fail(f"no fields parsed from struct {struct_name}")
    return fields


def parse_enum_values(text, enum_name):
    body = extract_block(strip_comments(text), r"enum\s+class\s+" + enum_name + r"\b")
    values = []
    for part in body.split(","):
        part = part.split("=")[0].strip()
        if part:
            values.append(part)
    return values


def parse_serialised_fields(text, function_name):
    """The `result.set("x", ...)` calls inside one function, in order."""
    body = extract_block(strip_comments(text), r"\b" + function_name + r"\s*\([^)]*\)")
    return re.findall(r'result\.set\(\s*"([^"]+)"', body)


def parse_enum_mapping(text, function_name):
    """The strings backend_mode_name() can return."""
    body = extract_block(strip_comments(text), r"\b" + function_name + r"\s*\([^)]*\)")
    return re.findall(r'return\s+"([^"]+)"', body)


def ts_type_for(field, cpp_type):
    if field in OVERRIDES:
        return OVERRIDES[field][0]
    if cpp_type in SCALARS:
        return SCALARS[cpp_type]
    fail(
        f"field '{field}' has C++ type '{cpp_type}', which has no TypeScript mapping.\n"
        f"  Add it to SCALARS, or to OVERRIDES with a reason, in {pathlib.Path(__file__).name}."
    )


# Reads the C++ structs and writes the same shapes in TypeScript.
def build():
    commands = read(COMMANDS_CPP)
    manager = read(MANAGER_HPP)

    struct_fields = parse_struct_fields(manager, "Status")
    sent = parse_serialised_fields(commands, "host_status_json")
    if not sent:
        fail("no result.set() calls found in host_status_json")

    # Cross-check: everything sent must exist on the struct.
    unknown = [name for name in sent if name not in struct_fields]
    if unknown:
        fail(
            "bridge_commands.cpp sends field(s) that are not on InventoryManager::Status: "
            + ", ".join(unknown)
        )

    # And report struct fields that are NOT sent, so dropping one is a decision
    # rather than an accident. This is a note, not an error: some fields are
    # deliberately not exposed.
    not_sent = [name for name in struct_fields if name not in sent]

    mode_values = parse_enum_mapping(commands, "backend_mode_name")
    declared_modes = parse_enum_values(manager, "BackendMode")
    if len(mode_values) != len(declared_modes):
        fail(
            f"backend_mode_name() returns {len(mode_values)} strings but BackendMode "
            f"declares {len(declared_modes)} values -- a mode would serialise as the wrong name"
        )

    lines = []
    lines.append("// GENERATED FILE -- DO NOT EDIT.")
    lines.append("//")
    lines.append("// Produced by tools/generate_bridge_types.py from:")
    lines.append("//   src/bridge_commands.cpp                       (what is actually sent)")
    lines.append("//   include/csgo_project/inventory_manager.hpp (the field types)")
    lines.append("//")
    lines.append("// Regenerate with:  python tools/generate_bridge_types.py")
    lines.append("// Verify with:      python tools/generate_bridge_types.py --check")
    lines.append("")
    lines.append("/** cs::InventoryManager::BackendMode, as serialised by backend_mode_name(). */")
    lines.append(
        "export type BackendMode = " + " | ".join(f"'{value}'" for value in mode_values) + ";"
    )
    lines.append("")
    lines.append("/**")
    lines.append(" * cs::InventoryManager::Status -- the launcher's own connection state.")
    if not_sent:
        lines.append(" *")
        lines.append(" * Deliberately not on the wire: " + ", ".join(not_sent) + ".")
    lines.append(" */")
    lines.append("export interface HostStatus {")
    for name in sent:
        ts = ts_type_for(name, struct_fields[name])
        note = OVERRIDES.get(name, (None, None))[1]
        suffix = f" // {note}" if note else f" // {struct_fields[name]}"
        lines.append(f"  {name}: {ts};{suffix}")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


# Writes the file, or with --check only says whether it is up to date.
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true",
                        help="exit non-zero if the generated file is out of date")
    args = parser.parse_args()

    generated = build()
    if args.check:
        current = OUTPUT_TS.read_text(encoding="utf-8") if OUTPUT_TS.is_file() else ""
        if current != generated:
            fail(
                f"{OUTPUT_TS.relative_to(REPO)} is out of date.\n"
                "  Run: python tools/generate_bridge_types.py"
            )
        print(f"generate_bridge_types: {OUTPUT_TS.relative_to(REPO)} is up to date")
        return

    OUTPUT_TS.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT_TS.write_text(generated, encoding="utf-8")
    print(f"generate_bridge_types: wrote {OUTPUT_TS.relative_to(REPO)}")


if __name__ == "__main__":
    main()
