# SSH

Other computers can log in to this one with SSH while **Remote Login** is on. Settings'
[Remote Login page](../apps/settings/README.md#remote-login) turns it on and holds the keys that may
log in, which the [Policy service](policy.md#remote-login) keeps. It is off until then, and while it
is off nothing listens.

```sh
ssh laptop                      # a shell on a terminal
ssh laptop make -C project      # one command
rsync -a project laptop:        # and what runs one there: rsync, Git
git clone laptop:project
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
  compares the key as bytes with those it keeps.
- **Whether the client holds the key.** SshServer checks the signature itself, with OpenSSH's code,
  and only for a key that may log in. What is signed has to be a request to log in with that key on
  the connection it signed the hash of (`readLogin` in [guard.h](ssh/guard.h)).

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

## Who may connect

SshServer declares `network:local`, so the [network service](network.md#reach) gives it no connection from
the internet, whatever a router passes on. The local network and [VPNs](network.md#tunnels) may
connect, or with **From VPNs only**, VPNs alone. Turning that on ends the sessions that came another
way.

- **This computer cannot log in to itself.** A connection from one of its own addresses is refused,
  Linux's included. Whatever may reach a port here and use a key could otherwise get everything the
  key's profile gives. For the same reason a key this computer's key agent holds cannot be added.
- **Failing costs time.** After three connections from an address that did not log in, the next wait
  a second, then twice as long each time up to a minute, until the address logs in or ten minutes
  pass. An IPv6 address counts with the rest of its /64.
- **Limits.** Four connections from one address, and sixteen in all, may be open without having
  logged in. Each has two minutes to.

Only public keys log in: there is no password, no keyboard prompt and no agent forwarding.

## Keys

This computer's own key is made the first time Remote Login is on, held by the key agent, and kept
on the user volume, so the computer has one key whichever system is booted. SshServer cannot read
it, only have the agent sign with it. Settings shows its fingerprint, which a client shows before it
connects for the first time.

Once a password is set, the agent's store is [encrypted](keys.md#the-store), so after a restart
nobody can log in until the password has been typed at the computer. From then on they can, while
the screen is locked too.

## Sessions

`Policy.remoteSession` tells the Policy service who is logged in for as long as they are. It shows
them on the Remote Login page and, while there are any, in a
[bar item](policy.md#who-is-logged-in), each with an End button. Ending a session, removing its key
and turning Remote Login off all end SshSession, and close its terminals, which ends the shell and
what runs in the foreground. A program the session left in the background goes on.

## Testing

`useSshServer` in [sshserver.cpp](../apps/testsuite/sshserver.cpp) has the build machine log in to
the guest. `tools/run.py test` forwards a port to the guest's port 22 and serves a throwaway key,
and [sshlogin.py](../tools/sshlogin.py) does what the suite asks for with the build machine's `ssh`.
The suite writes what the sheets would keep. A build machine without `ssh` skips it, and one without
`rsync` skips that part. The `ssh guard` host test checks
who is refused, the waits, and what a client has to sign.

To log in to a driven machine:

```sh
tools/drive.py start x86_64 --forward 2222:22
ssh -p 2222 localhost
```
