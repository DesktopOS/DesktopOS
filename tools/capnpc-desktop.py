#!/usr/bin/env python3
"""Generate DesktopOS RPC metadata from a Cap'n Proto CodeGeneratorRequest.
Run capnp compile and write interface IDs, method ordinals and typed handle
transfer helpers to --output. Handle fields contain presence markers; actual
handles travel beside the payload. See user-include/base/rpc/envelope.h.
With --describe, write instead a JSON description of every interface, struct
and enum, which tools/rpc_messages.py decodes traced messages with."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys

# The schema declaring the annotation, and its name. Looked up by name rather than hardcoded by ID, so regenerating
# desktop.capnp's ID does not silently stop handle fields from being recognized.
ANNOTATION_NAME = "handle"

# The method annotation marking a call fire-and-forget, also looked up by name.
ONE_WAY_ANNOTATION_NAME = "oneWay"

# The method or interface annotation marking payloads secret, also looked up by name.
SECRET_ANNOTATION_NAME = "secret"

# $Cxx.namespace, declared by capnp's own c++.capnp. Its ID is fixed by that file, so it is a constant, unlike the
# handle annotation's.
CXX_NAMESPACE_ANNOTATION = 0xB9C6F99EBF805F2C

# What each HandleType enumerant means here: the typed handle the channel carries, the owning wrapper a generated field
# holds it in, the header declaring that wrapper, and the kind a receiver checks an arriving handle against. `any` is
# checked against nothing, for a field that passes handles along without using them.
HANDLE_KINDS = {
    "any": ("desktop::Handle", "OwnedHandle", "base/object.h", None),
    "addressSpace": ("desktop::AddressSpaceHandle", "AddressSpace", "base/vmar.h", "kAddressSpace"),
    "channel": ("desktop::ChannelHandle", "Channel", "base/channel.h", "kChannel"),
    "pageset": ("desktop::PagesetHandle", "Pageset", "base/pageset.h", "kPageset"),
    "port": ("desktop::PortHandle", "Port", "base/port.h", "kPort"),
    "process": ("desktop::ProcessHandle", "Process", "base/process.h", "kProcess"),
    "thread": ("desktop::ThreadHandle", "Thread", "base/thread.h", "kThread"),
    "timer": ("desktop::TimerHandle", "Timer", "base/timer.h", "kTimer"),
    "vmar": ("desktop::VmarHandle", "Vmar", "base/vmar.h", "kVmar"),
    "system": ("desktop::SystemHandle", "System", "base/system.h", "kSystem"),
    "interrupt": ("desktop::InterruptHandle", "Interrupt", "base/interrupt.h", "kInterrupt"),
    "event": ("desktop::EventHandle", "Event", "base/event.h", "kEvent"),
    "suspend": ("desktop::SuspendHandle", "Suspension", "base/suspend.h", "kSuspend"),
    "device": ("desktop::DeviceHandle", "Device", "base/device.h", "kDevice"),
    "exception": ("desktop::ExceptionHandle", "Exception", "base/exception.h", "kException"),
}

# Names the generated handle structs use for their own members, which a handle field cannot share.
RESERVED_FIELD_NAMES = {"kCount", "count", "put", "take", "release"}

LINE_LENGTH = 120


class GenerateError(Exception):
    """Something in the schema this cannot express. Carries what and why."""


def load_schema_module():
    """pycapnp's own schema.capnp, the schema a CodeGeneratorRequest is written in."""
    try:
        import capnp
    except ImportError as error:
        raise GenerateError(
            "pycapnp is not installed. It is what reads capnp's own CodeGeneratorRequest:\n"
            "    python3 -m venv .venv && .venv/bin/pip install pycapnp"
        ) from error

    capnp.remove_import_hook()
    package = os.path.dirname(capnp.__file__)

    # schema.capnp imports "/capnp/c++.capnp", so imports resolve against the directory containing the package, not the
    # package itself.
    return capnp.load(os.path.join(package, "schema.capnp"), imports=[os.path.dirname(package)])


def request_for(schema, capnp_tool: str, import_paths: list[str], sources: list[str]):
    """Runs capnp compile and reads back the request it would give a plugin."""
    command = [capnp_tool, "compile", "-o-"]
    for path in import_paths:
        command += ["--import-path=" + path]
    command += sources

    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0:
        raise GenerateError("capnp compile failed:\n" + result.stderr.decode(errors="replace").rstrip())

    # A context manager, since pycapnp's reader owns the buffer the message is read from. The default traversal limit is
    # for untrusted input; this comes from a compiler just run, and large schemas exceed it.
    return schema.CodeGeneratorRequest.from_bytes(result.stdout, traversal_limit_in_words=2**30)


def enumerant_names(request, node_id: int) -> dict[int, str]:
    """Maps value to name for an enum node, so an annotation's number can be read as written."""
    for node in request.nodes:
        if node.id == node_id and node.which() == "enum":
            return {index: enumerant.name for index, enumerant in enumerate(node.enum.enumerants)}

    raise GenerateError(f"the schema has no enum with id {node_id:#x}")


