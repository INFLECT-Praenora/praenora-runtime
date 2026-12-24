# ADR-0053: A module host removes its temporary directory when its runtime is gone

- Status: Proposed
- Date: 2026-12-24
- Supersedes: none
- Superseded by: none
- Amends: [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md) (a runtime that is
  killed no longer leaves the module host's temporary directory behind)

## Context

A module host under the restricted sandbox profile has a temporary directory of its own,
`praenora-module-host-XXXXXX`, which the runtime makes and, once the module host has ended, removes
([ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md)). A runtime that is killed
removes nothing, and ADR-0039 accepted that the directory then stays until the system cleans its
temporary directory
([issue #40](https://github.com/INFLECT-Praenora/praenora-runtime/issues/40)). That takes no
`kill -9`: a second Ctrl+C ends the `praenora` tool at once too.

The module host outlives such a runtime for a moment. Its end of the channel reaches the end of the
stream, it notices whatever its module is doing, and until now it ended at once. The profile lets it
write in the directory, so it can remove it.

Only macOS has the profile in this version, so only there does a module host have such a directory.

## Decision

- **The module host removes its directory when its runtime is gone.** When the channel ends or
  breaks, the module host first removes its temporary directory, as the runtime removes it (rights
  given back, no symbolic link followed), and then ends. When the runtime asks it to exit, nothing
  changes: that runtime is alive, waits for the exit, removes the directory itself and logs what it
  cannot remove (`module_host.directory_left`).
- **It knows the directory from its start.** The runtime passes the directory as the module host's
  second argument, after its own process id, and no longer in the load. A runtime that is killed
  before or during the handshake then leaves nothing either. The module host takes only an absolute
  path named as the runtime names these directories, since it removes it with everything in it.
- **The module runs on meanwhile.** Its threads cannot be stopped safely. While something is left
  in the directory, which the module may still write in, the removal is tried again, at most 50
  times, 10 ms apart; and the process ends after 10 seconds, however far the removal has come.
- **Linux keeps `SIGKILL`** on the runtime's death (`PR_SET_PDEATHSIG`): a module host there has no
  directory to remove. A restricted profile for Linux (OQ-31) has to replace that signal, for a
  module host with a directory, by something that leaves it time to remove it.

The specification is [process-isolation.md](../specs/process-isolation.md#the-restricted-profile).

### Builder notes (Proposed)

- Every way the module host ends itself once it has its channel goes through one function
  (`end_process()`, `module_host_server.cpp`), but the answer to the request to exit. The call
  thread fails to write its result just when the reader thread sees the end of the channel: the
  first of them removes the directory and ends the process, and the other waits, or it would end
  the process in the middle of the removal.
- The 10 seconds are `alarm()`, whose signal ends the process also when the removing thread is
  stuck (in the allocator, whose lock the module may hold, or in the file system). The signal is
  ignored first, which discards one that a timer of the module's left pending, and then given its
  default disposition. The limit is longer than the 5 seconds a runtime that is alive gives a module
  host whose channel has ended: that runtime then kills it, and removes the directory itself. For
  that the module host shuts its end of the channel down before it removes anything.
- `SIGPIPE` is ignored from the start of the removal: the module shares the runtime's standard
  output, and what it prints once the reader of that is gone too must not end the process.
- ADR-0039 rejected settings on the command line for the profile, since a failure to apply it would
  have no channel to be reported on. That does not touch the directory: nothing about it is applied
  or can fail at the start, and the profile is still applied at the start of the load.
- A module host of an earlier build takes one argument, and ends when it is given two. A runtime
  that meets one under the restricted profile then reports the reason `handshake`, not `build`.

## Alternatives considered

- **The next runtime removes directories whose module host is gone.** It covers the death of both
  processes as well, but it has to tell a live module host from a dead one in a directory that other
  hosts and containers may share, where process ids say nothing, and a mistake removes the directory
  of a running module.
- **The directory in the load, as before.** The thread that reads the channel does not parse the
  load, and a runtime killed before it has sent it leaves a directory that the module host never
  heard of.
- **Removing the directory on the request to exit too.** The runtime bounds that exit by the
  lifecycle timeout, so a large directory would turn an ordinary end into a killed module host with
  a warning.

## Consequences

- A runtime that is killed, crashes or ends without its teardown leaves no module host's directory
  behind.
- A module host with a directory may outlive its runtime by the time the removal takes, 10 seconds
  at most, and its module runs until then.
- A directory can still stay, in the cases that
  [the specification](../specs/process-isolation.md#the-restricted-profile) lists: among them the
  death of both processes, a removal that does not end in time, and a runtime killed as it makes or
  removes the directory itself.
- The temporary work root of a run without an output directory, `praenora-run-XXXXXX`
  ([ADR-0050](ADR-0050-module-directories.md)), is the runtime's own, and a runtime that is killed
  still leaves it.

## References

- [docs/specs/process-isolation.md](../specs/process-isolation.md#the-module-host)
- [ADR-0037](ADR-0037-process-isolation-of-module-instances.md): process isolation of module
  instances
- [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md): a restricted sandbox profile
  for module hosts
- [docs/open-questions.md](../open-questions.md) (OQ-31)
