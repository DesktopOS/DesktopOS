## Documentation
- Describe current behavior. Verify API names, error codes, ordering, and limitations against the implementation before documenting them.
- Keep one authoritative explanation per topic and link to it. Prefer source links over duplicated implementation inventories and counts that change as code grows.
- Update affected comments and markdown with the implementation. Check for claims that a feature is absent, unfinished, or planned when adding it.
- Check in documentation of what is built. Write proposals and plans as artifacts, not files in the repository. Once something is built, document the resulting contracts and any still-relevant decisions or limitations in the repository.
- Label the proposals still in the repository as proposals. Replace completed phase plans and checklists in them the same way; git records the history.
- Qualify guarantees and performance claims; give measurements a command, configuration, and date.
- Don't note what has not been tried, tested or measured, in documentation, comments or anything a user reads. Say what the code does and what is known not to work, in broad strokes; tell the user in chat what you could not test.
- Don't explain why something changed from the way it used to be.
- Fix existing comments when you encounter any that are out of date or need improvement.

## UI text
- This covers what a person reads from first-party software: labels, tooltips, settings titles and descriptions, dialogs, status and error messages, and command-line help and output. Logs are for developers and are not covered.
- Use the fewest words that are still clear. A label names its control. Add a tooltip or description only when it says something the label does not, and keep it to one sentence or a fragment.
- Say what something does, not how it is implemented or why it was designed that way.
- Keep what the reader acts on and cannot infer: units, ranges, defaults, formats, an example value, a shortcut, when a change takes effect, and what is lost or exposed.
- The reader is a power user. Technical terms and detail are fine where they are the point, in conventional words (computer, password, boot partition) and not coined ones. Do not name source paths, identifiers or internal mechanisms.
- End a sentence when the statement is made. Do not append a clause that justifies or elaborates: "x, for y", "x, so y", "x, which y", "as y does", "rather than y". A fact worth keeping gets its own sentence.
- An error says what failed, then what to do if there is something to do: "Could not save the file: the volume is full." Use the usual wording for usual cases: "Wrong password.", "The passwords do not match.", "This cannot be undone."
- Command-line help is a synopsis, then one line per command or option as an imperative fragment ("list the mounted shares"), with defaults in parentheses.

## Units
- Write sizes in KB, MB, GB and TB, not KiB, MiB, GiB or TiB. This covers UI text, logs, comments, documentation and identifiers.

## Commits
- Commit changes to master once you're done.
- Write a description to accompany the commit.
- Prefer splitting larger work into phases that can be tested and committed separately.

## Submodules
- The submodules under `external` are kept at depth one, without their history. Populate them with `tools/submodules.py`, which fetches each at depth one, and of their own submodules only those the build reads. A `git submodule update` without `--depth 1` fetches the whole history of any submodule whose pinned commit is not its default branch's tip, and one with `--recursive` all of Boost's libraries and OpenSSL's test suites.
- To move one, fetch the new commit or tag at depth one before checking it out: `git -C external/<name> fetch --depth 1 origin <commit>`, or `origin tag <tag>`. `git fetch --unshallow` brings back the history when it is needed.

## Ports
- Third-party software is ported in the sibling checkout `../DesktopOS-Ports`, built against this repository's SDK (`library/sdk.md`). Read its `AGENTS.md` before working on a port; it governs work there, including how upstream changes become patches. Commit each repository separately.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.
- A compatibility layer that lets third-party code compile unmodified may define the namespaces that code expects, such as Chromium's `base` for the decoders in `library/media-proposal.md`.