def find_annotation(request) -> tuple[int | None, dict[int, str]]:
    """The $handle annotation's ID, and the names of its HandleType values.

    None if no node in the request declares it, meaning no field in this schema is a handle. That is a normal schema,
    not an error: a class interface can be all data. capnp only includes an imported node in the request when something
    references it, so a schema importing the annotation without using it is indistinguishable from one that never
    imported it, and refusing both would refuse the wrong one.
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


def find_void_annotation(request, name: str) -> int | None:
    """The id of a Void annotation declared in desktop.capnp, or None when nothing in this schema references it."""
    for node in request.nodes:
        if node.which() != "annotation":
            continue

        if node.displayName.rsplit(":", 1)[-1] != name:
            continue

        if node.annotation.type.which() != "void":
            raise GenerateError(f"the {name} annotation takes a value")

        return node.id

    return None


def find_one_way_annotation(request) -> int | None:
    """The $oneWay annotation's id, or None when nothing in this schema references it."""
    return find_void_annotation(request, ONE_WAY_ANNOTATION_NAME)


def returns_nothing(by_id, struct_id: int) -> bool:
    """Whether a method's result struct has no fields, which `-> ()` compiles to."""
    node = by_id.get(struct_id)
    return node is None or not list(node.struct.fields)


def capitalise(name: str) -> str:
    """A field's capnp accessor suffix: `channel` is accessed through getChannel and setChannel."""
    return name[:1].upper() + name[1:]


class Handle:
    """One handle-carrying field of a method's parameters or results: a UInt32, or a List(UInt32) of them."""

    def __init__(self, field_name: str, kind: str, is_list: bool = False):
        self.name = field_name
        self.kind = kind
        self.is_list = is_list
        self.type, owner, self.header, self.object_type = HANDLE_KINDS[kind]
        self.owner = f"::desktop::base::{owner}"
        carried = f"::desktop::base::rpc::Carried<{self.owner}>"
        self.field_type = f"std::vector<{carried}>" if is_list else carried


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

        slot = field.slot.type if field.which() == "slot" else None
        is_list = slot is not None and slot.which() == "list" and slot.list.elementType.which() == "uint32"
        if slot is None or (slot.which() != "uint32" and not is_list):
            raise GenerateError(
                f"{where}.{field.name} is marked as a handle but is a "
                f"{slot.which() if slot is not None else 'group'} rather than a UInt32 or List(UInt32)"
            )

        value = marked[0].value
        if value.which() != "enum":
            raise GenerateError(f"{where}.{field.name} has a handle annotation that is not a HandleType")

        kind = values.get(value.enum)
        if kind not in HANDLE_KINDS:
            raise GenerateError(f"{where}.{field.name} names handle kind {kind!r}, which this does not know")

        if field.name in RESERVED_FIELD_NAMES:
            raise GenerateError(f"{where}.{field.name} is a handle field named like a member of its handle struct")

        found.append(Handle(field.name, kind, is_list))

    return found


class Method:
    def __init__(
        self,
        ordinal: int,
        name: str,
        params: list[Handle],
        results: list[Handle],
        one_way: bool = False,
        secret: bool = False,
    ):
        self.ordinal = ordinal
        self.name = name
        self.params = params
        self.results = results

        # Fire-and-forget: sent as MessageKind::kOneWay, with no reply. See $oneWay in
        # user-include/base/rpc/desktop.capnp.
        self.one_way = one_way

        # Calls and replies are marked MessageFlags::kSecret, so a trace leaves their payloads out. See $secret.
        self.secret = secret

    def trace_arguments(self, interface: Interface) -> str:
        """The name a message is traced under, and its flags when it has any, as the last arguments of a send."""
        named = f'"{interface.name}.{self.name}"'
        return f"{named}, ::desktop::base::rpc::MessageFlags::kSecret" if self.secret else named


class Interface:
    def __init__(self, name: str, type_id: int, methods: list[Method], scope: str):
        self.name = name
        self.id = type_id
        self.methods = methods

        # Where capnp put its generated types for this file, which the emitted code uses to reach parameter and result
        # structs.
        self.scope = scope


def capnp_scope(request, file_id: int) -> str:
    """The C++ scope capnp generates into: $Cxx.namespace if set, otherwise global."""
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
    secret_id = find_void_annotation(request, SECRET_ANNOTATION_NAME)
    scope = capnp_scope(request, file_id)

    found = []
    for node in request.nodes:
        if node.which() != "interface" or node.scopeId != file_id:
            continue

        name = node.displayName[node.displayNamePrefixLength :]
        all_secret = secret_id is not None and any(a.id == secret_id for a in node.annotations)

        methods = []
        # A method's ordinal is its index here. codeOrder is the order it was written in, which may differ after a
        # schema is rearranged and is not what goes on the wire.
        for ordinal, method in enumerate(node.interface.methods):
            one_way = one_way_id is not None and any(a.id == one_way_id for a in method.annotations)

            # Rejected here rather than generating a caller that waits for a reply that cannot arrive.
            if one_way and not returns_nothing(by_id, method.resultStructType):
                raise GenerateError(f"{name}.{method.name} is ${ONE_WAY_ANNOTATION_NAME} and declares results")

            methods.append(
                Method(
                    ordinal,
                    method.name,
                    handles_of(request, by_id, method.paramStructType, annotation_id, values, f"{name}.{method.name}"),
                    handles_of(request, by_id, method.resultStructType, annotation_id, values, f"{name}.{method.name}"),
                    one_way,
                    all_secret or (secret_id is not None and any(a.id == secret_id for a in method.annotations)),
                )
            )

        found.append(Interface(name, node.id, methods, scope))

    return found


