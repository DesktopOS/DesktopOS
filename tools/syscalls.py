#!/usr/bin/env python3
"""Generate the system call numbers, the kernel dispatch and the user mode stubs.

The interface is declared once, in common-include/base/system/, as ordinary C++ declarations
carrying the SystemCall marker:

    SystemCall SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                                         long protection, uintptr_t *start);

Everything that used to be written out three times -- the number, the kernel's cast of each
argument register, and user mode's cast back into one -- is produced from that. Five files come out
of one run:

    numbers.h    the call numbers, shared
    kernel.h     one handler declaration per call, plus the dispatch entry point (kernel only)
    dispatch.cpp the table and the thunk that unpacks the argument registers (kernel only)
    calls.h      the C entry points and the C++ wrappers over them, shared
    stubs.cpp    the user mode definitions, which make the trap (base library only)

What the base library exports is the C entry points in calls.h: one extern "C" function per call,
named __desktop_<call> and taking register-width arguments, so that reaching the system does not
require a C++ compiler or a matching name mangling. The desktop::base names a program writes are
inline wrappers over those, which is what keeps the types on the caller's side of the boundary and
the symbol on the far side flat.

Numbers are assigned by position, so they are not stable: inserting a call renumbers the ones after
it. Nothing is loaded that was built against an older kernel, and when something is, the numbers
become an input to this script rather than an output.

The grammar accepted is narrow on purpose, and anything outside it is an error naming the file and
line rather than a call quietly missing from the table. In particular the cast emitted for an
argument is chosen from the spelling of its type -- a type ending in '*' is a pointer -- so a type
this script cannot read is one it cannot generate for.
"""

from __future__ import annotations

import argparse
import os
import re
import sys

# The registers an argument can arrive in. See the ABI note in
# common-include/base/system/systemcall.h.
MAXIMUM_ARGUMENTS = 6

# The column the generated C++ wraps at, matching .clang-format. Nothing formats the build tree, so
# what comes out of here is what anyone reading it sees.
LINE_LENGTH = 120

# Comments go first, replaced by whitespace rather than removed so that reported line numbers stay
# the ones in the file. Preprocessor lines go with them: an #include or a #pragma cannot contain a
# declaration, and a #define could otherwise be mistaken for one.
COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
DIRECTIVES = re.compile(r"^[ \t]*#[^\n]*", re.MULTILINE)

MARKER = re.compile(r"\bSystemCall\b")

# What has to follow the marker: a return type, a name, and a parenthesised parameter list.
SIGNATURE = re.compile(r"\A\s*(?P<returns>[A-Za-z_]\w*)\s+(?P<name>[A-Za-z_]\w*)\s*\((?P<parameters>[^()]*)\)\s*\Z")

# A parameter is a type followed by a name. The type is whatever is left once the trailing
# identifier is taken off, which keeps the '*' of "void *hint" on the type where it belongs.
PARAMETER = re.compile(r"\A(?P<type>.*?)\s*(?P<name>[A-Za-z_]\w*)\Z", re.DOTALL)

# Attributes may precede the marker. Only [[noreturn]] means anything here.
ATTRIBUTE = re.compile(r"\[\[\s*(?P<name>[A-Za-z_]\w*)\s*\]\]")


class ParseError(Exception):
    """A declaration this script cannot read. Carries the file and line to say where."""

    def __init__(self, path: str, line: int, message: str):
        super().__init__(f"{path}:{line:d}: {message}")


class Argument:
    def __init__(self, type_name: str, name: str):
        self.type = type_name
        self.name = name

    @property
    def is_pointer(self) -> bool:
        return self.type.endswith("*")

    def cast(self, expression: str, target: str) -> str:
        """The expression that carries `expression` into or out of a register-width `target`."""
        cast_name = "reinterpret_cast" if self.is_pointer else "static_cast"
        return f"{cast_name}<{target}>({expression})"

    def declaration(self) -> str:
        # "void *hint" rather than "void * hint": the '*' belongs to the type but sits against the
        # name, which is how the rest of the tree writes it.
        separator = "" if self.is_pointer else " "
        return f"{self.type}{separator}{self.name}"

    @property
    def abi_type(self) -> str:
        """How the argument is spelled at the C entry point. A pointer stays one so that the header
        is worth reading from another language; everything else is the register it travels in."""
        return "void *" if self.is_pointer else "long"

    def abi_declaration(self) -> str:
        separator = "" if self.is_pointer else " "
        return f"{self.abi_type}{separator}{self.name}"

    def to_abi(self, expression: str) -> str:
        """The expression that carries a C++ argument into the C entry point."""
        if not self.is_pointer:
            return f"static_cast<long>({expression})"

        # Two steps rather than one reinterpret_cast, because a pointer to const cannot be cast to
        # void * directly and several calls take one.
        return f"const_cast<void *>(static_cast<const void *>({expression}))"


