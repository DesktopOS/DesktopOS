@0x8068a99d1c8d0157;

using Rpc = import "/base/rpc/desktop.capnp";

# Linux in a virtual machine. See services/machines.md.
interface Machines {
  # A command in the Linux guest, which is started if it is not running. `session` is a stream of
  # bytes to the agent's command port, on which the caller sends Start first
  # (services/machines/agent.md). `status` is kNotFound when the Linux component is not installed,
  # kNoCall when this computer cannot run virtual machines, and otherwise why the guest could not
  # start; `session` is there only on success.
  run @0 () -> (status :Int64, session :UInt32 $Rpc.handle(channel));
}

# What a monitor asks the Machines service, on the channel it was started with.
interface MachineHost {
  # The guest, which `payer` pays for, and what to start in it: the kernel's and the system image's
  # pages and sizes, and how many processors and bytes of memory to give it. Asked once. `status`
  # is guestCreate's answer or why the files could not be read, and the handles are there only if
  # it is kSuccess.
  start @0 (payer :UInt32 $Rpc.handle(process))
      -> (status     :Int64,
          guest      :UInt32 $Rpc.handle(any),
          memory     :UInt32 $Rpc.handle(vmar),
          kernel     :UInt32 $Rpc.handle(pageset),
          kernelSize :UInt64,
          image      :UInt32 $Rpc.handle(pageset),
          imageSize  :UInt64,
          processors :UInt32,
          bytes      :UInt64);

  # The next command's session, answered when someone runs one. Its far end is a caller of
  # Machines.run.
  next @1 () -> (session :UInt32 $Rpc.handle(channel));

  # Asks to end the guest, which has had no session for a while, having taken `received` sessions
  # from `next`. `granted` is false when more were given; once it is true, no more are.
  stop @2 (received :UInt64) -> (granted :Bool);
}