def has_lists(handles: list[Handle]) -> bool:
    """Whether a message's handle count is known only when it is sent."""
    return any(handle.is_list for handle in handles)


def emit_carried(out: list[str], indent: str, which: str, handles: list[Handle]) -> str:
    """Declares the array a message's handles are gathered into before the write, and returns its name. A fixed array
    when the schema fixes the count, and otherwise one sized when sent: a list may hold more than a message can carry,
    which the write then refuses, leaving the handles where they were."""
    if has_lists(handles):
        out.append(f"{indent}std::vector<desktop::Handle> carried({which}.count());")
        return "carried.data()"

    out.append(f"{indent}desktop::Handle carried[{max(len(handles), 1)}] = {{}};")
    return "carried"


def emit_handles(out: list[str], interface: Interface, method: Method, which: str, handles: list[Handle]) -> None:
    """The struct that moves one method's handles between the payload's markers and the channel's handle array.

    Its own locals and parameters end in an underscore, which a Cap'n Proto field name cannot, so no field shadows
    them."""
    struct = f"{interface.scope}{interface.name}::{capitalise(method.name)}{which}"
    name = f"{capitalise(method.name)}{which}Handles"
    scalars = [handle for handle in handles if not handle.is_list]
    lists = [handle for handle in handles if handle.is_list]

    out.append(
        f"  // The handles {method.name}'s {which.lower()} carry, in the order the schema declares them, a list's"
    )
    out.append("  // in its order. Each field owns its handles; see base/rpc/carried.h.")
    out.append(f"  struct {name} {{")
    if lists:
        out.append("    // How many handles put() appends, which the lists decide.")
        terms = " + ".join(([str(len(scalars))] if scalars else []) + [f"{handle.name}.size()" for handle in lists])
        out.append(f"    size_t count() const {{ return {terms}; }}")
    else:
        out.append(f"    static constexpr size_t kCount = {len(handles)};")
        out.append("    static constexpr size_t count() { return kCount; }")
    out.append("")

    for handle in handles:
        out.append(f"    {handle.field_type} {handle.name};")

    out.append("")
    out.append("    // Writes each field's marker and appends its handles to `handles_`, which must have room for")
    out.append("    // count() more. `count_` advances by the number appended. The fields keep their handles until")
    out.append("    // release().")
    out.append(f"    void put({struct}::Builder builder_, desktop::Handle *handles_, size_t &count_) const {{")

    for handle in handles:
        if handle.is_list:
            out.append("      {")
            size = f"static_cast<unsigned>({handle.name}.size())"
            out.append(f"        auto markers_ = builder_.init{capitalise(handle.name)}({size});")
            out.append("        for (unsigned at_ = 0; at_ < markers_.size(); ++at_) {")
            out.append(f"          if ({handle.name}[at_].valid()) {{")
            out.append("            markers_.set(at_, ::desktop::base::rpc::kHandlePresent);")
            out.append(f"            handles_[count_++] = {handle.name}[at_].handle();")
            out.append("          } else {")
            out.append("            markers_.set(at_, ::desktop::base::rpc::kHandleAbsent);")
            out.append("          }")
            out.append("        }")
            out.append("      }")
            continue

        out.append(f"      if ({handle.name}.valid()) {{")
        out.append(f"        builder_.set{capitalise(handle.name)}(::desktop::base::rpc::kHandlePresent);")
        out.append(f"        handles_[count_++] = {handle.name}.handle();")
        out.append("      } else {")
        out.append(f"        builder_.set{capitalise(handle.name)}(::desktop::base::rpc::kHandleAbsent);")
        out.append("      }")

    out.append("    }")
    out.append("")

    out.append("    // Gives up every field's handle without closing it, once a channel write has transferred")
    out.append("    // them.")
    out.append("    void release() {")
    for handle in handles:
        if handle.is_list:
            out.append(f"      for (auto &held_ : {handle.name}) {{")
            out.append("        held_.release();")
            out.append("      }")
        else:
            out.append(f"      {handle.name}.release();")
    out.append("    }")
    out.append("")

    out.append("    // Reads the markers, takes one handle per claim in declaration order, and checks each")
    out.append("    // against the kind the schema declares. Nothing is filled in unless every check passes.")
    out.append(f"    ::desktop::base::rpc::HandleError take({struct}::Reader reader_,")
    out.append("                                           const desktop::HandleInfo *delivered_, size_t count_) {")
    out.append("      using ::desktop::base::rpc::HandleError;")
    out.append("      size_t next_ = 0;")

    def check_kind(indent: str, handle: Handle) -> None:
        if handle.object_type is None:
            return
        out.append(f"{indent}if (info_.type != desktop::ObjectType::{handle.object_type}) {{")
        out.append(f"{indent}  return HandleError::kWrongType;")
        out.append(f"{indent}}}")

    for handle in handles:
        out.append("")
        if handle.is_list:
            out.append(f"      std::vector<{handle.type}> {handle.name}Taken_;")
            out.append(f"      for (auto marker_ : reader_.get{capitalise(handle.name)}()) {{")
            out.append("        if (marker_ == ::desktop::base::rpc::kHandlePresent) {")
            out.append("          if (next_ >= count_) {")
            out.append("            return HandleError::kMissing;")
            out.append("          }")
            out.append("          const auto &info_ = delivered_[next_++];")
            check_kind("          ", handle)
            out.append(f"          {handle.name}Taken_.emplace_back(static_cast<uint64_t>(info_.handle));")
            out.append("        } else if (marker_ == ::desktop::base::rpc::kHandleAbsent) {")
            out.append(f"          {handle.name}Taken_.emplace_back();")
            out.append("        } else {")
            out.append("          return HandleError::kMarker;")
            out.append("        }")
            out.append("      }")
            continue

        out.append(f"      {handle.type} {handle.name}Taken_;")
        out.append(f"      auto {handle.name}Marker_ = reader_.get{capitalise(handle.name)}();")
        out.append(f"      if ({handle.name}Marker_ == ::desktop::base::rpc::kHandlePresent) {{")
        out.append("        if (next_ >= count_) {")
        out.append("          return HandleError::kMissing;")
        out.append("        }")
        out.append("        const auto &info_ = delivered_[next_++];")
        check_kind("        ", handle)
        out.append(f"        {handle.name}Taken_ = {handle.type}(static_cast<uint64_t>(info_.handle));")
        out.append(f"      }} else if ({handle.name}Marker_ != ::desktop::base::rpc::kHandleAbsent) {{")
        out.append("        return HandleError::kMarker;")
        out.append("      }")

    out.append("")
    out.append("      // Unclaimed handles mean the two sides disagree about the method, and accepting them")
    out.append("      // would leak handles nothing closes.")
    out.append("      if (next_ != count_) {")
    out.append("        return HandleError::kSurplus;")
    out.append("      }")
    out.append("")

    if lists:
        out.append("      // Room for every list first, so nothing can fail once the fields start owning handles.")
        for handle in lists:
            out.append(f"      {handle.name}.clear();")
            out.append(f"      {handle.name}.reserve({handle.name}Taken_.size());")
        out.append("")

    out.append("      // Owned only now, since the message closes every handle it carried when this fails.")
    for handle in handles:
        if handle.is_list:
            out.append(f"      for (auto taken_ : {handle.name}Taken_) {{")
            out.append(f"        {handle.name}.emplace_back({handle.owner}(taken_));")
            out.append("      }")
        else:
            out.append(f"      {handle.name} = {handle.owner}({handle.name}Taken_);")

    out.append("      return HandleError::kValid;")
    out.append("    }")
    out.append("  };")
    out.append("")


