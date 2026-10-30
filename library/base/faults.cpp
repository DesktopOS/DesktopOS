/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Synchronous signals from exceptions
 *   Desktop Base Library
 **********************************************************/
// For the X/Open and GNU parts of <signal.h> and <ucontext.h>: alternate stacks, the trap codes
// and the register names.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <atomic>
#include <base/log.h>
#include <base/signal.h>
#include <base/system/channel.h>
#include <base/system/exception.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

// sigaction for SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGTRAP, built on the process's exception
// stage. The kernel raises no signals; it stops a faulting thread and offers the exception to the
// process's channel (see kernel/exceptions.md). A dispatcher thread reads that channel, and for a
// signal with a handler builds the frame a Linux kernel would on the faulting thread's stack,
// points the thread at a trampoline that calls the handler, and resumes it. The trampoline returns
// to the state in the frame, as the handler left it, with threadContinue: sigreturn.
//
// The dispatcher starts with the first such handler, so a program that installs none has no extra
// thread and its faults go straight to its supervisor.
namespace desktop::base {
namespace {

// The faulting thread's alternate signal stack, kept per thread as sigaltstack's is. The dispatcher
// reads another thread's copy through that thread's thread pointer: this library is loaded with the
// program, so its thread-local block is at the same offset from every thread's pointer.
thread_local stack_t AlternateStack = {nullptr, SS_DISABLE, 0};

// The fault whose handler this thread is running, for faultBeingHandled: its signal, where it was
// and what it touched. Zero outside a handler, except after one that left by longjmp, which leaves
// it set until the thread's next handled fault.
struct HandledFault {
  int signal;
  uint64_t pc;
  uint64_t address;
};
thread_local HandledFault Handled = {};

// Bytes below the stack pointer the System V x86-64 ABI lets a function use without moving it,
// which a frame must not overwrite. AArch64 has none.
#if defined(__x86_64__)
constexpr uintptr_t kRedZone = 128;
#elif defined(__aarch64__)
constexpr uintptr_t kRedZone = 0;
#endif

// What the dispatcher writes on the faulting thread's stack, as a Linux kernel would: the handler's
// two arguments, and the state the trampoline returns to.
struct SignalFrame {
  siginfo_t info;
  ucontext_t context;
  ThreadGeneralState general;
  ThreadVectorState vector;
};

// Where the stack pointer starts for the trampoline, below the frame. x86-64 enters a function with
// a return address pushed, which the trampoline never returns to: the faulting program counter, so
// an unwinder walks on from the trampoline into the code that faulted.
struct StackImage {
  uint64_t returnAddress[2];
  SignalFrame frame;
};

std::atomic<bool> Started = false;

// The dispatcher's start-up, which startSignalDispatcher waits for: a fault right after sigaction
// must find the process's stage already served.
pthread_mutex_t StartLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t StartDone = PTHREAD_COND_INITIALIZER;
enum class StartState { kStarting, kServing, kFailed };
StartState Starting = StartState::kStarting;

void startedAs(StartState state) {
  pthread_mutex_lock(&StartLock);
  Starting = state;
  pthread_cond_broadcast(&StartDone);
  pthread_mutex_unlock(&StartLock);
}

// The offset of AlternateStack from a thread's pointer; see AlternateStack.
uintptr_t AlternateStackOffset = 0;

uint64_t &programCounter(ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rip;
#elif defined(__aarch64__)
  return state.pc;
#endif
}

uint64_t &stackPointer(ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rsp;
#elif defined(__aarch64__)
  return state.sp;
#endif
}

// The signal, code and address Linux reports for the exception, or false for one no signal stands
// for (a software exception, whose raiser already ran any handler).
bool signalFor(const ExceptionReport &report, int &signal, int &code, uintptr_t &address) {
  address = report.pc;
  switch (report.type) {
  case ExceptionType::kPageFault:
    address = report.address;
    if (report.pagerError) {
      signal = SIGBUS;
      code = BUS_ADRERR;
    } else {
      signal = SIGSEGV;
      code = (report.flags & kExceptionMapped) ? SEGV_ACCERR : SEGV_MAPERR;
    }
    return true;

  case ExceptionType::kGeneral:
    // As Linux reports an access through a non-canonical address, which gives no address.
    signal = SIGSEGV;
    code = SI_KERNEL;
    address = 0;
    return true;

  case ExceptionType::kUndefinedInstruction:
    signal = SIGILL;
    code = ILL_ILLOPC;
    return true;

  case ExceptionType::kBreakpoint:
    signal = SIGTRAP;
    code = TRAP_BRKPT;
    return true;

  case ExceptionType::kSingleStep:
    signal = SIGTRAP;
    code = TRAP_TRACE;
    return true;

  case ExceptionType::kAlignment:
    signal = SIGBUS;
    code = BUS_ADRALN;
    if (report.address) {
      address = report.address;
    }
    return true;

  case ExceptionType::kArithmetic:
    signal = SIGFPE;
#if defined(__x86_64__)
    code = ((report.syndrome >> 32) == 0) ? FPE_INTDIV : FPE_FLTINV;
#else
    code = FPE_FLTINV;
#endif
    return true;

  case ExceptionType::kSoftware:
    break;
  }

  return false;
}

// Fills the ucontext_t Linux would give a handler for the state, so ports that read or change it by
// Linux's layout need no change. `at` is where the frame will be in the faulting thread.
void describe(const ExceptionReport &report, SignalFrame &frame, uintptr_t at) {
  auto &context = frame.context;
  auto &general = frame.general;
  auto &vector = frame.vector;

#if defined(__x86_64__)
  auto &registers = context.uc_mcontext.gregs;
  registers[REG_R8] = general.r8;
  registers[REG_R9] = general.r9;
  registers[REG_R10] = general.r10;
  registers[REG_R11] = general.r11;
  registers[REG_R12] = general.r12;
  registers[REG_R13] = general.r13;
  registers[REG_R14] = general.r14;
  registers[REG_R15] = general.r15;
  registers[REG_RDI] = general.rdi;
  registers[REG_RSI] = general.rsi;
  registers[REG_RBP] = general.rbp;
  registers[REG_RBX] = general.rbx;
  registers[REG_RDX] = general.rdx;
  registers[REG_RAX] = general.rax;
  registers[REG_RCX] = general.rcx;
  registers[REG_RSP] = general.rsp;
  registers[REG_RIP] = general.rip;
  registers[REG_EFL] = general.rflags;
  registers[REG_ERR] = report.syndrome & 0xffffffff;
  registers[REG_TRAPNO] = report.syndrome >> 32;
  registers[REG_CR2] = report.address;

  // The x87 and SSE state, in the FXSAVE layout Linux points fpregs at. The upper halves of the ymm
  // registers are not in it, and the trampoline restores them unchanged.
  auto &fp = context.__fpregs_mem;
  fp.cwd = vector.controlWord;
  fp.swd = vector.statusWord;
  fp.ftw = vector.tagWord;
  fp.fop = vector.opcode;
  fp.rip = vector.instructionPointer;
  fp.rdp = vector.dataPointer;
  fp.mxcsr = vector.mxcsr;
  fp.mxcr_mask = vector.mxcsrMask;
  static_assert(sizeof(fp._st) == sizeof(vector.st));
  static_assert(sizeof(fp._xmm) == sizeof(vector.xmm));
  memcpy(fp._st, vector.st, sizeof(fp._st));
  memcpy(fp._xmm, vector.xmm, sizeof(fp._xmm));
  context.uc_mcontext.fpregs = reinterpret_cast<struct _fpstate *>(
      at + offsetof(StackImage, frame) + offsetof(SignalFrame, context) +
      offsetof(ucontext_t, __fpregs_mem));
#elif defined(__aarch64__)
  auto &machine = context.uc_mcontext;
  machine.fault_address = report.address;
  memcpy(machine.regs, general.x, sizeof(machine.regs));
  machine.sp = general.sp;
  machine.pc = general.pc;
  machine.pstate = general.pstate;

  // The records Linux puts in __reserved: the FP/SIMD state, the syndrome, and an empty record
  // ending the list.
  auto *record = machine.__reserved;
  fpsimd_context fpsimd{};
  fpsimd.head.magic = FPSIMD_MAGIC;
  fpsimd.head.size = sizeof(fpsimd);
  fpsimd.fpsr = vector.fpsr;
  fpsimd.fpcr = vector.fpcr;
  static_assert(sizeof(fpsimd.vregs) == sizeof(vector.q));
  memcpy(fpsimd.vregs, vector.q, sizeof(fpsimd.vregs));
  memcpy(record, &fpsimd, sizeof(fpsimd));
  record += sizeof(fpsimd);

  esr_context esr{};
  esr.head.magic = ESR_MAGIC;
  esr.head.size = sizeof(esr);
  esr.esr = report.syndrome;
  memcpy(record, &esr, sizeof(esr));
  (void)at;
#endif
}

// The state a handler left in its ucontext_t, applied over the state the thread stopped with.
void collect(const SignalFrame &frame, ThreadGeneralState &general, ThreadVectorState &vector) {
  general = frame.general;
  vector = frame.vector;
  const auto &context = frame.context;

#if defined(__x86_64__)
  const auto &registers = context.uc_mcontext.gregs;
  general.r8 = registers[REG_R8];
  general.r9 = registers[REG_R9];
  general.r10 = registers[REG_R10];
  general.r11 = registers[REG_R11];
  general.r12 = registers[REG_R12];
  general.r13 = registers[REG_R13];
  general.r14 = registers[REG_R14];
  general.r15 = registers[REG_R15];
  general.rdi = registers[REG_RDI];
  general.rsi = registers[REG_RSI];
  general.rbp = registers[REG_RBP];
  general.rbx = registers[REG_RBX];
  general.rdx = registers[REG_RDX];
  general.rax = registers[REG_RAX];
  general.rcx = registers[REG_RCX];
  general.rsp = registers[REG_RSP];
  general.rip = registers[REG_RIP];
  general.rflags = registers[REG_EFL];

  if (const auto *fp = context.uc_mcontext.fpregs) {
    vector.controlWord = fp->cwd;
    vector.statusWord = fp->swd;
    vector.tagWord = static_cast<uint8_t>(fp->ftw);
    vector.opcode = fp->fop;
    vector.instructionPointer = fp->rip;
    vector.dataPointer = fp->rdp;
    vector.mxcsr = fp->mxcsr;
    memcpy(vector.st, fp->_st, sizeof(vector.st));
    memcpy(vector.xmm, fp->_xmm, sizeof(vector.xmm));
  }
#elif defined(__aarch64__)
  const auto &machine = context.uc_mcontext;
  memcpy(general.x, machine.regs, sizeof(general.x));
  general.sp = machine.sp;
  general.pc = machine.pc;
  general.pstate = machine.pstate;

  // Found by its magic number, as Linux's sigreturn finds it.
  for (size_t offset = 0; offset + sizeof(_aarch64_ctx) <= sizeof(machine.__reserved);) {
    _aarch64_ctx head;
    memcpy(&head, machine.__reserved + offset, sizeof(head));
    if (!head.magic || (head.size < sizeof(head))) {
      break;
    }

    if ((head.magic == FPSIMD_MAGIC) && (head.size >= sizeof(fpsimd_context)) &&
        (offset + sizeof(fpsimd_context) <= sizeof(machine.__reserved))) {
      fpsimd_context fpsimd;
      memcpy(&fpsimd, machine.__reserved + offset, sizeof(fpsimd));
      vector.fpsr = fpsimd.fpsr;
      vector.fpcr = fpsimd.fpcr;
      memcpy(vector.q, fpsimd.vregs, sizeof(vector.q));
      break;
    }

    offset += head.size;
  }
#endif
}

// Where a faulting thread is sent: calls the handler on its own stack, then returns to the state
// the handler left in the frame.
extern "C" [[noreturn]] void desktopSignalTrampoline(int signal, siginfo_t *info,
                                                     ucontext_t *context, void *handler, int flags,
                                                     SignalFrame *frame) {
  // A handler may fault in turn, so the fault it interrupted is restored after.
  auto outer = Handled;
  Handled = {signal, programCounter(frame->general), reinterpret_cast<uint64_t>(info->si_addr)};
  if (flags & SA_SIGINFO) {
    reinterpret_cast<void (*)(int, siginfo_t *, void *)>(handler)(signal, info, context);
  } else {
    reinterpret_cast<void (*)(int)>(handler)(signal);
  }
  Handled = outer;

  ThreadGeneralState general;
  ThreadVectorState vector;
  collect(*frame, general, vector);
  threadContinue(&general, &vector);

  // Only a state the handler made unusable, such as a program counter outside user space, gets
  // here.
  static constexpr char kRefused[] = "A signal handler returned to state the kernel refused.";
  logToPort(LogLevel::kFatal, logTag(), kRefused, sizeof(kRefused) - 1);
  abort();
}

// Offers one exception to the program's handler for its signal: passes it on if there is none, and
// otherwise sends the faulting thread to the handler and resumes it.
void dispatch(const ExceptionReport &report, ExceptionHandle exception) {
  int signal;
  int code;
  uintptr_t address;
  struct sigaction action;
  if (!signalFor(report, signal, code, address) || !setSignalAction(signal, nullptr, &action)) {
    handleClose(exception);
    return;
  }

  auto *handler = (action.sa_flags & SA_SIGINFO) ? reinterpret_cast<void *>(action.sa_sigaction)
                                                 : reinterpret_cast<void *>(action.sa_handler);

  // The default or ignored: the exception goes on to the supervisor, which ends the process, as
  // Linux's default action does. Ignoring a fault would only run the instruction again.
  if (!handler || (handler == reinterpret_cast<void *>(SIG_DFL)) ||
      (handler == reinterpret_cast<void *>(SIG_IGN))) {
    handleClose(exception);
    return;
  }

  ThreadHandle thread;
  if (exceptionThread(exception, &thread) != SystemCallError::kSuccess) {
    handleClose(exception);
    return;
  }

  StackImage image{};
  auto &frame = image.frame;
  if ((threadReadState(thread, ThreadStateKind::kGeneral, &frame.general, sizeof(frame.general)) !=
       SystemCallError::kSuccess) ||
      (threadReadState(thread, ThreadStateKind::kVector, &frame.vector, sizeof(frame.vector)) !=
       SystemCallError::kSuccess)) {
    handleClose(thread);
    handleClose(exception);
    return;
  }

  // The alternate stack, if the handler asked for it and the thread is not already on it.
  auto sp = stackPointer(frame.general);
  stack_t alternate{nullptr, SS_DISABLE, 0};
  if (action.sa_flags & SA_ONSTACK) {
    size_t size = sizeof(alternate);
    if ((processReadMemory(kCurrentProcess, frame.general.threadPointer + AlternateStackOffset,
                           &alternate, &size) != SystemCallError::kSuccess) ||
        (size != sizeof(alternate))) {
      alternate = {nullptr, SS_DISABLE, 0};
    }
  }

  auto low = reinterpret_cast<uintptr_t>(alternate.ss_sp);
  auto onAlternate = (sp > low) && (sp <= low + alternate.ss_size);
  auto useAlternate = !(alternate.ss_flags & SS_DISABLE) && alternate.ss_size && !onAlternate;
  auto top = useAlternate ? (low + alternate.ss_size) : (sp - kRedZone);
  auto at = (top - sizeof(image)) & ~uintptr_t{63};

  frame.info.si_signo = signal;
  frame.info.si_code = code;
  frame.info.si_addr = reinterpret_cast<void *>(address);
  frame.context.uc_stack = useAlternate ? alternate : stack_t{nullptr, SS_DISABLE, 0};
  if (onAlternate) {
    frame.context.uc_stack = alternate;
    frame.context.uc_stack.ss_flags = SS_ONSTACK;
  }
  describe(report, frame, at);
#if defined(__x86_64__)
  image.returnAddress[1] = frame.general.rip;
#endif

  // Written through the kernel rather than stored directly, so a stack that has overflowed into its
  // guard page fails the write instead of faulting here. With nowhere to put the frame there is no
  // handler to run, and the exception goes on, as Linux ends a thread it cannot deliver to.
  size_t size = sizeof(image);
  if ((processWriteMemory(kCurrentProcess, at, &image, &size) != SystemCallError::kSuccess) ||
      (size != sizeof(image))) {
    handleClose(thread);
    handleClose(exception);
    return;
  }

  if (action.sa_flags & SA_RESETHAND) {
    struct sigaction reset = {};
    reset.sa_handler = SIG_DFL;
    setSignalAction(signal, &reset, nullptr);
  }

  // The trampoline's arguments, and the stack it starts on below the frame. It appears to have been
  // called from the faulting instruction, with the frame pointer the faulting code had, so a stack
  // trace taken in the handler goes on into the code that faulted, and through its callers where
  // they keep frame pointers. The stack pointer is not the faulting code's, so a frame that finds
  // its caller from the stack pointer alone, such as a function that keeps none, ends the walk.
  auto frameAddress = at + offsetof(StackImage, frame);
  auto state = frame.general;
  programCounter(state) = reinterpret_cast<uintptr_t>(desktopSignalTrampoline);
#if defined(__x86_64__)
  state.rsp = at + sizeof(uint64_t);
  state.rdi = static_cast<uint64_t>(signal);
  state.rsi = frameAddress + offsetof(SignalFrame, info);
  state.rdx = frameAddress + offsetof(SignalFrame, context);
  state.rcx = reinterpret_cast<uintptr_t>(handler);
  state.r8 = static_cast<uint64_t>(action.sa_flags);
  state.r9 = frameAddress;

  // The ABI has the direction flag clear at every call.
  state.rflags &= ~uint64_t{0x400};
#elif defined(__aarch64__)
  state.sp = at;
  state.x[0] = static_cast<uint64_t>(signal);
  state.x[1] = frameAddress + offsetof(SignalFrame, info);
  state.x[2] = frameAddress + offsetof(SignalFrame, context);
  state.x[3] = reinterpret_cast<uintptr_t>(handler);
  state.x[4] = static_cast<uint64_t>(action.sa_flags);
  state.x[5] = frameAddress;
  state.x[30] = frame.general.pc;
#endif

  if (threadWriteState(thread, ThreadStateKind::kGeneral, &state, sizeof(state)) !=
      SystemCallError::kSuccess) {
    handleClose(thread);
    handleClose(exception);
    return;
  }

  handleClose(thread);
  exceptionResolve(exception, ExceptionResolution::kResume);
}

// The dispatcher: serves the process's exception stage, so its own exceptions skip it and reach
// the supervisor rather than waiting for itself. It allocates nothing once running and takes no
// lock a faulting thread could hold.
void *serve(void *) {
  // The thread-local offset, measured on this thread, whose pointer the kernel reports like any
  // other.
  ThreadGeneralState self;
  ChannelHandle channel;
  PortHandle port;
  if ((threadReadState(kCurrentThread, ThreadStateKind::kGeneral, &self, sizeof(self)) !=
       SystemCallError::kSuccess) ||
      (exceptionChannelCreate(kCurrentProcess, ExceptionStage::kProcess, 0, kCurrentThread,
                              &channel) != SystemCallError::kSuccess) ||
      (portCreate(&port) != SystemCallError::kSuccess)) {
    static constexpr char kUnserved[] = "Signal handlers cannot be served.";
    logToPort(LogLevel::kError, logTag(), kUnserved, sizeof(kUnserved) - 1);
    startedAs(StartState::kFailed);
    return nullptr;
  }

  AlternateStackOffset = reinterpret_cast<uintptr_t>(&AlternateStack) - self.threadPointer;
  startedAs(StartState::kServing);

  for (;;) {
    for (;;) {
      ExceptionReport report;
      size_t size = sizeof(report);
      HandleInfo handles[1];
      size_t count = 1;
      if (channelRead(channel, &report, &size, handles, &count) != SystemCallError::kSuccess) {
        break;
      }

      auto exception = ExceptionHandle(static_cast<uint64_t>(handles[0].handle));
      if ((size != sizeof(report)) || (count != 1)) {
        if (count) {
          handleClose(handles[0].handle);
        }
        continue;
      }

      dispatch(report, exception);
    }

    // Drained, so the next message rises the edge.
    if (objectWaitAsync(channel, port, 0, kSignalReady, kWaitOnce) == SystemCallError::kSuccess) {
      PortPacket packet;
      size_t taken = 1;
      portWait(port, &packet, &taken, kDeadlineNever);
    }
  }
}
} // namespace

bool faultBeingHandled(uint64_t fault[2]) {
  if (!Handled.signal) {
    return false;
  }

  fault[0] = Handled.pc;
  fault[1] = Handled.address;
  return true;
}

bool synchronousSignal(int signal) {
  switch (signal) {
  case SIGSEGV:
  case SIGBUS:
  case SIGILL:
  case SIGFPE:
  case SIGTRAP:
    return true;
  default:
    return false;
  }
}

void startSignalDispatcher() {
  // Every caller waits for the start, including one that finds it already begun by another thread.
  auto waitForStart = [] {
    pthread_mutex_lock(&StartLock);
    while (Starting == StartState::kStarting) {
      pthread_cond_wait(&StartDone, &StartLock);
    }
    pthread_mutex_unlock(&StartLock);
  };

  if (Started.exchange(true)) {
    waitForStart();
    return;
  }

  // Small: it calls nothing deep, and its frames are the size of one exception's state.
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, 64 * 1024);