## Testing
- When debugging something that only reproduces on real hardware, minimize round trips by batching every useful change and piece of instrumentation into each build, and skip extensive QEMU testing in between. Don't commit temporary debug code or logging. Once the issue is resolved, commit the fix and anything with lasting debugging value, and discard the rest.
- Test on the build machine's own architecture, which QEMU runs on its processor: x86_64 under KVM on a Linux PC, and aarch64 under HVF on an Apple silicon Mac. The commands below write it as `<arch>`. Emulating the other architecture takes several times as long.
- `tools/run.py test <arch> --headless` is how to validate a change: it builds the test media, boots them with no window, prints the debug console, and exits non-zero if a suite fails or the kernel panics.
- While iterating, `--tests <names>` runs only the named suites (`apps/testsuite/README.md#running-some-tests`). Finish with a whole run before committing.
- Run the host tests as well before committing: `meson test -C build/<arch>`, while no other build is using that directory. On Linux, Meson is in `.venv/bin`, which has to be on `PATH`.
- Runs of the two architectures, and a run of one beside a build of the other, share no files, so on a machine with the processors and memory for both, such as the 18-core, 64 GB Linux PC, do them at the same time rather than one after the other. On a 16 GB Mac, run one at a time.
- Run the other architecture as well when the change is likely to behave differently between them: code under `kernel/arch` or conditional on the architecture, assembly, page tables, interrupts, timers, barriers and atomics, boot, a driver or device only one architecture has, and the toolchain or runtimes.
- A change that leaves the build's contents alone, such as documentation, needs no test run.
- Without `--headless` the same command opens a window and never exits, so only a person can run it.
- `tools/run.py production <arch>` builds and boots the product instead: no DBG, and the shell rather than the test suite.
- A headless test run ends by stopping the machine through the Power service, and passes only if it does. `--power restart` ends the same suite with a restart instead, and on x86_64 boots the same machine again to check the restarted boot's log survived (`kernel/boot.md#the-kept-log`); run it only for a change to the Power service (`services/power.md`), the stop and restart paths or the kept log, which has to pass both. `--power none` ends with the suite starting a shell. `tools/run.py test x86_64 --headless --lockup soft` (and `hard`) hangs a processor and checks the lockup watchdog panics, the machine restarts (`soft` by the panic itself, `hard` by the hardware watchdog) and the next boot reads the panic (`kernel/watchdog.md`); run both for a change to either watchdog or to how a panic ends. `--lockup check` raises a machine check exception instead; run it for a change to how the kernel takes those.
- `tools/run.py test <arch> --headless --tests guests` tests virtual machines (`kernel/guests.md#testing`). Run it for a change to guests, or to what the kernel does on the way into and out of one. A whole run includes it on x86_64 under KVM, where it tests the back end of the processor the build machine has, Intel's or AMD's, and on aarch64 where QEMU gives the machine EL2, as it does on an M3 or later. Where QEMU emulates x86_64, a whole run skips it, and it needs `--command-line smp=1`, which tests AMD's back end alone.
- `tools/run.py test <arch> --headless --tests linux` runs commands in Linux in a virtual machine (`services/vms.md#testing`). Where QEMU emulates x86_64, add `--command-line smp=1`. It needs `./ports.py install linux --mode test --arch <arch>` in `../DesktopOS-Ports` after the test media are built, and skips itself without. Run it for a change to VmManager, VmWorker, `linux`, or the Linux port, and on x86_64 as well for a change to VmWorker's x86_64 part. Its check that Linux grows skips itself on the test machine's 2 GB: add `--memory 4G` for a change to how Linux's memory grows and shrinks.
- `--outputs N`, on a headless test run, gives the virtio GPU N outputs with a display plugged into each, and the suite's `useDisplay` lights each in turn, and `useOutputs` takes the second's display away and plugs it back in. Run `tools/run.py test <arch> --headless --outputs 2 --tests useDisplay,useOutputs` as well for a change to the display protocol, a driver's outputs, or how the compositor follows outputs (`services/displays.md`). `tools/drive.py --outputs N` does the same for a machine its steps drive, and its `plug` and `unplug` steps connect and take away an output's display.
- `--hardware` boots the same build with emulated real devices in place of the virtio ones: SATA disks behind AHCI, PS/2 input on x86_64 or USB input on aarch64, and a UEFI framebuffer on x86_64. Run it only for a change to those devices, their drivers, or what uses them, with the architecture whose device the change touches.
- `--iommu` puts the PCI devices behind an IOMMU: the virt board's SMMUv3, or on x86_64 AMD's unit, or Intel's with `--iommu intel` (`kernel/iommu.md#testing`). Run `tools/run.py test <arch> --headless --iommu` as well for a change to the kernel's translations or `deviceAllocate`, with the units it touches, and both of the PC's for one to its message interrupts or I/O APICs.
- `--mac` boots the aarch64 build on a stand-in for a MacBook Pro with an M1 Pro (`tools/macmodel/README.md`). Run `tools/run.py test aarch64 --headless --mac` as well for a change to what only such a machine uses: Apple's interrupt controller, serial port and watchdog, processors started from a spin table, RAM far above 4 GB, or how the kernel reads the devicetree. Add `--iommu` for a change to IOMMU page sizes or device addresses, `--iommu dart --tests iommu,iommuHeldMemory,useMacSmc` for one to its PCIe host, the IOMMUs there or the message interrupts it raises, `--hardware` for one to its built-in display, keyboard, touchpad, headphone jack or microphones, `--hardware --command-line macspeakers=1 --tests useAudio,useMicrophones,useMacSpeakers` for one to its speakers or the sound ports, `--hardware --outputs 2 --tests useDisplay,useOutputs` for one to its HDMI port or that display's driver, the same with `--wide-panel` for one to its built-in display's colors, and `--command-line smp=1` for one to how an interrupt level holds a wired line, which the self test can only check with one processor.
- Both modes are built in one directory per architecture, `build/<arch>`, and each mode's media are staged in `out/<arch>/<mode>`, which is where `run.log` and `trace.json` go (see `building.md#the-build-directories`). Inside `build/<arch>`, a plain `ninja` rebuilds both modes' media, and `ninja test-system` or `ninja production-system` one mode's. `--fresh` starts a run from the data volume the build made.
- Never run two builds in one build directory at once: ninja does not lock it, and the two corrupt `.ninja_deps` so that most of the tree rebuilds afterward. `tools/run.py`, `tools/deploy.py`, `tools/netboot.py` and `tools/publish.py` wait for each other (see `tools/buildlock.py`); a plain `ninja` does not wait, so don't start one in a directory another build may be using.
- The logger boots at `info`, so `logDebug` output is dropped unless the run passes `--command-line log=debug` (or a per-tag override; see `library/commandline.md`). The kernel's own output always reaches the captured console.
- Don't test things that are likely to change frequently and be quite dynamic, such as an exact list of settings or files on the system.
- Test UI sparingly. Make sure the fundamentals work but I will report look and feel problems to you as I use the system.
- To see the desktop or act on it, use `tools/drive.py` (its `--help` lists the steps). `tools/drive.py start <arch> --size 1280x800` boots a production machine that later step files type at, click on and photograph, and `tools/drive.py stop <arch>` ends it; `run` does all three for a fixed script. Don't start QEMU for this by hand.
- The golden images in `tools/drive` are the screen checks (`tools/drive/README.md`): run them for a change to how the desktop draws or takes input, and when it is meant to change what they show, rewrite them with `--update` and look at each. Keep them to those few.

## Measuring
- `tools/run.py test <arch> --headless --trace=<categories>` builds with tracing on, boots, and prints where the time went; `--trace` on its own means every category. It writes `trace.json` beside `run.log`.
- `tools/trace-report.py <log>` reports on a console already captured. `--tree <span>` breaks one span into what it is made of, and `--mode compare --against <log>` diffs two runs. See `library/trace.md`.

## Architecture
- Don't worry about backwards compatibility. At this time, the entire project is built out of this repo and there are no external users, so if the best solution to a problem is a breaking change, do it.
- DesktopOS owns its native UI framework and uses Skia for general drawing. See `library/ui.md` for the selected boundaries and remaining framework work.
- GPU rendering is an eventual goal. Keep scene drawing independent of CPU mappings and presentation transport. Preserve explicit resource ownership and completion boundaries; do not make CPU pixel access a requirement of future renderer APIs.
- Flag gaps or potential improvements in architecture over the course of planning and executing. It's better to fix the architecture to cleanly support what we're trying to accomplish.
- Document interesting architectural decisions in markdown files that live in appropriate locations within the code base. Likewise, feel free to modify existing documentation if you find it to be out of date.
