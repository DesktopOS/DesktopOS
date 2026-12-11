# System-call generation from the headers below:
#   numbers.h: call IDs; kernel.h: handler and dispatch declarations;
#   dispatch.cpp: register-unpacking thunks; stubs.cpp: user-side traps; description.h: every
#   call as an X macro, for the system call fuzzer;
#   <header>.calls.h: that header's exported C entry points and inline desktop::base wrappers,
#   which the header includes at its end.
# Header/declaration order assigns IDs, which are not stable between kernel builds.
# systemcall.h defines markers and errors rather than calls.

system_call_names = [
  'attention',
  'channel',
  'debug',
  'device',
  'event',
  'exception',
  'futex',
  'guest',
  'handle',
  'interrupt',
  'ioport',
  'object',
  'pager',
  'pageset',
  'port',
  'process',
  'random',
  'system',
  'time',
  'thread',
  'timer',
  'trace',
  'vmar',
]

system_call_headers = []
system_call_wrappers = []
foreach name : system_call_names
  system_call_headers += files(name + '.h')
  system_call_wrappers += name + '.calls.h'
endforeach

system_calls = custom_target(
  'systemcalls',
  input: system_call_headers,
  output: ['numbers.h', 'kernel.h', 'dispatch.cpp', 'stubs.cpp', 'description.h'] + system_call_wrappers,
  command: [
    syscalls_tool,
    '--numbers',
    '@OUTPUT0@',
    '--kernel',
    '@OUTPUT1@',
    '--dispatch',
    '@OUTPUT2@',
    '--stubs',
    '@OUTPUT3@',
    '--description',
    '@OUTPUT4@',
    '--calls',
    '@OUTDIR@',
    '@INPUT@',
  ],
)

# dispatch.cpp is the kernel's and stubs.cpp is the base library's; the headers are shared.
# Callers index rather than using `system_calls`, which expands to every output -- and handing
# them all to a target would compile the other side's source into it.
system_call_generated_headers = [system_calls[0], system_calls[1]]
foreach index : range(system_call_names.length())
  system_call_generated_headers += system_calls[4 + index]
endforeach
system_call_dispatch = system_calls[2]
system_call_stubs = system_calls[3]
