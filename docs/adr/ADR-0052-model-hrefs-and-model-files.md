# ADR-0052: The forms of a model href, and model files as workflow inputs

- Status: Proposed
- Date: 2026-12-17
- Supersedes: none
- Superseded by: none
- Amends: [ADR-0050](ADR-0050-module-directories.md) (the forms of an `href` and the rule that a
  receiver checks its `sha256`), [ADR-0022](ADR-0022-target-data-intake.md) (a third input source,
  `model-files`)

## Context

`pmp.model-set@0.1.0` (`models[] {id, href, sha256}`) and `pmp.candidate-set@0.1.0`
(`candidates[].model {href, sha256}`) refer to a model by `href` and `sha256`
([starting-workflow.md](../specs/starting-workflow.md#message-types)). Two kinds of module need
this to work end to end: one that receives model files a user gives to a run (a proposing step that
receives them as a model set), and one that makes models, writes them to disk and hands a later
step an `href` to each (in a candidate set).

Only part of this was specified. [ADR-0050](ADR-0050-module-directories.md) says that a relative
`href` names a file relative to `directories.work_root`. Nothing said what other forms an `href`
may take, nor who checks `sha256`, and a model set that a user writes had nowhere to point: the work
root holds only what steps wrote. The module developer guide asked for no file I/O in algorithm
code, and also let a module read the files that an input's `href` names. The runtime services
(`praenora.simulation@0`, `praenora.sim-core@0`, `praenora.model-conversion@0`) take model text,
never a path, so a module always turns an `href` into bytes itself.

## Decision

### The forms of an `href`

An `href` in a model set (`models[].href`) or a candidate set (`candidates[].model.href`) is
exactly one of the following, and in either form holds no line break (U+000A or U+000D):

- **A relative path**, resolved against `directories.work_root`: one or more segments separated by
  `/`, none of them empty, `.` or `..`, none containing `\` or U+0000, each at most 255 bytes of
  UTF-8, and no `:` in the first segment, so that neither a URI scheme nor a Windows drive can be
  read into it; the whole `href` is at most 4096 Unicode characters. It is a path in UTF-8, not a
  percent-encoded URI reference: `a/model 1.xml` names the file `model 1.xml`, and `%20` is three
  characters. The receiver reads `<work_root>/<href>` (C++: `work_root / fs::u8path(href)`; Python:
  `os.path.join(work_root, href)`).
- **A `data:` URI** (RFC 2397): `data:` in lower case, an optional media type and parameters of at
  most 256 bytes, a `,`, and the data. When the last parameter before the `,` is `;base64` (ASCII
  case-insensitive), the data is base64 (RFC 4648, the standard alphabet, padding required, no
  whitespace). Otherwise a `%` and the two hexadecimal digits after it stand for one byte, a `%`
  without them is an error, and every other character stands for its UTF-8 bytes: model text may
  appear as it is, spaces and all, its line breaks escaped (`%0A`, `%0D`). The bytes are the
  decoded data. The media type is for the receiver; the runtime and the SDK's helpers ignore it.

Anything else is invalid, remote `href`s (`https:`, `s3:`, `doi:`), `file:` URIs and absolute
paths among them. The schemas of the two catalog entries admit only these two forms, edited in
place. A `not` of the pattern `[\n\r]` refuses a line break anywhere in an `href`. The forms are
told apart with `if`/`then`/`else` on the prefix `data:`: an `href` that begins with it must be a
`data:` URI, and any other a relative path. The pattern of a `data:` URI looks only at its start,
`^data:[^,]{0,256},`, so the search for a line break is the one check that runs over its data.
Any other `href` meets a second `if`/`then`/`else` on `maxLength` 4096: one within it must match
the pattern of a relative path, which bounds each segment, and a longer one is refused by
`maxLength` alone. Not `anyOf`: the validator (jsoncons) applies every branch of an `anyOf`, so the
pattern of a relative path would run over every `data:` URI, and the nested `if` keeps that
pattern, whose matching recurses over the subject in some regular expression libraries
([ADR-0047](ADR-0047-json-schema-dialects-and-validator.md)), off strings longer than the limit.
The pattern of a relative path nests no repetition in another: a negative lookahead names each way
a path can be wrong (an empty segment, a segment `.` or `..`, a `:` in the first segment, a run of
256 bytes without `/`), then a run of characters other than `\` and U+0000 takes the rest.
Since the runtime validates workflow inputs and step outputs against their message types, a
`json-document` input with a bad `href` fails with `INPUT_BINDING_INVALID` and a step output with
one fails with `OUTPUT_INVALID`.
Whether a `data:` URI's base64 or percent escapes decode is not in the schemas; the helpers report
it. The runtime still never resolves, reads or fetches an `href`, and never checks a `sha256`.

The rule on line breaks and the shape of the pattern of a relative path come from the regular
expression library of MSVC in Visual Studio 2022, which the validator uses through `std::regex` on
Windows. Its `^` and `$` also match after and before a line feed, and no ECMAScript pattern can
tell the start of a string from the start of a later line: with line breaks allowed, the schemas
could not refuse there an `href` such as `x\ndata:,y`, which that library takes for a `data:` URI
by its second line. With none allowed, a pattern means the same with that library as with any
other. The library also matches a repetition nested in another by recursion, a level for each
repetition, and fails with `regex_error(error_stack)` beyond 600 levels, so a single pattern of
segments, each bounded, fails on a path of more than about 600 bytes.

### The digest

`sha256` is the SHA-256, in lower-case hex, of the bytes the `href` yields (for a `data:` URI, the
decoded bytes). A writer computes it over the bytes it wrote. A receiver MUST compute it over the
bytes it obtained and compare before it uses them; a mismatch fails the call with
`PRAENORA_STATUS_DATA_INVALID`. A module that only passes an `href` on, as a curating step that
keeps a candidate does, need not read it.

### Writers

A step that hands a model it made to a later step writes it below its own work directory
(`directories.work`) and names it `<step>/<file>`, as ADR-0050 has it, or embeds it as a `data:`
URI: `data:` for small models and for test vectors, files otherwise.

### Symbolic links

The SDK's helpers check the form of an `href` only, then read `<work_root>/<href>` as the operating
system opens it, following symbolic links (and Windows junctions). They do not resolve the real
path, nor refuse one that leaves the work root. A step can read any file directly anyway (the
restricted profile confines writes, not reads, and is not a boundary against a module meant to do
harm, [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md)), so confining the
helpers would protect nothing; the `sha256` check still binds the bytes; and a step that makes
models may keep them in a store of its own and link them from its work directory.

### The input source `model-files`

A workflow input may be bound to the source `model-files`, which builds a model set from files:

```yaml
inputs:
  model_set:
    source: model-files
    models:
      sir: models/sir.xml          # relative to the configuration file's directory
      seir: models/seir.ant
```

- `models` maps a model id to a path, resolved as the configuration resolves its other paths
  (relative to the configuration file's directory, absolute as written), with at least one entry.
  `path`, `columns` and `descriptor` are not allowed with this source.
- An id matches `^[a-z0-9][a-z0-9_-]*$` and is at most 255 bytes long: lower case, so that two ids
  cannot name one directory on a file system that ignores case, since ids become directory names.
  On Windows an id that is a reserved device name fails the start with `IO_ERROR`, as a step id
  does.
- The bound workflow input's message type must be `pmp.model-set@0.1.0`
  (`INPUT_BINDING_INVALID` otherwise), as `observation-csv` requires an observation batch.
- When the source is built (during validation, by `praenora validate` and when a `Workflow` is
  opened), each file is read once and kept in memory, and its bytes are hashed. A file that is
  missing, not a regular file or whose status cannot be read is `TARGET_DATA_UNAVAILABLE`, located
  at `/inputs/<input>/models/<id>` of the configuration (one that cannot be opened or read, at the
  file); a file beyond 64 MiB, the simulation service's limit on model text, is
  `TARGET_DATA_INVALID`; a file whose name cannot be a segment of a relative `href` (it contains
  `\` or a line break, or is longer than 255 bytes) is `INPUT_BINDING_INVALID`.
- Every tick the source delivers the same message, `{"models": [...]}`, its models in the byte
  order of their ids, each `{id, href, sha256}` with `href` `inputs/<input>/<id>/<file name>`.
  `<file name>` is the file name of the path as the configuration writes it (a symbolic link's own
  name, not its target's), and the bytes are those the path opens to (links followed). It is a
  static source that does not replay, so a configuration whose inputs are all static sets
  `run.ticks`, as with `json-document`.
- **The copies.** `inputs` cannot be a step id (the workflow definition schema excludes it), so
  `<work_root>/inputs/` is free. When the run starts, after the work root and the steps' work
  directories are made and before any provider or module is loaded, the runtime removes
  `<work_root>/inputs/` if it is there, then writes `<work_root>/inputs/<input>/<id>/<file name>`
  from the bytes it read during validation, so that the copies are exactly what the fingerprint
  covers. An `inputs/` that cannot be removed or a copy that cannot be written fails the start
  with `IO_ERROR`, naming the path. With an output directory the copies stay in `work/inputs/`
  after the run (`work/` is already a path the runtime manages there, removed by an overwrite);
  without one they go with the temporary work root. Under the restricted profile steps can read
  them and cannot write them; without it, the `sha256` check catches a step that changed one.
- The contract checks (`praenora module check`) have no configuration and no workflow inputs: a
  module's test vectors give model sets with `data:` URIs.

### The fingerprint and the run record

- The run fingerprint's `inputs.<input>` for a `model-files` input is
  `{"source": "model-files", "digest": <SHA-256 of the canonical JSON of the delivered data>}`.
  It covers each id, each file's name (which modules see in the `href`) and each file's digest,
  hence its bytes; it does not cover the directory the files were read from, so moving them does
  not change the fingerprint.
- The run record's `execution.inputs` has no entry for a `model-files` input, as for a
  `json-document` one. The `source` enum of the run record schema gains `model-files`, edited in
  place.

### The SDK's helpers

- **C++:** the header-only `praenora/sdk/href.hpp`, installed with the SDK, standard library only:
  `std::string praenora::sdk::read_href(std::string_view href, std::string_view sha256, const std::filesystem::path& work_root, std::uintmax_t max_bytes = praenora::sdk::href_max_bytes)`,
  the bytes in a `std::string`, and `std::string praenora::sdk::sha256_hex(std::string_view bytes)`
  for a writer.
- **Python:** `praenora.sdk.read_href(href, sha256, work_root, max_bytes=64 << 20) -> bytes`, with
  only the standard library.
- Both check the form of `href` and of `sha256` (`INVALID_ARGUMENT`), decode a `data:` URI (bad
  base64 or a bad percent escape: `DATA_INVALID`) or read the file (none: `NOT_FOUND`; not a
  regular file, or unreadable: `IO_ERROR`), refuse more than `max_bytes` (64 MiB by default) of
  bytes, decoded or read (`RESOURCE_EXHAUSTED`), and check the digest (`DATA_INVALID`). They throw
  `praenora::sdk::Error` and raise `praenora.sdk.Error` with the status, and a message that names
  the `href`, one longer than 64 bytes (a `data:` URI, mostly) shortened, its control characters
  shown as `?`. The test kits need nothing new.

### Builder notes (Proposed)

- **The segments of a delivered `href`.** A model id is at most 255 bytes so that every segment of
  `inputs/<input>/<id>/<file name>` can be a segment of a relative path. Validation checks each
  file name before the source is built, so that a name with `\` or a line break, or of more than
  255 bytes, is reported at its entry, `/inputs/<input>/models/<id>`; the source then checks the
  model set it built against the message type, as a `json-document` is checked, which also refuses
  an input whose name is longer than 255 bytes, since the workflow definition schema does not
  bound the names of inputs.
- **Sizes.** The helpers' default `max_bytes` is the limit of a model file, so a helper with its
  default reads every model that a `model-files` input delivers. The files of one input have no
  limit in total, as the files of several `observation-csv` inputs have none: each is kept in
  memory until the run ends, as an `observation-csv` source keeps the rows it read.
- **The order of the helpers' checks.** The helpers check the form of `href` and of `sha256`, then
  that the data of a `data:` URI decodes, then the size of the bytes, and only then decode or read:
  a `data:` URI that does not decode is `DATA_INVALID` whatever its size, and neither helper
  decodes beyond `max_bytes` or reads a file much beyond it (its size is checked before it is
  read, and again while it is read, for a file that grows).
- **The `href` in a message.** A helper shows at most the first 64 bytes of the `href`, ending on a
  whole UTF-8 character, so that the message stays valid UTF-8, as every text the runtime writes as
  JSON must be. It shows each control character (U+0000 to U+001F, U+007F) as `?`, so that a
  U+0000 in a `data:` URI's data cannot end the C++ `what()` early and a line break cannot split a
  log record. Both helpers show an `href` alike.
- **Python's own rules.** `praenora.sdk.read_href` refuses an `href` that holds a lone surrogate,
  a `str` that is not Unicode text and has no UTF-8, with `INVALID_ARGUMENT`, as an `href` of
  neither form. An argument of another type (an `href` in `bytes`, a `max_bytes` that is not an
  `int`) raises `TypeError`, as a mistake in the module's code rather than bad data.
- **The shared cases.** `tests/fixtures/hrefs/cases.json`, which the tests of both helpers read,
  leaves out results that depend on the platform's limits on paths: opening a relative path with
  a segment of 255 bytes fails with `NOT_FOUND` on one system and `IO_ERROR` on another. The bound
  on a segment is tested on each helper's check of the form instead.
- **A link named `inputs`.** The runtime removes `<work_root>/inputs` without following a symbolic
  link of that name, so a link that a step of an earlier run left there cannot make the runtime
  remove or write files outside the work root.

## Alternatives considered

- **The user writes the model set and the runtime resolves its `href`s.** A `json-document` input
  would hold `href`s relative to the document's directory; the runtime would resolve them, check
  the digests, then copy or inline the files. It would serve any message type, but the runtime
  would rewrite message data, against documents being data
  ([protocol.md](../specs/protocol.md#documents-and-schemas)), and would need annotations in the
  schemas to know which fields are `href`s.
- **The runtime stays out.** Users embed `data:` URIs or give absolute paths. It costs nothing to
  build, but absolute paths make configurations stop working when moved and the fingerprint depend
  on the machine, and `data:` URIs and digests written by hand are clumsy for real models.
- **An `href` as a percent-encoded URI reference.** Readers would have to percent-decode a path
  before opening it, and `a/model%201.xml` and `a/model 1.xml` would name one file; a plain UTF-8
  path has one spelling, as the configuration's own paths do.
- **Helpers that confine reads to the work root.** They would resolve the real path and refuse one
  outside, which protects nothing a module cannot read directly and breaks a step that links its
  models from a store of its own.
- **`anyOf` of the two forms in the schemas.** It states the same rule, but jsoncons applies every
  branch of an `anyOf`, so the pattern of a relative path would run over the whole data of every
  `data:` URI, and over strings of any length, since `maxLength` beside a `pattern` does not keep
  the pattern from running.
- **Line breaks allowed, the gap on Windows written down.** Model text could then appear in a
  `data:` URI with its line breaks as they are, and the helpers would stay the full check. But the
  runtime built with MSVC's library of Visual Studio 2022 would accept some `href`s with a line
  feed that it refuses elsewhere, and refuse some that it accepts elsewhere: a workflow would be
  valid on one platform and not on another.

## Consequences

- A user gives model files to a run in the configuration, and the runtime hashes them, copies them
  into the work root and delivers a model set whose `href`s and digests it computed; a module
  handles one path rule.
- A model set or candidate set stays portable: neither form names anything outside the run's files
  and the message itself, and two runs into different output directories deliver the same data.
- The runtime refuses an `href` of another form where it validates message data. The schema
  validator matches a pattern against a string only up to its first U+0000, so the runtime does
  not see what follows one; the helpers check the whole `href`.
- Model text embedded as a `data:` URI escapes its line breaks, or is base64. The search for a
  line break runs over the whole of every `href` the runtime validates, a `data:` URI's data
  included: with `std::regex`, about 10 ns a byte with libstdc++ and 40 with libc++, so tens of
  milliseconds for a model of a MiB. Large models travel as files.
- Every module that reads an `href` checks its digest; the helpers do it in one call.
- A `model-files` input costs a copy of each file when the run starts, and keeps the files in
  memory from validation until the run ends.
- The file names of a `model-files` input are the one part of a path that enters the run
  fingerprint, through the `href`s of the model set it delivers. The rule that paths do not
  ([ADR-0016](ADR-0016-reproducibility.md),
  [ADR-0029](ADR-0029-run-record-says-where-manifests-were-found.md),
  [ADR-0048](ADR-0048-target-descriptor-intake.md), [ADR-0050](ADR-0050-module-directories.md))
  holds for every other path, the directories of the model files included.
- Open: remote `href`s (OQ-34), a field for the model's format or media type (an `x-` field
  serves for trying one out), a helper for C modules, and a pin of expected digests in the
  configuration.

## References

- [RFC 2397](https://www.rfc-editor.org/rfc/rfc2397): the `data` URL scheme
- [RFC 4648](https://www.rfc-editor.org/rfc/rfc4648): base64
- [docs/specs/protocol.md](../specs/protocol.md#documents-and-schemas): the forms and the digest
  rule; [docs/specs/starting-workflow.md](../specs/starting-workflow.md#message-types)
- [spec/catalog/messages/pmp.model-set/0.1.0.json](../../spec/catalog/messages/pmp.model-set/0.1.0.json),
  [spec/catalog/messages/pmp.candidate-set/0.1.0.json](../../spec/catalog/messages/pmp.candidate-set/0.1.0.json)
- [ADR-0016](ADR-0016-reproducibility.md), [ADR-0022](ADR-0022-target-data-intake.md),
  [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md),
  [ADR-0047](ADR-0047-json-schema-dialects-and-validator.md),
  [ADR-0050](ADR-0050-module-directories.md)