class Call:
    def __init__(self, name: str, arguments: list[Argument], no_return: bool):
        self.name = name
        self.arguments = arguments
        self.no_return = no_return
        self.number = 0

    @property
    def constant(self) -> str:
        return "kSystemCall" + self.name[0].upper() + self.name[1:]

    @property
    def returns(self) -> str:
        return "void" if self.no_return else "SystemCallError"

    @property
    def prefix(self) -> str:
        return "[[noreturn]] " if self.no_return else ""

    def declaration(self) -> str:
        parameters = ", ".join(argument.declaration() for argument in self.arguments)
        if not parameters:
            parameters = "void"

        return f"{self.prefix}{self.returns} {self.name}({parameters})"

    @property
    def abi_name(self) -> str:
        """The exported symbol. Prefixed because the flat namespace it lands in is the C library's:
        the console call is named write, and so is the one in unistd.h."""
        return "__desktop_" + self.name

    @property
    def abi_returns(self) -> str:
        return "void" if self.no_return else "long"

    def abi_declaration(self) -> str:
        parameters = ", ".join(argument.abi_declaration() for argument in self.arguments)
        if not parameters:
            parameters = "void"

        return f"{self.prefix}{self.abi_returns} {self.abi_name}({parameters})"


def strip(text: str) -> str:
    """Blank out comments and preprocessor lines, preserving every newline."""

    def blank(match: re.Match) -> str:
        return re.sub(r"[^\n]", " ", match.group(0))

    return DIRECTIVES.sub(blank, COMMENTS.sub(blank, text))


def line_of(text: str, position: int) -> int:
    return text.count("\n", 0, position) + 1


def parse_parameters(path: str, line: int, text: str) -> list[Argument]:
    text = text.strip()
    if not text or text == "void":
        return []

    arguments = []
    for piece in text.split(","):
        match = PARAMETER.match(" ".join(piece.split()))
        if not match or not match.group("type"):
            raise ParseError(path, line, f'cannot read parameter "{piece.strip()}"')

        type_name = match.group("type")
        if "&" in type_name:
            raise ParseError(
                path,
                line,
                f'parameter "{match.group("name")}" is a reference; arguments travel in registers, '
                "so they must be scalars or pointers",
            )

        arguments.append(Argument(type_name, match.group("name")))

    if len(arguments) > MAXIMUM_ARGUMENTS:
        raise ParseError(
            path,
            line,
            f"{len(arguments):d} parameters, but only {MAXIMUM_ARGUMENTS:d} registers carry arguments",
        )

    return arguments


def parse(path: str) -> list[Call]:
    with open(path) as handle:
        text = strip(handle.read())

    calls = []
    for marker in MARKER.finditer(text):
        line = line_of(text, marker.start())

        end = text.find(";", marker.end())
        if end < 0:
            raise ParseError(path, line, "system call declaration is not terminated by a semicolon")

        # Anything between the end of the previous declaration and the marker. Attributes are the
        # only thing allowed to be there, and [[noreturn]] the only one that is understood.
        start = max(text.rfind(";", 0, marker.start()), text.rfind("{", 0, marker.start())) + 1
        no_return = False

        for attribute in ATTRIBUTE.finditer(text[start : marker.start()]):
            if attribute.group("name") != "noreturn":
                raise ParseError(path, line, f"unexpected attribute [[{attribute.group('name')}]]")
            no_return = True

        leading = ATTRIBUTE.sub("", text[start : marker.start()]).strip()
        if leading:
            raise ParseError(path, line, f'unexpected "{leading}" before the SystemCall marker')

        signature = SIGNATURE.match(text[marker.end() : end])
        if not signature:
            declaration = " ".join(text[marker.start() : end + 1].split())
            raise ParseError(path, line, f'cannot read declaration "{declaration}"')

        name = signature.group("name")
        returns = signature.group("returns")

        # A call reports its outcome in its result and everything else through an out parameter, so
        # there is nothing else for it to return. One that never returns at all has nothing to say.
        if no_return and returns != "void":
            raise ParseError(path, line, f'"{name}" is [[noreturn]] and must return void, not {returns}')
        if not no_return and returns != "SystemCallError":
            raise ParseError(
                path,
                line,
                f'"{name}" returns {returns}; a system call returns SystemCallError, and says anything '
                "else through an out parameter",
            )

        calls.append(Call(name, parse_parameters(path, line, signature.group("parameters")), no_return))

    return calls