def claim(
    out: list[str], indent: str, holder: str, message: str, reader: str, struct: str, handles: list[Handle]
) -> None:
    """Claims the handles a message carried, or refuses it. Shared by the caller's and service's sides."""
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
    out.append("  // Decoding and claiming handles happen once, when the call resolves, so ok() means the")
    out.append("  // payload decoded and every handle had the declared kind. Generating this means the")
    out.append("  // check cannot be forgotten.")
    out.append(f"  class {name}Response {{")
    out.append("  public:")
    out.append(f"    {name}Response() = default;")
    out.append("")
    out.append("    bool ok() const { return status_ == ::desktop::SystemCallError::kSuccess; }")
    out.append("    ::desktop::SystemCallError status() const { return status_; }")
    out.append("")
    out.append("    // Only valid when ok(); a failed call decoded nothing.")
    out.append(f"    {results}::Reader results() const {{ return reader_->getRoot<{results}>(); }}")

    if method.results:
        out.append("")
        out.append("    // Already claimed and kind-checked. They close with the response unless moved out.")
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
    out.append("    // The message owns its handles until they are claimed, so any path that does not claim")
    out.append("    // them closes them with the message.")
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
    out.append("      // A reply that fails to decode. The caller is told the call failed rather than being")
    out.append("      // given a reader that throws.")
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

    if method.one_way:
        emit_one_way_request(out, interface, method)
        return

    out.append(f"  // Suspends until {method.name} is answered, or, from a blocking client, holds the answer.")
    out.append(f"  class {name}Send {{")
    out.append("  public:")
    out.append(f"    explicit {name}Send(::desktop::base::rpc::Client::Awaiter inner) : inner_(std::move(inner)) {{}}")
    out.append("")
    out.append("    // Whether the call was written, which also says whether the request still owns its handles.")
    out.append("    bool sent() const noexcept { return inner_.sent(); }")
    out.append("")
    out.append("    bool await_ready() const noexcept { return inner_.await_ready(); }")
    out.append("    void await_suspend(std::coroutine_handle<> handle) noexcept { inner_.await_suspend(handle); }")
    out.append(f"    {name}Response await_resume() {{ return make{name}Response(inner_.await_resume()); }}")
    out.append("")
    out.append("    // The answer from a blocking client, without a coroutine. See base::rpc::Client.")
    out.append(f"    {name}Response wait() {{ return make{name}Response(inner_.wait()); }}")
    out.append("")
    out.append("  private:")
    out.append("    ::desktop::base::rpc::Client::Awaiter inner_;")
    out.append("  };")
    out.append("")

    out.append(f"  // A {method.name} call being built.")
    out.append("  //")
    out.append("  // It is the parameter builder rather than holding one, so fields are set as the schema")
    out.append("  // names them, as in Cap'n Proto's own generated code.")
    out.append(f"  class {name}Request : public {params}::Builder {{")
    out.append("  public:")
    out.append(f"    explicit {name}Request(::desktop::base::rpc::Client &client)")
    out.append(f"        : {name}Request(client, std::make_unique<::desktop::base::rpc::Builder>()) {{}}")

    if method.params:
        out.append("")
        out.append("    // Set these rather than the marker fields; the markers are written when this is sent. A")
        out.append("    // written call gives the handles away; after a failed write they are still here, and")
        out.append("    // close with the request.")
        out.append(f"    {name}ParamsHandles handles;")

    out.append("")
    out.append(f"    {name}Send send() {{")
    carried = emit_carried(out, "      ", "handles", method.params)
    out.append("      size_t count = 0;")

    if method.params:
        out.append(f"      handles.put(*this, {carried}, count);")

    out.append("")
    # The name a round trip is traced under, written here since this is the only place both halves are known at compile
    # time: the transport knows the interface and the caller knows the method.
    out.append(
        f"      auto inner = client_->call({method.ordinal}, *builder_, {carried}, count,"
        f" {method.trace_arguments(interface)});"
    )

    if method.params:
        out.append("      if (inner.sent()) {")
        out.append("        handles.release();")
        out.append("      }")

    out.append("")
    out.append(f"      return {name}Send(std::move(inner));")
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append("    // The builder is a parameter so the base can be initialized from it before this takes")
    out.append("    // ownership; a member would not yet exist when the base needs it.")
    out.append(f"    {name}Request(::desktop::base::rpc::Client &client,")
    out.append("                   std::unique_ptr<::desktop::base::rpc::Builder> builder)")
    out.append(f"        : {params}::Builder(builder->initRoot<{params}>()), client_(&client),")
    out.append("          builder_(std::move(builder)) {}")
    out.append("")
    out.append("    ::desktop::base::rpc::Client *client_;")
    out.append("    std::unique_ptr<::desktop::base::rpc::Builder> builder_;")
    out.append("  };")
    out.append("")


