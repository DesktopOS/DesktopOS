#!/usr/bin/env python3
"""Generate syscall numbers, dispatch and stubs from SystemCall declarations in
common-include/base/system. Outputs: numbers.h, kernel.h, dispatch.cpp, stubs.cpp,
description.h, and a <header>.calls.h beside each interface header. C entry points use
__desktop_<call> names and register-width arguments; inline C++ wrappers retain
typed interfaces.
Numbers follow declaration order and are not a stable binary ABI.
Reject unsupported declarations with their source location."""

from __future__ import annotations

import argparse
import os
import re
import sys

# The registers an argument can arrive in. See the ABI note in
# common-include/base/system/systemcall.h.
MAXIMUM_ARGUMENTS = 6

# The column the generated C++ wraps at, matching .clang-format. Nothing formats the build tree, so this output is what
# readers see.
LINE_LENGTH = 120

# Comments are removed first, replaced by whitespace so reported line numbers match the file. Preprocessor lines are
# removed too: an #include or #pragma cannot contain a declaration, and a #define could be mistaken for one.
COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
DIRECTIVES = re.compile(r"^[ \t]*#[^\n]*", re.MULTILINE)

MARKER = re.compile(r"\b(?P<kind>SystemCall|LibrarySystemCall)\b")

# What must follow the marker: a return type, a name, and a parenthesized parameter list.
SIGNATURE = re.compile(r"\A\s*(?P<returns>[A-Za-z_]\w*)\s+(?P<name>[A-Za-z_]\w*)\s*\((?P<parameters>[^()]*)\)\s*\Z")

# A parameter is a type followed by a name. The type is what remains after removing the trailing identifier, which keeps
# the '*' in "void *hint" with the type.
PARAMETER = re.compile(r"\A(?P<type>.*?)\s*(?P<name>[A-Za-z_]\w*)\Z", re.DOTALL)

# Attributes may precede the marker. Only [[noreturn]] means anything here.
ATTRIBUTE = re.compile(r"\[\[\s*(?P<name>[A-Za-z_]\w*)\s*\]\]")


class ParseError(Exception):
    """A declaration this script cannot parse. Carries the file and line."""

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
        # "void *hint" rather than "void * hint": the '*' belongs to the type but is written against the name, as in the
        # rest of the tree.
        separator = "" if self.is_pointer else " "
        return f"{self.type}{separator}{self.name}"

    @property
    def abi_type(self) -> str:
        """The argument's type at the C entry point. Pointers stay pointers so the header is readable from other
        languages; everything else is the register-width type it travels in.
        """
        return "void *" if self.is_pointer else "long"

    def abi_declaration(self) -> str:
        separator = "" if self.is_pointer else " "
        return f"{self.abi_type}{separator}{self.name}"

    def to_abi(self, expression: str) -> str:
        """The expression that carries a C++ argument into the C entry point."""
        if not self.is_pointer:
            return f"static_cast<long>({expression})"

        # Two casts rather than one reinterpret_cast, since a pointer to const cannot be cast directly to void *, and
        # several calls take one.
        return f"const_cast<void *>(static_cast<const void *>({expression}))"


class Call:
    def __init__(self, name: str, arguments: list[Argument], no_return: bool, header: str, library: bool = False):
        self.name = name
        self.arguments = arguments
        self.no_return = no_return
        self.header = header
        self.number = 0

        # Marked LibrarySystemCall: the base library answers it itself where it can, defining the exported symbol by
        # hand, and traps through trap_name only where it cannot.
        self.library = library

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
        """The exported symbol. Prefixed because it shares a flat namespace with the C library: the console call is
        named write, as is the one in unistd.h.
        """
        return "__desktop_" + self.name

    @property
    def trap_name(self) -> str:
        """The stub that traps, which is the exported symbol unless the library answers the call itself."""
        return "__desktop_trap_" + self.name if self.library else self.abi_name

    @property
    def abi_returns(self) -> str:
        return "void" if self.no_return else "long"

    def abi_declaration(self, name: str | None = None) -> str:
        parameters = ", ".join(argument.abi_declaration() for argument in self.arguments)
        if not parameters:
            parameters = "void"

        return f"{self.prefix}{self.abi_returns} {name or self.abi_name}({parameters})"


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

        # Anything between the end of the previous declaration and the marker. Only attributes may appear there, and
        # only [[noreturn]] is understood.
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

        # A call reports its outcome in its result and everything else through out parameters, so it returns nothing
        # else. One that never returns has nothing to return.
        if no_return and returns != "void":
            raise ParseError(path, line, f'"{name}" is [[noreturn]] and must return void, not {returns}')
        if not no_return and returns != "SystemCallError":
            raise ParseError(
                path,
                line,
                f'"{name}" returns {returns}; a system call returns SystemCallError, and says anything '
                "else through an out parameter",
            )

        calls.append(
            Call(
                name,
                parse_parameters(path, line, signature.group("parameters")),
                no_return,
                os.path.basename(path),
                marker.group("kind") == "LibrarySystemCall",
            )
        )

    return calls


BANNER = "// Generated by tools/syscalls.py from common-include/base/system -- do not edit.\n"


