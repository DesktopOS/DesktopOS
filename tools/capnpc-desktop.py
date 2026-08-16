#!/usr/bin/env python3
"""Generate the RPC description of every interface in a Cap'n Proto schema.

capnp compile knows how to encode a struct and nothing about how this system carries one. What it
does not emit -- and what the layer above the encoding needs -- is the part that ties a method to an
ordinal, and a handle field to the handle travelling beside the message rather than inside it:

    the interface's identifier   what a receiver checks a channel is speaking before it dispatches
    the method ordinals          which capnp assigns and nothing else writes down
    the handle fields            which fields are handles, in what order, and of what kind

The encoding never learns what a handle is. A field marked $handle in the schema is a UInt32 holding
a present or absent marker, and this emits the code that puts a real handle in the channel's handle
array on the way out and takes it back, kind checked, on the way in. See
user-include/base/rpc/envelope.h for why a marker rather than an index.

Not a capnp plugin, though capnp has a protocol for those. A plugin is handed the request on stdin
and writes wherever it likes, which Meson cannot express as a custom_target's outputs; this runs
capnp compile itself and takes an explicit --output, the way tools/syscalls.py does. What is parsed
is the same CodeGeneratorRequest either way.

Interfaces are described, not implemented. The generated struct carries constants and two functions
per method that has handles; the client and server that use them are library/base-rpc's, and are
written once rather than emitted per interface.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

# The schema that declares the annotation, and the name it declares. Looked up in the request by
# name rather than hardcoded by id, so that regenerating desktop.capnp's id does not silently stop
# every handle field from being recognised.
ANNOTATION_NAME = "handle"

# What each HandleType enumerant means on this side: the typed handle a caller holds, and the kind
# a receiver checks an arriving handle against. `any` has no kind to check, which is the whole
# difference between it and the rest.
HANDLE_KINDS = {
    "any": ("desktop::Handle", None),
    "addressSpace": ("desktop::AddressSpaceHandle", "kAddressSpace"),
    "channel": ("desktop::ChannelHandle", "kChannel"),
    "pageset": ("desktop::PagesetHandle", "kPageset"),
    "port": ("desktop::PortHandle", "kPort"),
    "process": ("desktop::ProcessHandle", "kProcess"),
    "thread": ("desktop::ThreadHandle", "kThread"),
    "timer": ("desktop::TimerHandle", "kTimer"),
    "vmar": ("desktop::VmarHandle", "kVmar"),
}

LINE_LENGTH = 120


class GenerateError(Exception):
    """Something in the schema this cannot describe. Carries what and why."""


def load_schema_module():
    """pycapnp's own schema.capnp, which is what a CodeGeneratorRequest is written in."""
    try:
        import capnp
    except ImportError as error:
        raise GenerateError(
            "pycapnp is not installed. It is what reads capnp's own CodeGeneratorRequest:\n"
            "    python3 -m venv .venv && .venv/bin/pip install pycapnp"
        ) from error

    capnp.remove_import_hook()
    package = os.path.dirname(capnp.__file__)

    # schema.capnp imports "/capnp/c++.capnp", so the root it resolves against is the directory
    # holding the package rather than the package itself.
    return capnp.load(os.path.join(package, "schema.capnp"), imports=[os.path.dirname(package)])


def request_for(schema, capnp_tool: str, import_paths: list[str], sources: list[str]):
    """Run capnp compile and read back the request it would hand a plugin."""
    command = [capnp_tool, "compile", "-o-"]
    for path in import_paths:
        command += ["--import-path=" + path]
    command += sources

    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0:
        raise GenerateError("capnp compile failed:\n" + result.stderr.decode(errors="replace").rstrip())

    # A context manager rather than a value, which is pycapnp's way of saying the reader owns the
    # buffer the message is read out of. The default traversal limit is meant for untrusted input;
    # this came out of a compiler that was just run, and a large schema exceeds it.
    return schema.CodeGeneratorRequest.from_bytes(result.stdout, traversal_limit_in_words=2**30)


def enumerant_names(request, node_id: int) -> dict[int, str]:
    """value -> name for an enum node, so an annotation's number can be read as what it was written as."""
    for node in request.nodes:
        if node.id == node_id and node.which() == "enum":
            return {index: enumerant.name for index, enumerant in enumerate(node.enum.enumerants)}

    raise GenerateError(f"the schema has no enum with id {node_id:#x}")


def find_annotation(request) -> tuple[int, dict[int, str]]:
    """The $handle annotation's id, and the names of the HandleType values it takes."""
    for node in request.nodes:
        if node.which() != "annotation":
            continue

        # displayName is "path/to/file.capnp:handle"; the part after the last colon is the name.
        if node.displayName.rsplit(":", 1)[-1] != ANNOTATION_NAME:
            continue

        kind = node.annotation.type
        if kind.which() != "enum":
            raise GenerateError(f"the {ANNOTATION_NAME} annotation is a {kind.which()} rather than an enum")

        return node.id, enumerant_names(request, kind.enum.typeId)

    raise GenerateError(
        f'no "{ANNOTATION_NAME}" annotation is in scope. An interface schema reaches it with:\n'
        '    using Rpc = import "/base/rpc/desktop.capnp";'
    )