BANNER = "// Generated by tools/syscalls.py from common-include/base/system -- do not edit.\n"


def write(path: str, body: str) -> None:
    """Leave the file alone when the contents have not changed, so that an edit which does not
    alter the interface -- a comment, a reordered include -- does not touch its timestamp."""
    text = BANNER + body

    if os.path.exists(path):
        with open(path) as handle:
            if handle.read() == text:
                return

    with open(path, "w") as handle:
        handle.write(text)


def includes(headers: list[str], *generated: str) -> str:
    names = sorted({os.path.basename(header) for header in headers} | set(generated))
    return "".join(f"#include <base/system/{name}>\n" for name in names)


def call_expression(head: str, pieces: list[str], tail: str = "") -> str:
    """A call expression. `head` is the line up to and including the open parenthesis, so that the
    continuation lines can be indented from it when the arguments do not fit on one. `tail` closes
    anything `head` opened around the call, which is how the stubs wrap one in a cast."""
    close = ")" + tail
    if not pieces:
        return head + close

    single = head + ", ".join(pieces) + close
    if len(single) <= LINE_LENGTH:
        return single

    indent = " " * (len(head) - len(head.lstrip()) + 4)
    return head + "\n" + indent + (",\n" + indent).join(pieces) + close


def generate_numbers(path: str, calls: list[Call]) -> None:
    body = ["#pragma once\n", "\nenum SystemCallNumber {\n"]

    for call in calls:
        body.append(f"  {call.constant} = {call.number:d},\n")

    # Zero is not a call, so that a register the caller never loaded names nothing. The limit is one
    # past the last, which is the length of the dispatch table.
    body.append(f"  kSystemCallLimit = {len(calls) + 1:d}\n}};\n")
    write(path, "".join(body))


def generate_kernel(path: str, headers: list[str], calls: list[Call]) -> None:
    body = [
        "#pragma once\n",
        includes(headers),
        "#include <stdint.h>\n",
        "\n",
        "// One handler per call, defined in kernel/syscall/ by the source named after the interface\n",
        "// header it implements. The signature is the one declared in common-include/base/system, so a\n",
        "// handler that does not match the interface is a link error rather than a silently mismatched\n",
        "// argument.\n",
        "//\n",
        "// Pointer arguments are user mode pointers and are not to be dereferenced. They name memory\n",
        "// in the calling process's address space, which is reached with copyFromUserAddressSpace and\n",
        "// copyToUserAddressSpace after isUserRange has passed on it.\n",
        "namespace desktop::kernel::syscall {\n",
    ]

    for call in calls:
        body.append(f"{call.declaration()};\n")

    body.extend(
        [
            "\n",
            "// Runs the call named by `number`. `arguments` is the argument registers in the order\n",
            "// common-include/base/system/systemcall.h documents, and is read only as far as the call\n",
            "// takes. The result is what belongs in the result register.\n",
            "//\n",
            "// Nothing thrown by a handler leaves here: everything is caught and turned into a\n",
            "// SystemCallError, which is why a handler is written as though user mode could be told\n",
            "// about an exception.\n",
            "SystemCallError dispatch(uint64_t number, const uint64_t *arguments);\n",
            "} // namespace desktop::kernel::syscall\n",
        ]
    )

    write(path, "".join(body))