def write(path: str, body: str) -> None:
    """Leaves the file unchanged when its contents are the same, so an edit that does not change the interface (a
    comment, a reordered include) does not update its timestamp.
    """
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
    """A call expression. `head` is the line through the opening parenthesis, so continuation lines can be indented from
    it when the arguments do not fit on one line. `tail` closes anything `head` opened around the call, which is how
    stubs wrap a call in a cast.
    """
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

    # Zero is not a call, so an unloaded register names nothing. The limit is one past the last call, the length of the
    # dispatch table.
    body.append(f"  kSystemCallLimit = {len(calls) + 1:d}\n}};\n")
    write(path, "".join(body))


def generate_description(path: str, headers: list[str], calls: list[Call]) -> None:
    """Every call as an X macro, for code that has to know them all, as the system call fuzzer does
    (fuzzing.md#system-calls): DESKTOP_SYSTEM_CALLS(CALL, ARGUMENT) expands CALL(name, number,
    noreturn, arguments) for each, its arguments ARGUMENT(type, name) in order, so the user can
    classify each type with the type traits of C++ rather than this script parsing them.
    """
    body = [includes(headers, "numbers.h"), "\n// clang-format off\n#define DESKTOP_SYSTEM_CALLS(CALL, ARGUMENT) \\\n"]
    for call in calls:
        arguments = " ".join(f"ARGUMENT({argument.type}, {argument.name})" for argument in call.arguments)
        no_return = "true" if call.no_return else "false"
        body.append(f"  CALL({call.name}, {call.constant}, {no_return}, {arguments}) \\\n")
    body.append("\n// clang-format on\n")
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
        "// in the calling process's address space, which is reached only with AddressSpace::copyOut\n",
        "// and copyIn: each checks the pointer as it copies (kernel/memory/memory.md#user-memory).\n",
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

        # A call that does not return leaves the thunk without a return statement, which is correct since the handler is
        # also [[noreturn]].
        head = f"  {entry.name}(" if entry.no_return else f"  return {entry.name}("
        body.append(call_expression(head, pieces) + ";\n}\n")

    # Entry zero is not a call, so an unloaded number register names nothing.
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
            '    DbgPrintf("Process %lu (%s) made unknown system call %lu", currentPcb()->currentProcess->getId(),\n',
            "              currentPcb()->currentProcess->getImageName().c_str(), number);\n",
            "\n",
            "    return SystemCallError::kNoCall;\n",
            "  }\n",
            "\n",
            "  currentThread()->countSystemCall();\n",
            "\n",
            "  // The barrier between the kernel's exceptions and user mode, which has no unwinder and could\n",
            "  // not be handed one. An exception leaving a handler would unwind through systemCallEntry into\n",
            "  // the ring three rip in the trap frame, find no unwind information, and reach std::terminate\n",
            "  // -- which this kernel routes to panic. Every handler sits behind this, so one is written the\n",
            "  // way the rest of the kernel is written and throws rather than restating a mapping that\n",
            "  // belongs in a single place.\n",
            "  try {\n",
            "    // While nothing is locked and the call has done nothing yet.\n",
            "    makeRoom();\n",
            "    return kTable[number](arguments);\n",
            "  } catch (const std::exception &e) {\n",
            "    return errorOf(e);\n",
            "  } catch (...) {\n",
            "    // Nothing in this kernel throws anything that is not a std::exception, so this is the\n",
            "    // catch for what has not been written yet rather than for anything that exists.\n",
            '    DbgPrintf("Process %lu (%s) in system call %lu raised a foreign exception",\n',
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


def calls_name(header: str) -> str:
    """The wrappers for one interface header, which that header includes at its end."""
    return os.path.splitext(header)[0] + ".calls.h"


def generate_calls(path: str, header: str, calls: list[Call]) -> None:
    """One file per interface header rather than one for all of them. The header includes it at its end, after its own
    types, and it includes nothing from the other interface headers: a file covering every call would need every
    header's types, and whichever header a program included first would reach it before declaring its own.
    """
    body = [
        "#pragma once\n",
        f"#include <base/system/{header}>\n",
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
        if entry.library:
            body.append(f"{entry.abi_declaration(entry.trap_name)};\n")

    body.extend(
        [
            "}\n",
            "\n",
            "// What a program writes. Inline, so the types stay on the caller's side of the boundary and\n",
            "// nothing is exported for them: each is the cast into the call above and nothing else.\n",
            "//\n",
            f"// These are the definitions of the declarations carrying the SystemCall marker in {header},\n",
            "// which is why that header includes this file at its end.\n",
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
        includes(headers, *(calls_name(os.path.basename(header)) for header in headers), "numbers.h"),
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

        body.append(f"\n{entry.abi_declaration(entry.trap_name)} {{\n")

        # The trap returns a register, and the cast gives it a type. Unchecked deliberately: only the kernel loads that
        # register, and user mode could do nothing about a value it did not put there.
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
    parser.add_argument(
        "--calls",
        required=True,
        help="the directory to write each header's C entry points and C++ wrappers into, as <header>.calls.h",
    )
    parser.add_argument("--stubs", required=True, help="where to write the user mode stubs")
    parser.add_argument("--description", required=True, help="where to write every call as an X macro")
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
    for header in args.headers:
        name = os.path.basename(header)
        generate_calls(
            os.path.join(args.calls, calls_name(name)), name, [call for call in calls if call.header == name]
        )
    generate_stubs(args.stubs, args.headers, calls)
    generate_description(args.description, args.headers, calls)
    return 0


if __name__ == "__main__":
    sys.exit(main())
