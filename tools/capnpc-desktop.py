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

# The method annotation that makes a call fire and forget. Looked up by name for the same reason.
ONE_WAY_ANNOTATION_NAME = "oneWay"

# $Cxx.namespace, declared by capnp's own c++.capnp. Its id is fixed by that file rather than by
# anything here, which is why this one is a constant and the handle annotation's is looked up.
CXX_NAMESPACE_ANNOTATION = 0xB9C6F99EBF805F2C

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
    "system": ("desktop::SystemHandle", "kSystem"),
    "interrupt": ("desktop::InterruptHandle", "kInterrupt"),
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


def find_annotation(request) -> tuple[int | None, dict[int, str]]:
    """The $handle annotation's id, and the names of the HandleType values it takes.

    None when no node in the request declares it, which means no field in this schema is a handle.
    That is an ordinary schema and not a mistake: a class interface can be all data. capnp only puts
    an imported node in the request when something references it, so a schema that imports the
    annotation and never uses it looks exactly the same as one that never imported it -- there is no
    way from here to tell a class with no handles from a schema that forgot the import, and refusing
    both would refuse the wrong one.
    """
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

    return None, {}


def find_one_way_annotation(request) -> int | None:
    """The $oneWay annotation's id, or None when nothing in this schema references it."""
    for node in request.nodes:
        if node.which() != "annotation":
            continue

        if node.displayName.rsplit(":", 1)[-1] != ONE_WAY_ANNOTATION_NAME:
            continue

        if node.annotation.type.which() != "void":
            raise GenerateError(f"the {ONE_WAY_ANNOTATION_NAME} annotation takes a value")

        return node.id

    return None


def returns_nothing(by_id, struct_id: int) -> bool:
    """Whether a method's result struct has no fields, which is what `-> ()` compiles to."""
    node = by_id.get(struct_id)
    return node is None or not list(node.struct.fields)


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
    def __init__(self, ordinal: int, name: str, params: list[Handle], results: list[Handle], one_way: bool = False):
        self.ordinal = ordinal
        self.name = name
        self.params = params
        self.results = results

        # Fire and forget: sent as MessageKind::kOneWay, answered by nothing. See $oneWay in
        # user-include/base/rpc/desktop.capnp.
        self.one_way = one_way


class Interface:
    def __init__(self, name: str, type_id: int, methods: list[Method], scope: str):
        self.name = name
        self.id = type_id
        self.methods = methods

        # Where capnp put its own generated types for this file, which is what the emitted code
        # names to reach a parameter or result struct.
        self.scope = scope


def capnp_scope(request, file_id: int) -> str:
    """The C++ scope capnp generates into: $Cxx.namespace moves it, and otherwise it is the global one."""
    for node in request.nodes:
        if node.id != file_id:
            continue

        for annotation in node.annotations:
            if annotation.id == CXX_NAMESPACE_ANNOTATION:
                return "::" + annotation.value.text.strip(":") + "::"

    return "::"


def interfaces_in(request, file_id: int) -> list[Interface]:
    """Every interface declared at the top level of one requested file."""
    by_id = {node.id: node for node in request.nodes}
    annotation_id, values = find_annotation(request)
    one_way_id = find_one_way_annotation(request)
    scope = capnp_scope(request, file_id)

    found = []
    for node in request.nodes:
        if node.which() != "interface" or node.scopeId != file_id:
            continue

        name = node.displayName[node.displayNamePrefixLength :]

        methods = []
        # A method's ordinal is its index here. codeOrder is the order it was written in, which is
        # allowed to differ once a schema has been rearranged, and is not what goes on the wire.
        for ordinal, method in enumerate(node.interface.methods):
            one_way = one_way_id is not None and any(a.id == one_way_id for a in method.annotations)

            # Refused here rather than left to produce a caller that waits for what cannot arrive.
            if one_way and not returns_nothing(by_id, method.resultStructType):
                raise GenerateError(f"{name}.{method.name} is ${ONE_WAY_ANNOTATION_NAME} and declares results")

            methods.append(
                Method(
                    ordinal,
                    method.name,
                    handles_of(request, by_id, method.paramStructType, annotation_id, values, f"{name}.{method.name}"),
                    handles_of(request, by_id, method.resultStructType, annotation_id, values, f"{name}.{method.name}"),
                    one_way,
                )
            )

        found.append(Interface(name, node.id, methods, scope))

    return found