def emit_one_way_request(out: list[str], interface: Interface, method: Method) -> None:
    """A $oneWay call: written and forgotten. There is no response class, since nothing replies."""
    name = capitalise(method.name)
    params = f"{interface.scope}{interface.name}::{name}Params"

    out.append(f"  // A {method.name} call being built. It is $oneWay, so sending is synchronous with nothing to")
    out.append("  // wait for: the result says whether the message was written. A full channel keeps it up to")
    out.append("  // the outbox's limits, past which it is dropped.")
    out.append(f"  class {name}Request : public {params}::Builder {{")
    out.append("  public:")
    out.append(f"    explicit {name}Request(::desktop::base::rpc::Client &client)")
    out.append(f"        : {name}Request(client, std::make_unique<::desktop::base::rpc::Builder>()) {{}}")

    if method.params:
        out.append("")
        out.append("    // Set these rather than the marker fields; the markers are written when this is sent. A")
        out.append("    // written message gives the handles away; after a failed write they are still here, and")
        out.append("    // close with the request.")
        out.append(f"    {name}ParamsHandles handles;")

    out.append("")
    out.append("    ::desktop::SystemCallError send() {")
    carried = emit_carried(out, "      ", "handles", method.params)
    out.append("      size_t count = 0;")

    if method.params:
        out.append(f"      handles.put(*this, {carried}, count);")

    out.append("")
    out.append(
        f"      auto status = client_->notify({method.ordinal}, *builder_, {carried}, count,"
        f" {method.trace_arguments(interface)});"
    )

    if method.params:
        out.append("      if (status == ::desktop::SystemCallError::kSuccess) {")
        out.append("        handles.release();")
        out.append("      }")

    out.append("")
    out.append("      return status;")
    out.append("    }")
    out.append("")
    out.append("  private:")
    out.append(f"    {name}Request(::desktop::base::rpc::Client &client,")
    out.append("                   std::unique_ptr<::desktop::base::rpc::Builder> builder)")
    out.append(f"        : {params}::Builder(builder->initRoot<{params}>()), client_(&client),")
    out.append("          builder_(std::move(builder)) {}")
    out.append("")
    out.append("    ::desktop::base::rpc::Client *client_;")
    out.append("    std::unique_ptr<::desktop::base::rpc::Builder> builder_;")
    out.append("  };")
    out.append("")