def generate_dispatch(path: str, calls: list[Call]) -> None:
    body = [
        "#include <base/system/kernel.h>\n",
        "#include <base/system/numbers.h>\n",
        "#include <base/system/systemcall.h>\n",
        "#include <exception>\n",
        "#include <kernel/debug.h>\n",
        "#include <kernel/kernel.h>\n",
        "#include <kernel/process.h>\n",
        "#include <kernel/syscall.h>\n",
        "\n",
        "namespace desktop::kernel::syscall {\n",
        "namespace {\n",
        "\n",
        "// Each thunk takes the arguments its call needs out of the register array and casts them\n",
        "// back to the types the interface declares. That cast is the whole reason these exist: it is\n",
        "// the one place where the argument order and the argument types have to agree with the\n",
        "// declaration, and it is generated from it.\n",
        "using SystemCallHandler = SystemCallError (*)(const uint64_t *arguments);\n",
    ]

    for entry in calls:
        pieces = [
            argument.cast(f"arguments[{index:d}]", argument.type) for index, argument in enumerate(entry.arguments)
        ]

        body.append(f"\nSystemCallError thunk{entry.name[0].upper()}{entry.name[1:]}(const uint64_t *arguments) {{\n")

        if not entry.arguments:
            body.append("  (void)arguments;\n")

        # A call that does not come back leaves the thunk with no return statement, which is not a
        # missing one: the handler carries [[noreturn]] as well.
        head = f"  {entry.name}(" if entry.no_return else f"  return {entry.name}("
        body.append(call_expression(head, pieces) + ";\n}\n")

    # Entry zero is not a call, so that a number register the caller never loaded names nothing.
    body.append("\nconst SystemCallHandler kTable[kSystemCallLimit] = {\n    nullptr,\n")

    for call in calls:
        body.append(f"    thunk{call.name[0].upper()}{call.name[1:]},\n")

    body.extend(
        [
            "};\n",
            "} // namespace\n",
            "\n",
            "SystemCallError dispatch(uint64_t number, const uint64_t *arguments) {\n",
            "  if ((number == 0) || (number >= kSystemCallLimit)) {\n",
            '    DbgPrintf("Process %u (%s) made unknown system call %lu", currentPcb()->currentProcess->getId(),\n',
            "              currentPcb()->currentProcess->getImageName().c_str(), number);\n",
            "\n",
            "    return SystemCallError::kNoCall;\n",
            "  }\n",
            "\n",
            "  // The barrier between the kernel's exceptions and user mode, which has no unwinder and could\n",
            "  // not be handed one. An exception leaving a handler would unwind through systemCallEntry into\n",
            "  // the ring three rip in the trap frame, find no unwind information, and reach std::terminate\n",
            "  // -- which this kernel routes to panic. Every handler sits behind this, so one is written the\n",
            "  // way the rest of the kernel is written and throws rather than restating a mapping that\n",
            "  // belongs in a single place.\n",
            "  try {\n",
            "    return kTable[number](arguments);\n",
            "  } catch (const std::exception &e) {\n",
            '    DbgPrintf("Process %u (%s) in system call %lu raised: %s", currentPcb()->currentProcess->getId(),\n',
            "              currentPcb()->currentProcess->getImageName().c_str(), number, e.what());\n",
            "\n",
            "    return errorOf(e);\n",
            "  } catch (...) {\n",
            "    // Nothing in this kernel throws anything that is not a std::exception, so this is the\n",
            "    // catch for what has not been written yet rather than for anything that exists.\n",
            '    DbgPrintf("Process %u (%s) in system call %lu raised a foreign exception",\n',
            "              currentPcb()->currentProcess->getId(),\n",
            "              currentPcb()->currentProcess->getImageName().c_str(), number);\n",
            "\n",
            "    return SystemCallError::kUnexpected;\n",
            "  }\n",
            "}\n",
            "} // namespace desktop::kernel::syscall\n",
        ]
    )

    write(path, "".join(body))