def emit_handles(out: list[str], interface: Interface, method: Method, which: str, handles: list[Handle]) -> None:
    """The struct that moves one method's handles between the payload's markers and the channel's array."""
    struct = f"{interface.scope}{interface.name}::{capitalise(method.name)}{which}"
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


def claim(
    out: list[str], indent: str, holder: str, message: str, reader: str, struct: str, handles: list[Handle]
) -> None:
    """Take the handles a message carried, or refuse it. Shared by the caller's side and the service's."""
    if handles:
        out.append(f"{indent}auto taken = {holder}.take({reader}->getRoot<{struct}>(),")
        out.append(f"{indent}                          {message}.handles(), {message}.handleCount());")
        out.append(f"{indent}if (taken != ::desktop::base::rpc::HandleError::kValid) {{")
        out.append(f"{indent}  return refuse();")
        out.append(f"{indent}}}")
        out.append("")
        out.append(f"{indent}// Claimed, so the message must stop owning them: its destructor would otherwise close")
        out.append(f"{indent}// handles that are now the caller's.")
        out.append(f"{indent}{message}.releaseHandles();")
    else:
        out.append(f"{indent}// The schema declares none, so any that arrived are a disagreement about the method.")
        out.append(f"{indent}if ({message}.handleCount() != 0) {{")
        out.append(f"{indent}  return refuse();")
        out.append(f"{indent}}}")


def emit_response(out: list[str], interface: Interface, method: Method) -> None:
    if method.one_way:
        return

    name = capitalise(method.name)
    results = f"{interface.scope}{interface.name}::{name}Results"

    out.append(f"  // What a {method.name} call comes back as.")
    out.append("  //")
    out.append("  // Decoding and claiming the handles happen once, where the call resolves, so ok() means the")
    out.append("  // payload read and every handle was of the kind the schema declared. There is no way to")
    out.append("  // forget to check, which is the whole reason this is generated rather than written.")
    out.append(f"  class {name}Response {{")
    out.append("  public:")
    out.append(f"    {name}Response() = default;")
    out.append("")
    out.append("    bool ok() const { return status_ == ::desktop::SystemCallError::kSuccess; }")
    out.append("    ::desktop::SystemCallError status() const { return status_; }")
    out.append("")
    out.append("    // Only when ok(). A call that failed decoded nothing.")
    out.append(f"    {results}::Reader results() const {{ return reader_->getRoot<{results}>(); }}")

    if method.results:
        out.append("")
        out.append("    // Already taken and kind checked, and the caller's to close.")
        out.append(f"    {name}ResultsHandles handles;")

    out.append("")
    out.append("  private:")
    out.append(f"    friend struct {interface.name};")
    out.append("")
    out.append("    ::desktop::base::rpc::Message message_;")
    out.append("    std::unique_ptr<capnp::FlatArrayMessageReader> reader_;")
    out.append("    ::desktop::SystemCallError status_ = ::desktop::SystemCallError::kCanceled;")
    out.append("  };")
    out.append("")

    out.append(f"  static {name}Response make{name}Response(::desktop::base::rpc::Client::Result &&result) {{")
    out.append(f"    {name}Response response;")
    out.append("")
    out.append("    if (!result.ok()) {")
    out.append("      response.status_ = result.status();")
    out.append("      return response;")
    out.append("    }")
    out.append("")
    out.append("    response.message_ = std::move(result.reply());")
    out.append("")
    out.append("    // The message keeps its handles until they are claimed, so every path out of here that")
    out.append("    // does not claim them leaves them to be closed with it.")
    out.append(f"    auto refuse = [&]() -> {name}Response && {{")
    out.append("      response.status_ = ::desktop::SystemCallError::kInvalid;")
    out.append("      return std::move(response);")
    out.append("    };")
    out.append("")
    out.append("    try {")
    out.append("      response.reader_ =")
    out.append("          std::make_unique<capnp::FlatArrayMessageReader>(response.message_.payload());")
    out.append("")
    claim(out, "      ", "response.handles", "response.message_", "response.reader_", results, method.results)
    out.append("    } catch (const kj::Exception &) {")
    out.append("      // A reply that will not decode. The service is not owed anything for it, and the caller")
    out.append("      // is told the call did not answer rather than being handed a reader that throws.")
    out.append("      return refuse();")
    out.append("    }")
    out.append("")
    out.append("    response.status_ = ::desktop::SystemCallError::kSuccess;")
    out.append("    return response;")
    out.append("  }")
    out.append("")


