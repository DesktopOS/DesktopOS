#!/usr/bin/env python3
"""Generate the service fuzzer's parameter generators from a Cap'n Proto schema.

Writes <schema>.fuzz.h for each interface in the schema: a function per struct its methods take that
fills a builder with values a desktop::fuzz::Source draws, and a table of the interface's methods,
each building its parameters and reading which handles its results carry. Only the fuzzer
(apps/fuzz) includes it. See fuzzing.md#service-interfaces.

It reads the schema as tools/capnpc-desktop.py does, whose helpers it uses, so the two agree on
which fields are handles, of what kind, and in what order a message carries them."""

from __future__ import annotations

import argparse
import importlib.util
import os
import sys

_SPEC = importlib.util.spec_from_file_location(
    "capnpc_desktop", os.path.join(os.path.dirname(os.path.abspath(__file__)), "capnpc-desktop.py")
)
desktop = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(desktop)

# The annotation naming a channel's interface, looked up by name as capnpc-desktop.py does its own.
SPEAKS_ANNOTATION_NAME = "speaks"

# Cap'n Proto's scalar types, as the C++ type a Source draws them as.
SCALARS = {
    "int8": "int8_t",
    "int16": "int16_t",
    "int32": "int32_t",
    "int64": "int64_t",
    "uint8": "uint8_t",
    "uint16": "uint16_t",
    "uint32": "uint32_t",
    "uint64": "uint64_t",
}
REALS = {"float32": "float", "float64": "double"}

# ObjectType names for each HandleType, or None for a field of any kind.
OBJECT_TYPES = {kind: info[3] for kind, info in desktop.HANDLE_KINDS.items()}


def find_text_annotation(request, name: str) -> int | None:
    """The id of a Text annotation declared in desktop.capnp, or None when nothing references it."""
    for node in request.nodes:
        if node.which() == "annotation" and node.displayName.rsplit(":", 1)[-1] == name:
            if node.annotation.type.which() != "text":
                raise desktop.GenerateError(f"the {name} annotation is not Text")
            return node.id
    return None


