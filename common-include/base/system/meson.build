# System-call generation from the headers below:
#   numbers.h: call IDs; kernel.h: handler and dispatch declarations;
#   dispatch.cpp: register-unpacking thunks; stubs.cpp: user-side traps;
#   calls.h: exported C entry points and inline desktop::base wrappers.
# Header/declaration order assigns IDs, which are not stable between kernel builds.
# systemcall.h defines markers and errors rather than calls.

system_call_headers = files(
  'channel.h',
  'debug.h',
  'event.h',
  'futex.h',
  'handle.h',
  'interrupt.h',
  'ioport.h',
  'object.h',
  'pager.h',
  'pageset.h',
  'port.h',
  'process.h',
  'random.h',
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