def emit_request(out: list[str], interface: Interface, method: Method) -> None:
    name = capitalise(method.name)
    params = f"{interface.scope}{interface.name}::{name}Params"
    room = max(len(method.params), 1)

    if method.one_way:
        emit_one_way_request(out, interface, method)
        return

    out.append(f"  // Suspends until {method.name} is answered.")
    out.append(f"  class {name}Send {{")
    out.append("  public:")
    out.append(f"    explicit {name}Send(::desktop::base::rpc::Client::Awaiter inner) : inner_(inner) {{}}")
    out.append("")
    out.append("    bool await_ready() const noexcept { return inner_.await_ready(); }")
    out.append("    void await_suspend(std::coroutine_handle<> handle) noexcept { inner_.await_suspend(handle); }")
    out.append(f"    {name}Response await_resume() {{ return make{name}Response(inner_.await_resume()); }}")
    out.append("")
    out.append("  private:")
    out.append("    ::desktop::base::rpc::Client::Awaiter inner_;")
    out.append("  };")
    out.append("")

    out.append(f"  // A {method.name} call being built.")
    out.append("  //")
    out.append("  // It is the parameter builder, rather than holding one, so setting a field is what it looks")
    out.append("  // like in the schema. That is Cap'n Proto's own arrangement for the same reason.")
    out.append(f"  class {name}Request : public {params}::Builder {{")
    out.append("  public:")
    out.append(f"    explicit {name}Request(::desktop::base::rpc::Client &client)")
    out.append(f"        : {name}Request(client, std::make_unique<capnp::MallocMessageBuilder>()) {{}}")

    if method.params:
        out.append("")
        out.append("    // Set these rather than the marker fields; the markers are written when this is sent.")
        out.append(f"    {name}ParamsHandles handles;")

    out.append("")
    out.append(f"    {name}Send send() {{")
    out.append(f"      desktop::Handle carried[{room}] = {{}};")
    out.append("      size_t count = 0;")

    if method.params:
        out.append("      handles.put(*this, carried, count);")

    out.append("")
    # The name a round trip is traced under. Spelled here because this is the only place both
    # halves of it are known at compile time: the transport has the interface and the caller has
    # the method, and neither has the other.
    out.append(
        f"      return {name}Send(client_->call({method.ordinal}, *builder_, carried, count,"
        f' "{interface.name}.{method.name}"));'
    )
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append("    // The builder is a parameter here so that the base can be initialised from it before this")
    out.append("    // takes ownership: a member would not exist yet where the base needs it.")
    out.append(f"    {name}Request(::desktop::base::rpc::Client &client,")
    out.append("                   std::unique_ptr<capnp::MallocMessageBuilder> builder)")
    out.append(f"        : {params}::Builder(builder->initRoot<{params}>()), client_(&client),")
    out.append("          builder_(std::move(builder)) {}")
    out.append("")
    out.append("    ::desktop::base::rpc::Client *client_;")
    out.append("    std::unique_ptr<capnp::MallocMessageBuilder> builder_;")
    out.append("  };")
    out.append("")


def emit_one_way_request(out: list[str], interface: Interface, method: Method) -> None:
    """A $oneWay call: written and let go of. There is no response class because nothing answers."""
    name = capitalise(method.name)
    params = f"{interface.scope}{interface.name}::{name}Params"
    room = max(len(method.params), 1)

    out.append(f"  // A {method.name} call being built. It is $oneWay, so sending it is not a coroutine and")
    out.append("  // there is nothing to wait for: what comes back says whether the message was written, and")
    out.append("  // a full channel means it was dropped.")
    out.append(f"  class {name}Request : public {params}::Builder {{")
    out.append("  public:")
    out.append(f"    explicit {name}Request(::desktop::base::rpc::Client &client)")
    out.append(f"        : {name}Request(client, std::make_unique<capnp::MallocMessageBuilder>()) {{}}")

    if method.params:
        out.append("")
        out.append("    // Set these rather than the marker fields; the markers are written when this is sent.")
        out.append(f"    {name}ParamsHandles handles;")

    out.append("")
    out.append("    ::desktop::SystemCallError send() {")
    out.append(f"      desktop::Handle carried[{room}] = {{}};")
    out.append("      size_t count = 0;")

    if method.params:
        out.append("      handles.put(*this, carried, count);")

    out.append("")
    out.append(f"      return client_->notify({method.ordinal}, *builder_, carried, count);")
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append(f"    {name}Request(::desktop::base::rpc::Client &client,")
    out.append("                   std::unique_ptr<capnp::MallocMessageBuilder> builder)")
    out.append(f"        : {params}::Builder(builder->initRoot<{params}>()), client_(&client),")
    out.append("          builder_(std::move(builder)) {}")
    out.append("")
    out.append("    ::desktop::base::rpc::Client *client_;")
    out.append("    std::unique_ptr<capnp::MallocMessageBuilder> builder_;")
    out.append("  };")
    out.append("")