def generate_calls(path: str, headers: list[str], calls: list[Call]) -> None:
    body = [
        "#pragma once\n",
        includes(headers),
        "#include <desktop/export.h>\n",
        "\n",
        "// What the base library exports. One function per call, with C linkage and register-width\n",
        "// arguments, so that what reaches the system is a flat symbol rather than a mangled name --\n",
        "// which is what lets something other than a C++ program of this build make a call.\n",
        "//\n",
        "// The definitions are in the generated stubs.cpp, inside the base library, and the trap is\n",
        "// behind them: nothing outside that library learns how a call is made or which registers carry\n",
        "// its arguments.\n",
        'extern "C" {\n',
    ]

    for entry in calls:
        body.append(f"Export {entry.abi_declaration()};\n")

    body.extend(
        [
            "}\n",
            "\n",
            "// What a program writes. Inline, so the types stay on the caller's side of the boundary and\n",
            "// nothing is exported for them: each is the cast into the call above and nothing else.\n",
            "//\n",
            "// These are the definitions of the declarations carrying the SystemCall marker in the headers\n",
            "// beside this one, which is why every one of those headers includes this file at its end.\n",
            "namespace desktop::base {\n",
        ]
    )

    for entry in calls:
        pieces = [argument.to_abi(argument.name) for argument in entry.arguments]

        body.append(f"\n{entry.prefix}inline {entry.declaration().removeprefix(entry.prefix)} {{\n")

        if entry.no_return:
            head, tail = f"  {entry.abi_name}(", ""
        else:
            head, tail = f"  return static_cast<SystemCallError>({entry.abi_name}(", ")"

        body.append(call_expression(head, pieces, tail) + ";\n")

        if entry.no_return:
            body.append("  __builtin_unreachable();\n")

        body.append("}\n")

    body.append("} // namespace desktop::base\n")
    write(path, "".join(body))


def generate_stubs(path: str, headers: list[str], calls: list[Call]) -> None:
    body = [
        includes(headers, "calls.h", "numbers.h"),
        "#include <syscall.h>\n",
        "\n",
        "// The trap itself is desktop::base::systemCall, in library/base/arch/<architecture>/syscall.h.\n",
        "// These are out of line so that it stays inside the base library: a program links against the\n",
        "// definitions here, and the trap never leaves the library.\n",
    ]

    for entry in calls:
        pieces = [entry.constant] + [
            (f"reinterpret_cast<long>({argument.name})" if argument.is_pointer else argument.name)
            for argument in entry.arguments
        ]

        body.append(f"\n{entry.abi_declaration()} {{\n")

        # The trap hands back a register, and the cast is what names it. It is unchecked on purpose:
        # the kernel is the only thing that loads that register, and a value it did not put there is
        # not something user mode could do anything about.
        if entry.no_return:
            head, tail = "  desktop::base::systemCall(", ""
        else:
            head, tail = "  return desktop::base::systemCall(", ""

        body.append(call_expression(head, pieces, tail) + ";\n")

        if entry.no_return:
            body.append("  __builtin_unreachable();\n")

        body.append("}\n")

    write(path, "".join(body))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--numbers", required=True, help="where to write the call numbers")
    parser.add_argument("--kernel", required=True, help="where to write the kernel handler declarations")
    parser.add_argument("--dispatch", required=True, help="where to write the kernel dispatch table")
    parser.add_argument("--calls", required=True, help="where to write the C entry points and their C++ wrappers")
    parser.add_argument("--stubs", required=True, help="where to write the user mode stubs")
    parser.add_argument("headers", nargs="+", help="the interface headers, in the order that numbers follow")
    args = parser.parse_args()

    calls = []
    try:
        for header in args.headers:
            calls += parse(header)
    except ParseError as error:
        sys.stderr.write(f"syscalls: {error}\n")
        return 1

    if not calls:
        sys.stderr.write("syscalls: no declarations carried the SystemCall marker; refusing to write an empty table\n")
        return 1

    names = {}
    for index, call in enumerate(calls):
        if call.name in names:
            sys.stderr.write(f'syscalls: "{call.name}" is declared twice\n')
            return 1

        names[call.name] = call
        call.number = index + 1

    generate_numbers(args.numbers, calls)
    generate_kernel(args.kernel, args.headers, calls)
    generate_dispatch(args.dispatch, calls)
    generate_calls(args.calls, args.headers, calls)
    generate_stubs(args.stubs, args.headers, calls)
    return 0


if __name__ == "__main__":
    sys.exit(main())
