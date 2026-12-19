# ADR-0050: Directories of a module: a base for relative paths and a work directory per step

- Status: Proposed
- Date: 2026-12-16
- Supersedes: none
- Superseded by: none
- Amends: [ADR-0004](ADR-0004-lifecycle-functions-and-documents.md) (the create document gains
  `directories`), [ADR-0019](ADR-0019-platform-loading-rpath-dll-search.md) (an overwrite also
  removes `work/`), [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md) (the
  restricted profile also allows writes below the step's work directory)

## Context

A module that reads and writes files of its own, such as a model file that a parameter names or a
file it hands on to a later step, needs two things that the runtime does not give it
([issue #69](https://github.com/INFLECT-Praenora/praenora-runtime/issues/69)):

- **A base for relative paths.** The create document carries `pmp_version`, `step`, `capability`,
  `module` and `parameters` ([ADR-0004](ADR-0004-lifecycle-functions-and-documents.md)).
  Parameters are opaque: the runtime validates them against the manifest's `parameters_schema`
  and never reads one as a path. A relative path in them therefore resolves against the current
  directory of whoever started the runtime, which a module host inherits
  ([process-isolation.md](../specs/process-isolation.md#the-module-host)), and not against the
  configuration file's directory, against which the runtime resolves the configuration's own
  relative paths ([configuration.md](../configuration.md#paths)). A workflow that uses such a
  module has to name its files by absolute paths, and stops working when it is moved.
- **A place to write.** Nothing names a directory that a module may write in, that outlives its
  instance and that a later step can read. Under the restricted sandbox profile a module may write
  only below its module host's private temporary directory
  ([ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md)), which the runtime removes
  when the module host ends.

## Decision

- **The create document carries the directories.** The create document (`pmp-create` 0.1, changed
  in place) gains a required member `directories`, an object of three paths, each UTF-8, absolute
  and lexically normal (symbolic links are not resolved):
  - `base`: the directory against which the module resolves the relative paths of its parameters;
  - `work`: the step's own work directory, which exists when `create()` is called and below which
    the module may write anything;
  - `work_root`: the directory that holds every step's work directory; `work` is always
    `<work_root>/<step>`.

  The schema checks only that each is a non-empty string and that the object has no other member.
  No ABI function and no host API function is added: a module reads `directories` from the create
  document, as it reads its parameters.
- **The base.** In a run, `base` is the configuration file's directory, the one against which the
  runtime resolves the configuration's own relative paths. In the contract checks it is the
  directory of the test vectors file, or the manifest's directory when there are no vectors.
- **Work directories of a run with an output directory.** For an output directory `D`,
  `work_root` is `D/work` and `work` is `D/work/<step>`, for each step of the configuration. The
  runtime makes them when the run starts, after preparing the output directory and before it loads
  any provider or module, and keeps them after the run. A directory that exists already is used as
  it is (the runtime does not empty it); one that cannot be made (a file in the way, no rights)
  fails the start with `IO_ERROR`. `work/` becomes one of the files the runtime manages in an
  output directory: an overwrite removes it with `outputs/`, `trace/`, `status.json` and
  `run-record.json`, and a log file that the configuration places below it is refused, as one
  placed below the other managed paths is.
- **Work directories of a run without an output directory.** `work_root` is a private temporary
  directory, `praenora-run-XXXXXX` (for its owner only), below the real path of the system's
  temporary directory, with a directory for each step in it. The runtime removes it, with
  everything in it, once the run's teardown is over; what cannot be removed is left, with a
  warning (event `run.work_directory_left`, naming it). A runtime that is killed leaves it.
- **Work directories of the contract checks.** `work_root` is a private temporary directory,
  `praenora-check-XXXXXX`, and `work` is `<work_root>/check`, `check` being the step the checks'
  instances belong to. `work` is removed and made again, empty, before each instance is created,
  so that no instance finds what an earlier one wrote; the work root is removed when the checks
  end.
- **Files named in messages.** A module that hands a file it wrote to a later step names it by a
  path relative to the run's work root (`directories.work_root`): `a/session.rr` is the file
  `session.rr` that step `a` wrote in its work directory. An absolute path in message data would
  make the outputs of two otherwise identical runs into different output directories differ. The
  forms an `href` may take, how a receiver reads one and the rule that it checks the `sha256`
  beside it are [ADR-0052](ADR-0052-model-hrefs-and-model-files.md)'s; the runtime never resolves
  an `href` ([protocol.md](../specs/protocol.md#documents-and-schemas)).
- **The restricted profile.** A step under the restricted profile may also write below its own
  work directory, named by its real path (symbolic links resolved, as the profile needs): the
  profile's last rule becomes
  `(allow file-write* (subpath "<tmp>") (subpath "<work>") (literal "/dev/null"))`. It may not
  write below the work root itself or in another step's work directory. Reads stay allowed
  everywhere, so a later step reads what an earlier step wrote. The runtime sends the module host
  the work directory in the load request (`work_directory`, a string or null).
- **The SDKs.** The C++ SDK gains no API: the comments of `create` (`abi.h`) and of
  `CreateContext` (`module.hpp`) list `directories`, which a module parses from `create_json`. A
  Python module finds them in `CreateContext.document`. The Python test kit's `ModuleDriver` takes
  `directories`; without them it uses the current directory as the base, a temporary directory of
  its own (`praenora-driver-*`) as the work root and `<work_root>/<step>`, which it makes, as the
  work directory, and `driver.directories` gives the ones it used.
- **What does not change.** Paths never enter the run fingerprint
  ([ADR-0016](ADR-0016-reproducibility.md)), and the directories do not either. The run record
  does not name the work directories (its error records already name the output directory by a
  placeholder, [ADR-0034](ADR-0034-error-records-in-files-name-directories-by-placeholders.md)).
  The create document is in no output and not in the message trace or the timing profile, so
  neither are the directories. No version is raised: the create document's schema changes in
  place, and PMP stays 0.1.0.

### Builder notes (Proposed)

- The contract checks make their work root when the first instance is created, not when the checks
  start, so that a manifest that fails its early checks makes none. When it cannot be made, or
  `work` cannot be made empty, the checks that create an instance fail with the reason, as for any
  other problem of the module's environment, and `check_module()` throws nothing.
- Separators are left as written: neither the runtime nor the SDKs rewrite `\` as `/`, in the
  configuration's paths or in parameters, because `\` is a character of a file name on Linux and
  macOS and the runtime never reads parameters as paths. The documentation recommends `/`
  instead, which `std::filesystem` and Python read as a separator on every platform and which
  needs no escaping in YAML or JSON.

## Alternatives considered

- **A host API function that returns the directories.** Changes the ABI (a function appended to
  the host API's table) for data that a module needs only once, when it is created; the create
  document already carries the step's data and can grow without one.
- **The initialize document.** Too late for a module that opens its files in `create()`, which is
  where a module reads its parameters.
- **Setting the module host's current directory to the base.** Has no equivalent for a module in
  the runtime's process, since a process has one current directory and the steps in it may have
  different bases; a module would then resolve its paths one way in a module host and another way
  in the runtime's process.
- **Absolute `href`s in message data.** The outputs of two runs that differ only in their output
  directory would differ, so outputs could no longer be compared byte for byte across directories.
- **The runtime resolving the parameters that are paths.** Needs a way to mark a parameter as a
  path in a manifest's `parameters_schema`, and would let the runtime hash the files such
  parameters name. Deferred: it is separate work, and `base` serves a module until it is done.

## Consequences

- A workflow and its files can be moved together: a module resolves the relative paths of its
  parameters against the configuration file's directory, as the runtime resolves the
  configuration's own.
- A step can leave files for a later step in its work directory, and name them in its messages by
  `href`s relative to the work root, also under the restricted profile. With an output directory
  the files stay after the run, next to its outputs; an overwrite removes them.
- Every module receives `directories`, also one that does not need them; a module that does not
  read them is not affected.
- Open: files named by parameters do not enter the run fingerprint. A run whose model file changed
  under the same relative path has the same fingerprint; marking parameters as paths and hashing
  what they name is not decided here.
- Open: on Windows a step id that is a reserved device name (`con`, `nul`, `aux`, `prn`, `com1`
  and the like) cannot be a directory name, so its work directory cannot be made and the start
  fails with `IO_ERROR`. Validation does not refuse such step ids, and the runtime does not work
  around them.

## References

- [Issue #69](https://github.com/INFLECT-Praenora/praenora-runtime/issues/69): a base directory for
  relative paths in parameters, and a directory to write in
- [docs/specs/protocol.md](../specs/protocol.md#create-document): the create document
- [ADR-0004](ADR-0004-lifecycle-functions-and-documents.md),
  [ADR-0016](ADR-0016-reproducibility.md),
  [ADR-0024](ADR-0024-contract-checks-and-test-vectors.md),
  [ADR-0034](ADR-0034-error-records-in-files-name-directories-by-placeholders.md),
  [ADR-0037](ADR-0037-process-isolation-of-module-instances.md),
  [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md)
- [docs/configuration.md](../configuration.md#paths),
  [docs/specs/process-isolation.md](../specs/process-isolation.md#the-restricted-profile),
  [docs/specs/reproducibility.md](../specs/reproducibility.md#output-files)