def emit_one_way_context(out: list[str], interface: Interface, method: Method) -> None:
    """A $oneWay call as the service sees it: the parameters, and nothing to answer with."""
    name = capitalise(method.name)
    scope = f"{interface.scope}{interface.name}"
    params = f"{scope}::{name}Params"

    out.append(f"  // One {method.name} call, as the service sees it. It is $oneWay, so there is no reply(), no")
    out.append("  // fail() and no reply target -- an exception escaping the handler has nowhere to be")
    out.append("  // reported, which is what Handled's empty bind() already means.")
    out.append(f"  class {name}Context {{")
    out.append("  public:")
    out.append(f"    {name}Context(::desktop::base::rpc::Server &server, ::desktop::base::rpc::Message message)")
    out.append("        : message_(std::move(message)) {")
    out.append("      // Nothing is kept of it. A one-way call has no transaction to answer on, so the server is")
    out.append("      // not something this needs to remember.")
    out.append("      (void)server;")
    out.append("    }")
    out.append("")
    out.append(f"    {params}::Reader params() const {{ return reader_->getRoot<{params}>(); }}")

    if method.params:
        out.append("")
        out.append("    // What the caller sent, already taken and kind checked.")
        out.append(f"    {name}ParamsHandles paramHandles;")

    out.append("")
    out.append("    // Builds the reader and claims the parameter handles. A message that does not survive this")
    out.append("    // is dropped rather than refused, there being no transaction to refuse it on.")
    out.append("    ::desktop::SystemCallError decode() {")
    out.append("      auto refuse = [] { return ::desktop::SystemCallError::kInvalid; };")
    out.append("")
    out.append("      try {")
    out.append("        reader_ = std::make_unique<capnp::FlatArrayMessageReader>(message_.payload());")
    out.append("")
    claim(out, "        ", "paramHandles", "message_", "reader_", params, method.params)
    out.append("      } catch (const kj::Exception &) {")
    out.append("        return refuse();")
    out.append("      }")
    out.append("")
    out.append("      return ::desktop::SystemCallError::kSuccess;")
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append("    ::desktop::base::rpc::Message message_;")
    out.append("    std::unique_ptr<capnp::FlatArrayMessageReader> reader_;")
    out.append("  };")
    out.append("")