def capitalise(name: str) -> str:
    """A field's capnp accessor suffix: `channel` is reached through getChannel and setChannel."""
    return name[:1].upper() + name[1:]


class Handle:
    """One handle-carrying field of a method's parameters or results."""

    def __init__(self, field_name: str, kind: str):
        self.name = field_name
        self.kind = kind
        self.type, self.object_type = HANDLE_KINDS[kind]


def handles_of(request, by_id, struct_id: int, annotation_id: int, values: dict[int, str], where: str) -> list[Handle]:
    """The handle fields of a parameter or result struct, in the order the schema declares them."""
    node = by_id.get(struct_id)
    if node is None or node.which() != "struct":
        return []

    found = []
    for field in node.struct.fields:
        marked = [a for a in field.annotations if a.id == annotation_id]
        if not marked:
            continue

        if field.which() != "slot" or field.slot.type.which() != "uint32":
            raise GenerateError(
                f"{where}.{field.name} is marked as a handle but is a "
                f"{field.slot.type.which() if field.which() == 'slot' else 'group'} rather than a UInt32"
            )

        value = marked[0].value
        if value.which() != "enum":
            raise GenerateError(f"{where}.{field.name} has a handle annotation that is not a HandleType")

        kind = values.get(value.enum)
        if kind not in HANDLE_KINDS:
            raise GenerateError(f"{where}.{field.name} names handle kind {kind!r}, which this does not know")

        found.append(Handle(field.name, kind))

    return found


class Method:
    def __init__(self, ordinal: int, name: str, params: list[Handle], results: list[Handle]):
        self.ordinal = ordinal
        self.name = name
        self.params = params
        self.results = results


class Interface:
    def __init__(self, name: str, type_id: int, methods: list[Method]):
        self.name = name
        self.id = type_id
        self.methods = methods


def interfaces_in(request, file_id: int) -> list[Interface]:
    """Every interface declared at the top level of one requested file."""
    by_id = {node.id: node for node in request.nodes}
    annotation_id, values = find_annotation(request)

    found = []
    for node in request.nodes:
        if node.which() != "interface" or node.scopeId != file_id:
            continue

        name = node.displayName[node.displayNamePrefixLength :]

        methods = []
        # A method's ordinal is its index here. codeOrder is the order it was written in, which is
        # allowed to differ once a schema has been rearranged, and is not what goes on the wire.
        for ordinal, method in enumerate(node.interface.methods):
            methods.append(
                Method(
                    ordinal,
                    method.name,
                    handles_of(request, by_id, method.paramStructType, annotation_id, values, f"{name}.{method.name}"),
                    handles_of(request, by_id, method.resultStructType, annotation_id, values, f"{name}.{method.name}"),
                )
            )

        found.append(Interface(name, node.id, methods))

    return found


def emit_handles(out: list[str], interface: Interface, method: Method, which: str, handles: list[Handle]) -> None:
    """The struct that moves one method's handles between the payload's markers and the channel's array."""
    struct = f"::{interface.name}::{capitalise(method.name)}{which}"
    name = f"{capitalise(method.name)}{which}Handles"

    out.append(f"  // The handles {method.name}'s {which.lower()} carry, in the order the schema declares them.")
    out.append(f"  struct {name} {{")
    out.append(f"    static constexpr size_t kCount = {len(handles)};")
    out.append("")

    for handle in handles:
        out.append(f"    {handle.type} {handle.name};")

    out.append("")
    out.append("    // Writes each field's marker and appends the handles it claims to `handles`, which must have")
    out.append("    // room for kCount more. `count` moves on by however many were appended.")
    out.append(f"    void put({struct}::Builder builder, desktop::Handle *handles, size_t &count) const {{")

    for handle in handles:
        out.append(f"      if ({handle.name}.isValid()) {{")
        out.append(f"        builder.set{capitalise(handle.name)}(::desktop::base::rpc::kHandlePresent);")
        out.append(f"        handles[count++] = {handle.name};")
        out.append("      } else {")
        out.append(f"        builder.set{capitalise(handle.name)}(::desktop::base::rpc::kHandleAbsent);")
        out.append("      }")

    out.append("    }")
    out.append("")
    out.append("    // Reads the markers, takes a handle per claim in declaration order, and checks each against")
    out.append("    // the kind the schema gave it. Nothing is filled in unless every one of them holds.")
    out.append(f"    ::desktop::base::rpc::HandleError take({struct}::Reader reader,")
    out.append("                                           const desktop::HandleInfo *delivered, size_t count) {")
    out.append("      using ::desktop::base::rpc::HandleError;")
    out.append("      size_t next = 0;")

    for handle in handles:
        out.append("")
        out.append(f"      auto {handle.name}Marker = reader.get{capitalise(handle.name)}();")
        out.append(f"      if ({handle.name}Marker == ::desktop::base::rpc::kHandlePresent) {{")
        out.append("        if (next >= count) {")
        out.append("          return HandleError::kMissing;")
        out.append("        }")
        out.append("        const auto &info = delivered[next++];")

        if handle.object_type is not None:
            out.append(f"        if (info.type != desktop::ObjectType::{handle.object_type}) {{")
            out.append("          return HandleError::kWrongType;")
            out.append("        }")

        out.append(f"        {handle.name} = {handle.type}(static_cast<uint64_t>(info.handle));")
        out.append(f"      }} else if ({handle.name}Marker == ::desktop::base::rpc::kHandleAbsent) {{")
        out.append(f"        {handle.name} = {handle.type}();")
        out.append("      } else {")
        out.append("        return HandleError::kMarker;")
        out.append("      }")

    out.append("")
    out.append("      // Handles nobody claimed are a disagreement about the method rather than something spare,")
    out.append("      // and letting them through would leak a handle nothing closes.")
    out.append("      if (next != count) {")
    out.append("        return HandleError::kSurplus;")
    out.append("      }")
    out.append("")
    out.append("      return HandleError::kValid;")
    out.append("    }")
    out.append("  };")
    out.append("")