class Generator:
    def __init__(self, request):
        self.request = request
        self.by_id = {node.id: node for node in request.nodes}
        self.files = {node.displayName: node.id for node in request.nodes if node.which() == "file"}
        self.handle_id, self.handle_values = desktop.find_annotation(request)
        self.speaks_id = find_text_annotation(request, SPEAKS_ANNOTATION_NAME)
        self.one_way_id = desktop.find_one_way_annotation(request)
        self.out: list[str] = []
        self.serial = 0

    def file_of(self, node_id: int) -> int:
        """The file declaring a node, by its display name, since a method's implicit parameter and
        result structs have no scope."""
        path = self.by_id[node_id].displayName.split(":", 1)[0]
        return self.files[path]

    def cxx_name(self, node_id: int) -> str:
        """The C++ name capnp gives a struct or enum: its scope's names, with a method's implicit
        parameter and result structs named as capnp names them."""
        path = self.by_id[node_id].displayName.split(":", 1)[1]
        parts = []
        for part in path.split("."):
            if "$" in part:
                method, kind = part.split("$", 1)
                part = desktop.capitalise(method) + kind
            parts.append(part)
        return desktop.capnp_scope(self.request, self.file_of(node_id)) + "::".join(parts)

    def handle_of(self, field) -> tuple[str, str | None] | None:
        """The kind a handle field names and the interface it speaks, or None for a field that is no
        handle."""
        if self.handle_id is None:
            return None
        marked = [a for a in field.annotations if a.id == self.handle_id]
        if not marked:
            return None
        kind = self.handle_values.get(marked[0].value.enum, "any")
        speaks = [a for a in field.annotations if self.speaks_id is not None and a.id == self.speaks_id]
        return kind, (speaks[0].value.text if speaks else None)

    def reachable_structs(self, roots: list[int]) -> list[int]:
        """Every struct a parameter struct reaches, other than groups, which are filled in place."""
        found: list[int] = []
        seen: set[int] = set()

        def visit_type(kind) -> None:
            which = kind.which()
            if which == "struct":
                visit(kind.struct.typeId)
            elif which == "list":
                visit_type(kind.list.elementType)

        def visit_fields(node) -> None:
            for field in node.struct.fields:
                if field.which() == "group":
                    visit_fields(self.by_id[field.group.typeId])
                else:
                    visit_type(field.slot.type)

        def visit(node_id: int) -> None:
            if node_id in seen:
                return
            seen.add(node_id)
            node = self.by_id.get(node_id)
            if node is None or node.which() != "struct" or self.generic(node):
                return
            found.append(node_id)
            visit_fields(node)

        for root in roots:
            visit(root)
        return found

    @staticmethod
    def generic(node) -> bool:
        return len(node.parameters) > 0

    def name(self, prefix: str) -> str:
        self.serial += 1
        return f"{prefix}{self.serial}_"

    def value(self, kind, indent: str) -> str | None:
        """An expression drawing a value of a scalar, text, data or enum type, or None for a type
        filled otherwise."""
        which = kind.which()
        if which == "bool":
            return "source.boolean()"
        if which in SCALARS:
            return f"source.integer<{SCALARS[which]}>()"
        if which in REALS:
            return f"source.real<{REALS[which]}>()"
        if which == "text":
            return "source.text()"
        if which == "data":
            return "source.data()"
        if which == "enum":
            node = self.by_id[kind.enum.typeId]
            count = len(node.enum.enumerants)
            return f"static_cast<{self.cxx_name(node.id)}>(source.enumerant({count}))"
        return None

    def fill_list(self, kind, target: str, indent: str) -> None:
        """Fills a list builder `target` already initialized."""
        element = kind.list.elementType
        which = element.which()
        index = self.name("at")
        out = self.out
        out.append(f"{indent}for (unsigned {index} = 0; {index} < {target}.size(); ++{index}) {{")
        drawn = self.value(element, indent)
        if drawn is not None:
            if which in ("text", "data"):
                held = self.name("drawn")
                out.append(f"{indent}  auto {held} = {drawn};")
                out.append(f"{indent}  {target}.set({index}, {self.as_reader(which, held)});")
            else:
                out.append(f"{indent}  {target}.set({index}, {drawn});")
        elif which == "struct" and not self.generic(self.by_id[element.struct.typeId]):
            out.append(f"{indent}  fill{element.struct.typeId:x}({target}[{index}], source, depth + 1);")
        elif which == "list":
            inner = self.name("inner")
            out.append(f"{indent}  auto {inner} = {target}.init({index}, source.count(depth + 1));")
            self.fill_list(element, inner, indent + "  ")
        out.append(f"{indent}}}")

    @staticmethod
    def as_reader(which: str, held: str) -> str:
        if which == "text":
            return f"::capnp::Text::Reader({held}.c_str(), {held}.size())"
        return f"::capnp::Data::Reader({held}.data(), {held}.size())"

    def fill_field(self, field, builder: str, indent: str) -> None:
        out = self.out
        accessor = desktop.capitalise(field.name)
        if field.which() == "group":
            group = self.name("group")
            out.append(f"{indent}{{")
            out.append(f"{indent}  auto {group} = {builder}.init{accessor}();")
            self.fill_fields(self.by_id[field.group.typeId], group, indent + "  ")
            out.append(f"{indent}}}")
            return

        kind = field.slot.type
        which = kind.which()
        handle = self.handle_of(field)
        if handle is not None:
            object_type = OBJECT_TYPES[handle[0]]
            kind_value = f"::desktop::ObjectType::{object_type}" if object_type else "::desktop::ObjectType::kNone"
            speaks = f'"{handle[1]}"' if handle[1] else "nullptr"
            if which == "list":
                markers = self.name("markers")
                index = self.name("at")
                out.append(f"{indent}{{")
                out.append(f"{indent}  auto {markers} = {builder}.init{accessor}(source.count(depth));")
                out.append(f"{indent}  for (unsigned {index} = 0; {index} < {markers}.size(); ++{index}) {{")
                out.append(f"{indent}    {markers}.set({index}, source.handle({kind_value}, {speaks}));")
                out.append(f"{indent}  }}")
                out.append(f"{indent}}}")
            else:
                out.append(f"{indent}{builder}.set{accessor}(source.handle({kind_value}, {speaks}));")
            return

        if which == "void":
            if field.discriminantValue != 0xFFFF:
                out.append(f"{indent}{builder}.set{accessor}();")
            return

        drawn = self.value(kind, indent)
        if drawn is not None:
            if which in ("text", "data"):
                held = self.name("drawn")
                out.append(f"{indent}{{")
                out.append(f"{indent}  auto {held} = {drawn};")
                out.append(f"{indent}  {builder}.set{accessor}({self.as_reader(which, held)});")
                out.append(f"{indent}}}")
            else:
                out.append(f"{indent}{builder}.set{accessor}({drawn});")
            return

        if which == "struct":
            if self.generic(self.by_id[kind.struct.typeId]):
                return
            out.append(f"{indent}if (source.deeper(depth)) {{")
            out.append(f"{indent}  fill{kind.struct.typeId:x}({builder}.init{accessor}(), source, depth + 1);")
            out.append(f"{indent}}}")
            return

        if which == "list":
            element = kind.list.elementType.which()
            if element in ("anyPointer", "interface"):
                return
            target = self.name("list")
            out.append(f"{indent}{{")
            out.append(f"{indent}  auto {target} = {builder}.init{accessor}(source.count(depth));")
            self.fill_list(kind, target, indent + "  ")
            out.append(f"{indent}}}")
        # Interfaces and AnyPointer are left null: no schema here carries either.

    def fill_fields(self, node, builder: str, indent: str) -> None:
        """Every field outside the union, in the order the schema numbers them, so handles are drawn
        in the order a message carries them; then one member of the union, if there is one."""
        members = [field for field in node.struct.fields if field.discriminantValue != 0xFFFF]
        for field in node.struct.fields:
            if field.discriminantValue == 0xFFFF:
                self.fill_field(field, builder, indent)
        if members:
            self.out.append(f"{indent}switch (source.choose({len(members)})) {{")
            for index, field in enumerate(members):
                self.out.append(f"{indent}case {index}:")
                self.fill_field(field, builder, indent + "  ")
                self.out.append(f"{indent}  break;")
            self.out.append(f"{indent}default:")
            self.out.append(f"{indent}  break;")
            self.out.append(f"{indent}}}")

    def emit_struct(self, node_id: int) -> None:
        node = self.by_id[node_id]
        out = self.out
        guard = f"DESKTOP_FUZZ_FILL_{node_id:X}"
        out.append(f"#ifndef {guard}")
        out.append(f"#define {guard}")
        out.append(f"// {node.displayName}")
        out.append(f"inline void fill{node_id:x}({self.cxx_name(node_id)}::Builder builder, Source &source,")
        out.append("                         unsigned depth) {")
        out.append("  (void)builder, (void)source, (void)depth;")
        self.fill_fields(node, "builder", "  ")
        out.append("}")
        out.append("#endif")
        out.append("")

    def declare_struct(self, node_id: int) -> None:
        guard = f"DESKTOP_FUZZ_DECLARED_{node_id:X}"
        self.out.append(f"#ifndef {guard}")
        self.out.append(f"#define {guard}")
        self.out.append(
            f"inline void fill{node_id:x}({self.cxx_name(node_id)}::Builder builder, Source &source, unsigned depth);"
        )
        self.out.append("#endif")

    def emit_results(self, interface: str, method, function: str) -> None:
        """Reads which handles a reply carries, in the order it carries them: the interface each
        speaks, or null."""
        out = self.out
        node = self.by_id.get(method.resultStructType)
        out.append(f"inline void {function}(::capnp::MessageReader &message, std::vector<const char *> &into) {{")
        handles = []
        if node is not None:
            handles = [(field, self.handle_of(field)) for field in node.struct.fields]
            handles = [(field, handle) for field, handle in handles if handle is not None]
        if not handles:
            out.append("  (void)message, (void)into;")
            out.append("}")
            return
        out.append(f"  auto results = message.getRoot<{self.cxx_name(node.id)}>();")
        for field, (_kind, speaks) in handles:
            accessor = desktop.capitalise(field.name)
            named = f'"{speaks}"' if speaks else "nullptr"
            if field.slot.type.which() == "list":
                out.append(f"  for (auto marker : results.get{accessor}()) {{")
                out.append("    if (marker == ::desktop::base::rpc::kHandlePresent) {")
                out.append(f"      into.push_back({named});")
                out.append("    }")
                out.append("  }")
            else:
                out.append(f"  if (results.get{accessor}() == ::desktop::base::rpc::kHandlePresent) {{")
                out.append(f"    into.push_back({named});")
                out.append("  }")
        out.append("}")

    def emit(self, file_ids: list[int], schema_header: str, schema: str) -> str:
        interfaces = [node for node in self.request.nodes if node.which() == "interface" and node.scopeId in file_ids]
        roots = [method.paramStructType for node in interfaces for method in node.interface.methods]
        structs = self.reachable_structs(roots)

        self.out = [
            "// Generated by tools/capnpc-fuzz.py. Do not edit.",
            "//",
            f"// Random parameters for the methods of {schema}'s interfaces, for the service fuzzer",
            "// (fuzzing.md#service-interfaces). Each struct's fill function draws every field from a",
            "// Source, handles in the order a message carries them.",
            "#pragma once",
            "#include <base/rpc/envelope.h>",
            "#include <capnp/message.h>",
            "#include <fuzzsource.h>",
            "#include <vector>",
            "",
            f'#include "{schema_header}"',
            "",
            "namespace desktop::fuzz {",
            "",
        ]
        for node_id in structs:
            self.declare_struct(node_id)
        self.out.append("")
        for node_id in structs:
            self.emit_struct(node_id)

        for node in interfaces:
            name = node.displayName[node.displayNamePrefixLength :]
            cxx = self.cxx_name(node.id)
            entries = []
            for ordinal, method in enumerate(node.interface.methods):
                build = f"build{name}{desktop.capitalise(method.name)}"
                results = f"results{name}{desktop.capitalise(method.name)}"
                params = self.cxx_name(method.paramStructType)
                self.out.append(f"inline void {build}(::capnp::MessageBuilder &message, Source &source) {{")
                if self.by_id[method.paramStructType].struct.fields:
                    self.out.append(f"  fill{method.paramStructType:x}(message.initRoot<{params}>(), source, 0);")
                else:
                    self.out.append(f"  message.initRoot<{params}>();")
                    self.out.append("  (void)source;")
                self.out.append("}")
                self.emit_results(name, method, results)
                one_way = self.one_way_id is not None and any(a.id == self.one_way_id for a in method.annotations)
                entries.append(
                    f'      {{"{method.name}", {ordinal}, {"true" if one_way else "false"}, &{build}, &{results}}},'
                )
            self.out.append("")
            self.out.append(f"// {cxx}")
            self.out.append(f"inline const Interface &{name}Interface() {{")
            self.out.append("  static const Method methods[] = {")
            self.out.extend(entries)
            self.out.append("  };")
            self.out.append(
                f'  static const Interface interface{{"{name}", {node.id:#x}ull, methods, '
                f"sizeof(methods) / sizeof(methods[0])}};"
            )
            self.out.append("  return interface;")
            self.out.append("}")
            self.out.append("")

        self.out.append("} // namespace desktop::fuzz")
        return "\n".join(self.out) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, help="the header to write")
    parser.add_argument("--capnp", default="capnp", help="the host capnp compiler")
    parser.add_argument("--import-path", action="append", default=[], help="passed to capnp compile")
    parser.add_argument("--schema-header", required=True, help="the capnp-generated header to include")
    parser.add_argument("source", help="the schema file")
    options = parser.parse_args()

    try:
        schema = desktop.load_schema_module()
        with desktop.request_for(schema, options.capnp, options.import_path, [options.source]) as request:
            wanted = os.path.basename(options.source)
            files = [
                requested.id for requested in request.requestedFiles if os.path.basename(requested.filename) == wanted
            ]
            text = Generator(request).emit(files, options.schema_header, wanted)
    except (desktop.GenerateError, OSError) as error:
        sys.stderr.write(f"capnpc-fuzz: {error}\n")
        return 1

    with open(options.output, "w", encoding="utf-8") as handle:
        handle.write(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