def emit_context(out: list[str], interface: Interface, method: Method) -> None:
    name = capitalise(method.name)
    scope = f"{interface.scope}{interface.name}"
    params = f"{scope}::{name}Params"
    results = f"{scope}::{name}Results"
    room = max(len(method.results), 1)

    if method.one_way:
        emit_one_way_context(out, interface, method)
        return

    out.append(f"  // One {method.name} call, as the service sees it.")
    out.append(f"  class {name}Context {{")
    out.append("  public:")
    out.append(f"    {name}Context(::desktop::base::rpc::Server &server, ::desktop::base::rpc::Message message)")
    out.append("        : server_(&server), message_(std::move(message)) {}")
    out.append("")
    out.append(f"    {params}::Reader params() const {{ return reader_->getRoot<{params}>(); }}")
    out.append("")
    out.append("    // Built on first use, so a method that only fails never allocates one.")
    out.append(f"    {results}::Builder results() {{")
    out.append("      if (!response_) {")
    out.append("        response_ = std::make_unique<capnp::MallocMessageBuilder>();")
    out.append(f"        response_->initRoot<{results}>();")
    out.append("      }")
    out.append("")
    out.append(f"      return response_->getRoot<{results}>();")
    out.append("    }")

    if method.params:
        out.append("")
        out.append("    // What the caller sent, already taken and kind checked.")
        out.append(f"    {name}ParamsHandles paramHandles;")

    if method.results:
        out.append("")
        out.append("    // What to send back. Set these rather than the marker fields.")
        out.append(f"    {name}ResultsHandles handles;")

    out.append("")
    out.append("    ::desktop::SystemCallError reply() {")
    out.append("      auto built = results();")
    out.append(f"      desktop::Handle carried[{room}] = {{}};")
    out.append("      size_t count = 0;")

    if method.results:
        out.append("      handles.put(built, carried, count);")
    else:
        out.append("      (void)built;")

    out.append("")
    out.append("      return server_->reply(message_.header(), *response_, carried, count);")
    out.append("    }")
    out.append("")
    out.append("    ::desktop::SystemCallError fail(::desktop::SystemCallError status) {")
    out.append("      return server_->fail(message_.header(), status);")
    out.append("    }")
    out.append("")
    out.append("    // Where an exception escaping the handler is answered. See Handled.")
    out.append("    ::desktop::base::rpc::ReplyTarget replyTarget() const {")
    out.append("      return {server_, message_.header().txid, message_.header().ordinal};")
    out.append("    }")
    out.append("")
    out.append("    // Builds the reader and claims the parameter handles. Anything wrong here is the caller's")
    out.append("    // doing, and the dispatcher answers it before the service is asked anything.")
    out.append("    ::desktop::SystemCallError decode() {")
    out.append("      auto refuse = [] { return ::desktop::SystemCallError::kInvalid; };")
    out.append("")
    out.append("      try {")
    out.append("        reader_ = std::make_unique<capnp::FlatArrayMessageReader>(message_.payload());")
    out.append("")
    claim(out, "        ", "paramHandles", "message_", "reader_", params, method.params)
    out.append("      } catch (const kj::Exception &) {")
    out.append("        return refuse();")
    out.append("      }")
    out.append("")
    out.append("      return ::desktop::SystemCallError::kSuccess;")
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append("    ::desktop::base::rpc::Server *server_;")
    out.append("    ::desktop::base::rpc::Message message_;")
    out.append("    std::unique_ptr<capnp::FlatArrayMessageReader> reader_;")
    out.append("    std::unique_ptr<capnp::MallocMessageBuilder> response_;")
    out.append("  };")
    out.append("")


def emit_client(out: list[str], interface: Interface) -> None:
    out.append("  // The caller's side. One request builder per method, and nothing that takes an ordinal.")
    out.append("  class Client {")
    out.append("  public:")
    out.append("    explicit Client(::desktop::base::rpc::Client &transport) : transport_(&transport) {}")
    out.append("")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append(f"    {name}Request {method.name}Request() {{ return {name}Request(*transport_); }}")

    out.append("")
    out.append("  private:")
    out.append("    ::desktop::base::rpc::Client *transport_;")
    out.append("  };")
    out.append("")


def emit_service(out: list[str], interface: Interface) -> None:
    out.append("  // The service's side. Override what this one answers; the rest say so honestly.")
    out.append("  class Service {")
    out.append("  public:")
    out.append("    virtual ~Service() = default;")
    out.append("")
    out.append("    // Named again here so an override can spell them plainly. Looking up a name in a base")
    out.append("    // class does not look into the scope that base was declared in, so a class deriving from")
    out.append("    // this one would otherwise have to qualify every parameter it takes.")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append(f"    using {name}Context = {interface.name}::{name}Context;")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append("")
        out.append(f"    virtual ::desktop::base::rpc::Handled {method.name}({name}Context context) {{")

        if method.one_way:
            out.append("      // Nowhere to say it was not implemented, so it is dropped. That is what $oneWay means.")
            out.append("      (void)context;")
        else:
            out.append("      context.fail(::desktop::SystemCallError::kNotFound);")

        out.append("      co_return;")
        out.append("    }")

    out.append("  };")
    out.append("")


