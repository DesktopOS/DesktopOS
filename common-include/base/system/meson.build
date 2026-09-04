#############################################################
#   The system call interface
#
#   The headers beside this file declare every call once. tools/syscalls.py
#   reads them and writes the four things that used to be maintained by hand in
#   three places:
#
#     numbers.h     the call numbers, included by both sides
#     kernel.h      one handler declaration per call, plus the dispatch entry
#                   point the architecture shim calls
#     dispatch.cpp  the table and the thunks that unpack the argument registers
#     stubs.cpp     the user mode definitions, which make the trap
#
#     calls.h       the C entry points the base library exports, and the inline
#                   desktop::base wrappers over them; included by every header
#                   beside this file, at its end
#
#   The order of the headers below is the order the numbers are assigned in.
#   They are not stable -- inserting a call renumbers the ones after it -- and
#   nothing is loaded that was built against an older kernel.
#
#   systemcall.h is not in the list: it holds the marker macro and the error
#   codes rather than any declaration, and the interface headers include it.
#############################################################

system_call_headers = files(
  'channel.h',
  'debug.h',
  'futex.h',
  'handle.h',
  'interrupt.h',
  'object.h',
  'pager.h',
  'pageset.h',
  'port.h',
  'process.h',
  'system.h',
  'time.h',
  'thread.h',
  'timer.h',
  'trace.h',
  'vmar.h',
)

system_calls = custom_target(
  'systemcalls',
  input: system_call_headers,
  output: [
    'numbers.h',
    'kernel.h',
    'dispatch.cpp',
    'calls.h',
    'stubs.cpp',
  ],
  command: [
    syscalls_tool,
    '--numbers',
    '@OUTPUT0@',
    '--kernel',
    '@OUTPUT1@',
    '--dispatch',
    '@OUTPUT2@',
    '--calls',
    '@OUTPUT3@',
    '--stubs',
    '@OUTPUT4@',
    '@INPUT@',
  ],
)

# dispatch.cpp is the kernel's and stubs.cpp is the base library's; the three
# headers are shared. Callers index rather than using `system_calls`, which
# expands to all five -- and handing all five to a target would compile the
# other side's source into it.
system_call_generated_headers = [system_calls[0], system_calls[1], system_calls[3]]
system_call_dispatch = system_calls[2]
system_call_stubs = system_calls[4]
