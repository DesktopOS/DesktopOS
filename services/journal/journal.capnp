@0xb520a3f836724c31;

# Where logs go once they are written: the kernel keeps everything written to its debug port, kernel
# and user space alike, and the Journal copies that text to wherever it is kept. See
# services/output.md.
interface Journal {
  # Returns once everything written to the kernel's debug port before this call is stored durably,
  # or immediately when there is nowhere to store it. A program wanting its own earlier lines stored
  # calls logSync in <base/log.h>, which first waits for the Logger to write them.
  sync @0 () -> ();
}