def emit_one_way_context(out: list[str], interface: Interface, method: Method) -> None:
    """A $oneWay call as the service sees it: the parameters, with no way to reply."""
    name = capitalise(method.name)
    scope = f"{interface.scope}{interface.name}"
    params = f"{scope}::{name}Params"

    out.append(f"  // One {method.name} call, as the service sees it. It is $oneWay, so there is no reply(),")
    out.append("  // fail() or reply target; an exception escaping the handler cannot be reported, as")
    out.append("  // Handled's empty bind() reflects.")
    out.append(f"  class {name}Context {{")
    out.append("  public:")
    out.append(f"    {name}Context(::desktop::base::rpc::Server &server, ::desktop::base::rpc::Message message)")
    out.append("        : message_(std::move(message)) {")
    out.append("      // Not stored: a one-way call has no transaction to answer, so the server is not needed.")
    out.append("      (void)server;")
    out.append("    }")
    out.append("")
    out.append(f"    {params}::Reader params() const {{ return reader_->getRoot<{params}>(); }}")

    if method.params:
        out.append("")
        out.append("    // The caller's handles, already claimed and kind-checked. They close with the context")
        out.append("    // unless moved out.")
        out.append(f"    {name}ParamsHandles paramHandles;")

    out.append("")
    out.append("    // Builds the reader and claims the parameter handles. A message failing this is dropped,")
    out.append("    // since there is no transaction to send a refusal on.")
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

    if method.one_way:
        emit_one_way_context(out, interface, method)
        return

    out.append(f"  // One {method.name} call, as the service sees it.")
    out.append(f"  class {name}Context {{")
    out.append("  public:")
    out.append(f"    {name}Context(::desktop::base::rpc::Server &server, ::desktop::base::rpc::Message message)")
    out.append("        : server_(server), message_(std::move(message)) {}")
    out.append("")
    out.append(f"    {params}::Reader params() const {{ return reader_->getRoot<{params}>(); }}")
    out.append("")
    out.append("    // Created on first use, so a method that only fails never allocates one.")
    out.append(f"    {results}::Builder results() {{")
    out.append("      if (!response_) {")
    out.append("        response_ = std::make_unique<::desktop::base::rpc::Builder>();")
    out.append(f"        response_->initRoot<{results}>();")
    out.append("      }")
    out.append("")
    out.append(f"      return response_->getRoot<{results}>();")
    out.append("    }")

    if method.params:
        out.append("")
        out.append("    // The caller's handles, already claimed and kind-checked. They close with the context")
        out.append("    // unless moved out.")
        out.append(f"    {name}ParamsHandles paramHandles;")

    if method.results:
        out.append("")
        out.append("    // The results to send. Set these rather than the marker fields. A written reply gives the")
        out.append("    // handles away; after a failed write they are still here, and close with the context.")
        out.append(f"    {name}ResultsHandles handles;")

    out.append("")
    out.append("    ::desktop::SystemCallError reply() {")
    out.append("      auto built = results();")
    carried = emit_carried(out, "      ", "handles", method.results)
    out.append("      size_t count = 0;")

    if method.results:
        out.append(f"      handles.put(built, {carried}, count);")
    else:
        out.append("      (void)built;")

    out.append("")
    out.append(
        f"      auto status = server_.reply(message_.header(), *response_, {carried}, count,"
        f" {method.trace_arguments(interface)});"
    )

    if method.results:
        out.append("      if (status == ::desktop::SystemCallError::kSuccess) {")
        out.append("        handles.release();")
        out.append("      }")

    out.append("")
    out.append("      return status;")
    out.append("    }")
    out.append("")
    out.append("    ::desktop::SystemCallError fail(::desktop::SystemCallError status) {")
    out.append(f'      return server_.fail(message_.header(), status, "{interface.name}.{method.name}");')
    out.append("    }")
    out.append("")
    out.append("    // Reports an exception escaping the handler. See Handled.")
    out.append("    ::desktop::base::rpc::ReplyTarget replyTarget() const {")
    out.append("      const auto &header = message_.header();")
    out.append("      return {server_.get(), header.txid, header.ordinal, header.flow};")
    out.append("    }")
    out.append("")
    out.append("    // Builds the reader and claims the parameter handles. A failure here is the caller's")
    out.append("    // error, and the dispatcher answers it before the service is called.")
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
    out.append("    // Keeps the server from looking idle while this context exists, wherever it is kept, and")
    out.append("    // makes reply() and fail() fail rather than reach a destroyed server.")
    out.append("    ::desktop::base::rpc::ServerReference server_;")
    out.append("    ::desktop::base::rpc::Message message_;")
    out.append("    std::unique_ptr<capnp::FlatArrayMessageReader> reader_;")
    out.append("    std::unique_ptr<::desktop::base::rpc::Builder> response_;")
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
    out.append("  // The service's side. Override the methods it implements; others fail with kNotFound.")
    out.append("  class Service {")
    out.append("  public:")
    out.append("    virtual ~Service() = default;")
    out.append("")
    out.append("    // Redeclared so overrides can name them unqualified: name lookup in a base class does not")
    out.append("    // search the scope the base was declared in, so derived classes would otherwise have to")
    out.append("    // qualify every parameter type.")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append(f"    using {name}Context = {interface.name}::{name}Context;")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append("")
        out.append(f"    virtual ::desktop::base::rpc::Handled {method.name}({name}Context context) {{")

        if method.one_way:
            out.append("      // $oneWay: there is no way to report it unimplemented, so it is dropped.")
            out.append("      (void)context;")
        else:
            out.append("      context.fail(::desktop::SystemCallError::kNotFound);")

        out.append("      co_return;")
        out.append("    }")

    out.append("  };")
    out.append("")