def emit_server(out: list[str], interface: Interface) -> None:
    out.append("  // Reads the channel and routes each call to the service. The interface identifier is this")
    out.append("  // one's, so a channel speaking something else is refused by the transport before it arrives.")
    out.append("  class Server {")
    out.append("  public:")
    out.append("    Server(::desktop::base::Executor &executor, ::desktop::ChannelHandle channel,")
    out.append("           Service &service)")
    out.append("        : transport_(executor, channel, kInterfaceId, &dispatch, &service) {}")
    out.append("")
    out.append("    void start() { transport_.start(); }")
    out.append("    void stop() { transport_.stop(); }")
    out.append("")
    out.append("    // Whether the loop has ended, which is what makes destroying this safe.")
    out.append("    // Having asked it to stop is not the same as it having stopped; only this")
    out.append("    // says the second. See base/rpc/server.h.")
    out.append("    bool finished() const { return transport_.finished(); }")
    out.append("")
    out.append("    // Told when the loop ends rather than asked afterwards, for a service whose")
    out.append("    // work is driven by its callers and so has nothing to ask from. See")
    out.append("    // base/rpc/server.h; it must not destroy this server.")
    out.append("    void onEnded(::desktop::base::rpc::Server::Ended ended, void *state) {")
    out.append("      transport_.onEnded(ended, state);")
    out.append("    }")
    out.append("")
    out.append("    // The transport underneath, which is what a context's reply target names. A")
    out.append("    // service that keeps something per caller matches the two against each other.")
    out.append("    const ::desktop::base::rpc::Server &transport() const { return transport_; }")
    out.append("")
    out.append("  private:")
    out.append("    // Not a coroutine: it builds a context and hands it to one.")
    out.append("    static ::desktop::base::rpc::Handled dispatch(::desktop::base::rpc::Server &server,")
    out.append("                                                  ::desktop::base::rpc::Message message,")
    out.append("                                                  void *state) {")
    out.append("      auto &service = *static_cast<Service *>(state);")
    out.append("")
    out.append("      // Read before the message is moved out from under it.")
    out.append("      auto header = message.header();")
    out.append("")
    out.append("      switch (header.ordinal) {")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append(f"      case {method.ordinal}: {{")
        out.append(f"        {name}Context context(server, std::move(message));")
        out.append("        if (auto error = context.decode(); error != ::desktop::SystemCallError::kSuccess) {")

        if method.one_way:
            out.append("          // No transaction to answer on, so a message this malformed is dropped.")
            out.append("          (void)error;")
        else:
            out.append("          context.fail(error);")

        out.append("          return {};")
        out.append("        }")
        out.append("")
        out.append(f"        return service.{method.name}(std::move(context));")
        out.append("      }")
        out.append("")

    out.append("      default:")
    out.append("        // An ordinal this build does not have. Its handles are still this process's to close.")
    out.append("        message.closeHandles();")
    out.append("")
    out.append("        // Only a call is owed an answer. A one-way message carries no transaction, so a reply")
    out.append("        // to it would be one the far end refuses on arrival.")
    out.append("        if (header.kind == ::desktop::base::rpc::MessageKind::kCall) {")
    out.append("          server.fail(header, ::desktop::SystemCallError::kNotFound);")
    out.append("        }")
    out.append("")
    out.append("        return {};")
    out.append("      }")
    out.append("    }")
    out.append("")
    out.append("    ::desktop::base::rpc::Server transport_;")
    out.append("  };")
    out.append("")


def emit(interfaces: list[Interface], schema_header: str) -> str:
    out = [
        "// Generated by tools/capnpc-desktop.py. Do not edit.",
        "//",
        "// The typed surface of an interface: a request builder and a response per method on the",
        "// caller's side, a context and a virtual per method on the service's, and the ordinals and",
        "// handle marshalling underneath both.",
        "//",
        "// The handles a method declares travel in the channel's handle array with only a marker left",
        "// in the payload, and are claimed and kind checked here rather than by whoever calls.",
        "#pragma once",
        "#include <base/executor.h>",
        "#include <base/rpc/client.h>",
        "#include <base/rpc/envelope.h>",
        "#include <base/rpc/message.h>",
        "#include <base/rpc/server.h>",
        "#include <base/system/handle.h>",
        "#include <capnp/message.h>",
        "#include <capnp/serialize.h>",
        "#include <coroutine>",
        "#include <memory>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <utility>",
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

        for method in interface.methods:
            if method.params:
                emit_handles(out, interface, method, "Params", method.params)
            if method.results:
                emit_handles(out, interface, method, "Results", method.results)

        for method in interface.methods:
            emit_response(out, interface, method)
            emit_request(out, interface, method)
            emit_context(out, interface, method)

        emit_client(out, interface)
        emit_service(out, interface)
        emit_server(out, interface)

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
