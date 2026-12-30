# SSH

Other computers can log in to this one with SSH while **Remote Login** is on. Settings'
[Remote Login page](../apps/settings/README.md#remote-login) turns it on and holds the keys that may
log in, which the [Policy service](policy.md#remote-login) keeps. It is off until then, and while it
is off nothing listens.

```sh
ssh laptop                      # a shell on a terminal
ssh laptop make -C project      # one command
scp notes.txt laptop:           # and what runs one there: scp, sftp, rsync, Git
git clone laptop:project
ssh -L 8000:localhost:8000 laptop   # a port of the laptop's
ssh -t laptop tui               # its windows, as text
ssh -t laptop run sysinstall    # a system program, for a key that may start them
```

The client's user name is not looked at: the computer has one person. A login runs under the sandbox
profile of the key that made it, in a [remote session](../library/loader.md#remote-sessions), so it
has no cameras or microphones whatever the profile gives, and nothing it does shows a sheet. What
would ask the person fails, and commands say "Answer this at the computer."

## The programs

| Program | What it does | What it can reach |
|---|---|---|
| [SshServer](ssh/server.cpp) | Listens on port 22, passes bytes on, asks the Policy service about keys, and starts and ends the other two | The local network, its own key in the [key agent](keys.md#application-keys), and starting programs under a profile |
| [SshLogin](../ports/openssh/server/sshlogin.c) | Speaks SSH with a client until it has logged in | Two sockets to SshServer, and 64 MB of memory: no service, file or network |
| [SshSession](../ports/openssh/server/sshsession.c) | Speaks SSH with a client that has, and holds its terminals | What the key's profile gives |

The last two are OpenSSH's own server code with new `main` functions
([the port](../ports/openssh/README.md#the-server)). Each connection has one of them at a time, and
a thread in SshServer ([connection.h](ssh/connection.h)), which passes the client's bytes to it over
a [local socket](local-sockets.md) and reads none of them.

What the two ask of SshServer comes over a second socket, in the messages of
[protocol.h](ssh/protocol.h). SshLogin is taken to be under the control of whoever is connected, so
SshServer believes none of what it says:

- **Signing with this computer's key.** Only something as long as a key exchange's hash, once per
  login. It names the connection from then on.
- **Whether a key may log in** is the Policy service's answer (`Policy.admitRemoteKey`), which
  compares the key as bytes with those it keeps, or says that
  [a computer is being added](#adding-a-computer).
- **Whether the client holds the key.** SshServer checks the signature itself, with OpenSSH's code,
  and only for a key that may log in or be added. What is signed has to be a request to log in with
  that key on the connection it signed the hash of (`readLogin` in [guard.h](ssh/guard.h)).

Once a client has logged in, SshLogin hands over the connection's keys and counters, SshServer ends
it, and SshSession goes on where it stopped, on the same socket. SshServer starts SshSession as a
[profile launch](../library/loader.md#sandbox-profiles), so SshSession and everything it starts are
bounded by the profile. A program may own the terminal it reads and still not leave that bound.

A session's environment begins with `initialEnvironment` in the `system.boot` settings, as an
[opened program's](../library/loader.md#opened-programs) does. `PATH` is the
system's programs and then the folder of each application in `/User/Apps`, so that a command given
to `ssh` finds what a Terminal's shell would. The client sets `TERM`, `COLORTERM`, `LANG` and `LC_*`.

A program ends its line with a line feed alone, which this system's
[terminals](terminal.md#pseudoterminals) take for a new line, so SshSession sends a carriage return
before each on a terminal.

**Files.** `scp` and `sftp` are served by OpenSSH's `sftp-server`, which SshSession starts as it
starts a command, so they reach the files the key's profile shows.

**Forwarded ports.** SshSession makes the connections `ssh -L`, `-D` and `-J` ask for and listens on
the ports `ssh -R` does, so they reach what the key's profile reaches. A port `-R` opens is on this
computer's loopback alone.

## A second terminal

A session is bounded by its key's profile, and some programs do what no profile gives. `tui` drives
other applications' windows, which a program may do only when it is
[opened as itself](open.md#opening-an-application), and a program opened from a shell on the desktop
gets a Terminal's window of its own. Someone logged in would not see that window, so in a remote
session the Open service gives the program a second terminal over the connection instead. This is
what `tui` does, typed at a session's prompt or given to `ssh -t`, and it works for every program the
launcher starts in a Terminal.

1. The Loader refuses the launch with `kRemote`, since the program would need a Terminal's window.
2. The Open service asks SshServer for a terminal (`Ssh.terminal`, for a caller given
   `ssh:terminal`), and SshServer asks SshSession, which opens one over the terminal the client last
   opened or typed at.
3. The program starts on it as itself, bounded by its own declaration, and hears of Ctrl-C, the
   terminal's size and a lost connection. The caller is told it runs there (`attached`) and waits.
4. When every program on it has ended, the client's terminal is the shell's again.

The program that asked chooses nothing but which application opens. It cannot type into the second
terminal, read it or pass arguments. What it could do is have the client's terminal type for it, since
a terminal answers questions written to it in what looks like typing, so
[settling.h](ssh/settling.h) and [second.cpp](../ports/openssh/server/second.cpp) keep that apart:

- **What the shell writes is held back** from the moment the terminal is asked for until it is given
  back.
- **Everything asked earlier is answered first.** SshSession turns off the modes that make a terminal
  report something, moves the cursor to places chosen at random and asks where it is. A terminal
  answers in order, so once those places come back nothing older is on its way. All it sent until
  then is dropped.
- **Typing meant for the shell is dropped**, for half a second after the program first shows
  something.

A client's terminal that does not answer within 10 seconds gets no program, and neither does a login
without a terminal: `ssh laptop tui` needs `-t`. One terminal has one second terminal at a time.

A [profile](../library/loader.md#sandbox-profiles) without `open`, such as `Agent`, opens nothing.

## Run

`run`, as the whole command given to `ssh -t`, starts a program as itself on the session's terminal, as
the [launcher's](../apps/shell/launcher.md) Run row does on the desktop:

```sh
ssh -t laptop run sysinstall
```

It gives the program its arguments, which `tui` and the launcher's entries never take from anyone, so
it is for a key that **can start system programs**, which is off for a new key and confirmed on the
[trusted path](windows.md#the-trusted-path). SshSession passes the command to SshServer in place of
starting a shell, and SshServer looks at what the key may do and has the Open service start it
(`Open.remoteCommand`, for a caller given `open:remote`). Nothing that runs in the session has a say in
it: `run` is not a program there.

The words are split as the Run row splits them: at spaces, with double quotes and backslashes, and
nothing else expanded. The login ends with the program's status, 126 for a key that may not or a
program that could not be started, and 127 for one that is not there. An installed application that has
not been [reviewed](policy.md#the-review-sheet) has to be opened at the computer first.

## Who may connect

SshServer declares `network:local`, so the [network service](network.md#reach) gives it no
connection from the internet, whatever a router passes on. The local network and
[VPNs](network.md#tunnels) may connect, or with **From VPNs only**, VPNs alone. Turning that on ends
the sessions that came another way. While the local network may connect, SshServer announces
`_ssh._tcp` there, and other computers reach this one by its [local name](network.md#local-names), as
in `ssh desktop.local`.

- **This computer cannot log in to itself.** A connection from one of its own addresses is refused,
  Linux's included. Whatever may reach a port here and use a key could otherwise get everything the
  key's profile gives. For the same reason a key this computer's key agent holds cannot be added.
- **Failing costs time.** After three connections from an address that did not log in, the next wait
  a second, then twice as long each time up to a minute, until the address logs in or ten minutes
  pass. An IPv6 address counts with the rest of its /64.
- **Limits.** Four connections from one address, and sixteen in all, may be open without having
  logged in. Each has two minutes to.

Only public keys log in: there is no password and no keyboard prompt. The client's key agent is not
forwarded here.

## Keys

This computer's own key is made the first time Remote Login is on, held by the key agent, and kept
on the user volume, so the computer has one key whichever system is booted. SshServer cannot read
it, only have the agent sign with it. Settings shows its fingerprint, which a client shows before it
connects for the first time.

### Adding a computer

A key is added from its `.pub` file, or by having the other computer offer it: choose **Add a
Computer** in Settings and run `ssh` there within two minutes. Once the client has shown that it
holds the key, SshServer passes the key to the Policy service, which
[asks the person](policy.md#adding-a-computer), and `ssh` says "Allow this login on that computer's
screen." It is logged in when they agree and refused when they do not. They have two minutes, and
the sheet closes if `ssh` is stopped.

Only while a computer is being added does SshServer check a signature by a key nobody has added.

### After a restart

Once a password is set, the agent's store is [encrypted](keys.md#the-store), so after a restart
nobody can log in until the password has been typed at the computer. From then on they can, while
the screen is locked too.

## Sessions

`Policy.remoteSession` tells the Policy service who is logged in for as long as they are. It shows
them on the Remote Login page and, while there are any, in a
[bar item](policy.md#who-is-logged-in), each with an End button. Ending a session, removing its key
and turning Remote Login off all end SshSession, and close its terminals, which ends the shell and
what runs in the foreground. A program the session left in the background goes on.

## Staying awake

A computer that sleeps cannot be logged in to, so SshServer
[holds it awake](power.md#holding-the-machine-awake), as [awake.h](ssh/awake.h) decides:

- **Plugged in**, or without a battery, for as long as Remote Login is on. **Stay awake when plugged
  in** on the Remote Login page turns this off (`awakeForRemoteLogin` in `system.power`).
- **Whenever a session was used** in the last 15 minutes, on the battery too. Typing counts, as does
  whatever else the client sends a program or a forwarded port. SshSession says so, since keepalives
  look the same from outside. What a program prints does not count.

The screen goes dark on its own time, and closing the lid still sleeps.

## Testing

`useSshServer` in [sshserver.cpp](../apps/testsuite/sshserver.cpp) has the build machine log in to
the guest. `tools/run.py test` forwards a port to the guest's port 22 and serves a throwaway key,
and [sshlogin.py](../tools/sshlogin.py) does what the suite asks for with the build machine's `ssh`.
The suite writes what the sheets would keep. For a login on a terminal that script answers where its
cursor is, as a terminal does. A build machine without `ssh` skips it, and one without
`rsync` skips that part. The `ssh guard` host test checks who is refused, the waits, what a client has
to sign, when the computer is held awake and what shows that a terminal has answered.

`head -c 500000000 /dev/zero` over a login from the build machine came at 132 MB/s and went the
other way at 175 MB/s, and plain HTTP into the same guest at 237 MB/s: a production x86_64 build
under KVM with QEMU's user network, on 2026-12-28.

To log in to a driven machine:

```sh
tools/drive.py start x86_64 --forward 2222:22
ssh -p 2222 localhost
```