  pthread_t thread;
  if (pthread_create(&thread, &attributes, serve, nullptr)) {
    static constexpr char kNotStarted[] = "The signal dispatcher could not be started.";
    logToPort(LogLevel::kError, logTag(), kNotStarted, sizeof(kNotStarted) - 1);
    pthread_attr_destroy(&attributes);
    startedAs(StartState::kFailed);
    return;
  }

  pthread_detach(thread);
  pthread_attr_destroy(&attributes);
  waitForStart();
}

int setAlternateStack(const stack_t *stack, stack_t *previous) {
  // On it now if this function's frame is inside it.
  auto here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  auto low = reinterpret_cast<uintptr_t>(AlternateStack.ss_sp);
  auto onIt = !(AlternateStack.ss_flags & SS_DISABLE) && (here > low) &&
              (here <= low + AlternateStack.ss_size);

  if (previous) {
    *previous = AlternateStack;
    if (onIt) {
      previous->ss_flags = SS_ONSTACK;
    }
  }

  if (!stack) {
    return 0;
  }

  if (stack->ss_flags & ~SS_DISABLE) {
    return EINVAL;
  }
  if (onIt) {
    return EPERM;
  }

  if (stack->ss_flags & SS_DISABLE) {
    AlternateStack = {nullptr, SS_DISABLE, 0};
    return 0;
  }

  if (stack->ss_size < MINSIGSTKSZ) {
    return ENOMEM;
  }

  AlternateStack = *stack;
  AlternateStack.ss_flags = 0;
  return 0;
}
} // namespace desktop::base