def emit(interfaces: list[Interface], schema_header: str) -> str:
    out = [
        "// Generated by tools/capnpc-desktop.py. Do not edit.",
        "//",
        "// What the RPC layer needs about an interface and capnp does not emit: the identifier a",
        "// receiver checks a channel against, the ordinal of each method, and the handle fields --",
        "// which travel in the channel's handle array with only a marker left in the payload.",
        "#pragma once",
        "#include <base/rpc/envelope.h>",
        "#include <base/system/handle.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        f'#include "{schema_header}"',
        "",
        "namespace desktop::rpc {",
        "",
    ]

    for interface in interfaces:
        out.append(f"struct {interface.name} {{")
        out.append(f"  static constexpr uint64_t kInterfaceId = {interface.id:#x}ull;")
        out.append(f"  static constexpr uint16_t kMethodCount = {len(interface.methods)};")
        out.append("")

        out.append("  enum class Method : uint16_t {")
        for method in interface.methods:
            out.append(f"    k{capitalise(method.name)} = {method.ordinal},")
        out.append("  };")
        out.append("")

        out.append("  // For diagnostics. Null for an ordinal this build does not have, which is what an older")
        out.append("  // peer calling a method added since is.")
        out.append("  static const char *methodName(uint16_t ordinal) {")
        out.append("    switch (ordinal) {")
        for method in interface.methods:
            out.append(f'    case {method.ordinal}: return "{method.name}";')
        out.append("    default: return nullptr;")
        out.append("    }")
        out.append("  }")
        out.append("")

        params = ", ".join(str(len(method.params)) for method in interface.methods)
        results = ", ".join(str(len(method.results)) for method in interface.methods)
        out.append("  // How many handles each method declares, so a dispatcher can refuse a count that cannot be")
        out.append("  // right before it decodes anything.")
        out.append(f"  static constexpr uint8_t kParamHandles[kMethodCount] = {{{params}}};")
        out.append(f"  static constexpr uint8_t kResultHandles[kMethodCount] = {{{results}}};")
        out.append("")

        for method in interface.methods:
            if method.params:
                emit_handles(out, interface, method, "Params", method.params)
            if method.results:
                emit_handles(out, interface, method, "Results", method.results)

        out.append("};")
        out.append("")

    out.append("} // namespace desktop::rpc")
    return "\n".join(out) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, help="the header to write")
    parser.add_argument("--capnp", default="capnp", help="the host capnp compiler")
    parser.add_argument("--import-path", action="append", default=[], help="passed to capnp compile")
    parser.add_argument("--schema-header", required=True, help="the capnp-generated header to include")
    parser.add_argument("sources", nargs="+", help="the schema files")
    options = parser.parse_args()

    try:
        schema = load_schema_module()

        with request_for(schema, options.capnp, options.import_path, options.sources) as request:
            wanted = {os.path.basename(source) for source in options.sources}

            interfaces = []
            for requested in request.requestedFiles:
                # capnp reports the name as it resolved it, which is relative to whichever import
                # path found it rather than to anything this was given.
                if os.path.basename(requested.filename) in wanted:
                    interfaces += interfaces_in(request, requested.id)

            text = emit(interfaces, options.schema_header)
    except (GenerateError, OSError) as error:
        sys.stderr.write(f"capnpc-desktop: {error}\n")
        return 1

    with open(options.output, "w", encoding="utf-8") as handle:
        handle.write(text)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