def emit_server(out: list[str], interface: Interface) -> None:
    out.append("  // Reads the channel and dispatches each call to the service. The transport checks the")
    out.append("  // interface identifier, so messages for another interface are refused before dispatch.")
    out.append("  // The transport owns the channel and closes it when this is destroyed.")
    out.append("  class Server {")
    out.append("  public:")
    out.append("    Server(::desktop::base::Executor &executor, ::desktop::base::Channel channel,")
    out.append("           Service &service)")
    out.append("        : transport_(executor, std::move(channel), kInterfaceId, &dispatch, &service) {}")
    out.append("")
    out.append("    void start() { transport_.start(); }")
    out.append("    void stop() { transport_.stop(); }")
    out.append("")
    out.append("    // Stops and closes the channel before this is destroyed. See base/rpc/server.h.")
    out.append("    void close() { transport_.close(); }")
    out.append("")
    out.append("    // Whether the loop has ended. Requesting a stop does not mean it has stopped; only this")
    out.append("    // reports that. Calls can still be in flight; see idle() and base/rpc/server.h.")
    out.append("    bool finished() const { return transport_.finished(); }")
    out.append("")
    out.append("    // Whether no call context refers to this server. Destroying it is safe for its calls")
    out.append("    // once this and finished() both hold.")
    out.append("    bool idle() const { return transport_.idle(); }")
    out.append("")
    out.append("    // Called when the loop ends, for a service driven entirely by its callers with")
    out.append("    // nowhere to poll from. See base/rpc/server.h; it must not destroy this server.")
    out.append("    void onEnded(::desktop::base::rpc::Server::Ended ended, void *state) {")
    out.append("      transport_.onEnded(ended, state);")
    out.append("    }")
    out.append("")
    out.append("    // The underlying transport, which a context's reply target refers to. A service")
    out.append("    // keeping per-caller state matches the two.")
    out.append("    const ::desktop::base::rpc::Server &transport() const { return transport_; }")
    out.append("")
    out.append("  private:")
    out.append("    // Not a coroutine: it hands the message to the method's own function below.")
    out.append("    static ::desktop::base::rpc::Handled dispatch(::desktop::base::rpc::Server &server,")
    out.append("                                                  ::desktop::base::rpc::Message message,")
    out.append("                                                  void *state) {")
    out.append("      auto &service = *static_cast<Service *>(state);")
    out.append("")
    out.append("      // Read before the message is moved.")
    out.append("      auto header = message.header();")
    out.append("")
    out.append("      switch (header.ordinal) {")

    for method in interface.methods:
        name = capitalise(method.name)
        out.append(f"      case {method.ordinal}:")
        out.append(f"        return dispatch{name}(server, message, service);")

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

    # One function per method, kept out of dispatch and taking the message by reference: a context
    # holds a message and a reply builder, several KiB, and inlined into one switch, or passed a
    # message of its own, every method's would be on the stack at once.
    for method in interface.methods:
        name = capitalise(method.name)
        out.append("    // Builds the method's context and hands it to the service's coroutine, under the call's")
        out.append("    // flow, which the coroutine keeps as its own.")
        out.append(f"    [[gnu::noinline]] static ::desktop::base::rpc::Handled dispatch{name}(")
        out.append("        ::desktop::base::rpc::Server &server, ::desktop::base::rpc::Message &message,")
        out.append("        Service &service) {")
        out.append(f'      ::desktop::base::rpc::Arrival arrival(message, "{interface.name}.{method.name}");')
        out.append(f"      {name}Context context(server, std::move(message));")
        out.append("      if (auto error = context.decode(); error != ::desktop::SystemCallError::kSuccess) {")

        if method.one_way:
            out.append("        // No transaction to answer on, so a message this malformed is dropped.")
            out.append("        (void)error;")
        else:
            out.append("        context.fail(error);")

        out.append("        return {};")
        out.append("      }")
        out.append("")
        out.append(f"      return service.{method.name}(std::move(context));")
        out.append("    }")
        out.append("")

    out.append("    ::desktop::base::rpc::Server transport_;")
    out.append("  };")
    out.append("")


def owner_headers(interfaces: list[Interface]) -> list[str]:
    """The headers declaring the owning wrappers these interfaces' handle fields use."""
    return sorted(
        {
            handle.header
            for interface in interfaces
            for method in interface.methods
            for handle in method.params + method.results
        }
    )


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
        *[
            f"#include <{header}>"
            for header in sorted(
                {
                    "base/executor.h",
                    "base/rpc/carried.h",
                    "base/rpc/client.h",
                    "base/rpc/envelope.h",
                    "base/rpc/message.h",
                    "base/rpc/server.h",
                    "base/system/handle.h",
                    *owner_headers(interfaces),
                }
            )
        ],
        "#include <capnp/message.h>",
        "#include <capnp/serialize.h>",
        "#include <coroutine>",
        "#include <memory>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <utility>",
        "#include <vector>",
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


def describe_type(kind) -> dict:
    """A slot's type, as tools/rpc_messages.py reads it."""
    which = kind.which()
    if which == "list":
        return {"kind": "list", "element": describe_type(kind.list.elementType)}
    if which == "struct":
        return {"kind": "struct", "id": f"{kind.struct.typeId:#x}"}
    if which == "enum":
        return {"kind": "enum", "id": f"{kind.enum.typeId:#x}"}
    return {"kind": which}


def describe_default(slot):
    """A scalar slot's default, which the wire format stores the field's value exclusive-ored with. None for a pointer,
    whose default the decoder does not need: an absent pointer is shown as absent."""
    value = slot.defaultValue
    which = value.which()
    if which in ("void", "text", "data", "list", "struct", "interface", "anyPointer"):
        return None
    if which == "enum":
        return value.enum
    return getattr(value, which)


def describe(request) -> dict:
    """Every interface, struct and enum in the request, by ID, for decoding messages without Cap'n Proto."""
    annotation_id, values = find_annotation(request)
    one_way_id = find_one_way_annotation(request)
    secret_id = find_void_annotation(request, SECRET_ANNOTATION_NAME)

    def marked(annotations, wanted) -> bool:
        return wanted is not None and any(a.id == wanted for a in annotations)

    interfaces = {}
    structs = {}
    enums = {}
    for node in request.nodes:
        name = node.displayName.rsplit(":", 1)[-1]
        which = node.which()
        if which == "interface":
            all_secret = marked(node.annotations, secret_id)
            interfaces[f"{node.id:#x}"] = {
                "name": name,
                "methods": [
                    {
                        "name": method.name,
                        "params": f"{method.paramStructType:#x}",
                        "results": f"{method.resultStructType:#x}",
                        "oneWay": marked(method.annotations, one_way_id),
                        "secret": all_secret or marked(method.annotations, secret_id),
                    }
                    for method in node.interface.methods
                ],
            }
        elif which == "enum":
            enums[f"{node.id:#x}"] = {"name": name, "enumerants": [e.name for e in node.enum.enumerants]}
        elif which == "struct":
            fields = []
            for field in node.struct.fields:
                described = {
                    "name": field.name,
                    "discriminant": None if field.discriminantValue == 0xFFFF else field.discriminantValue,
                }
                if field.which() == "group":
                    described["group"] = f"{field.group.typeId:#x}"
                else:
                    described["offset"] = field.slot.offset
                    described["type"] = describe_type(field.slot.type)
                    described["default"] = describe_default(field.slot)
                    handle = [a for a in field.annotations if annotation_id is not None and a.id == annotation_id]
                    if handle and handle[0].value.which() == "enum":
                        described["handle"] = values.get(handle[0].value.enum, "any")
                fields.append(described)

            structs[f"{node.id:#x}"] = {
                "name": name,
                "dataWords": node.struct.dataWordCount,
                "pointers": node.struct.pointerCount,
                "discriminantCount": node.struct.discriminantCount,
                "discriminantOffset": node.struct.discriminantOffset,
                "fields": fields,
            }

    return {"interfaces": interfaces, "structs": structs, "enums": enums}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, help="the header, or with --describe the JSON, to write")
    parser.add_argument("--capnp", default="capnp", help="the host capnp compiler")
    parser.add_argument("--import-path", action="append", default=[], help="passed to capnp compile")
    parser.add_argument("--schema-header", help="the capnp-generated header to include")
    parser.add_argument("--describe", action="store_true", help="describe every schema's types as JSON instead")
    parser.add_argument("sources", nargs="+", help="the schema files")
    options = parser.parse_args()
    if not options.describe and not options.schema_header:
        parser.error("--schema-header is required unless --describe is given")

    try:
        schema = load_schema_module()

        with request_for(schema, options.capnp, options.import_path, options.sources) as request:
            if options.describe:
                text = json.dumps(describe(request), indent=1, sort_keys=True) + "\n"
                with open(options.output, "w", encoding="utf-8") as handle:
                    handle.write(text)
                return 0

            wanted = {os.path.basename(source) for source in options.sources}

            interfaces = []
            for requested in request.requestedFiles:
                # capnp reports the name as it resolved it, relative to whichever import path found it rather than to
                # anything given here.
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
