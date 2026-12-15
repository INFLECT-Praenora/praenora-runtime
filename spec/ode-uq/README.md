# ode-uq-spec schemas

Copies of schemas of the ode-uq-spec that the runtime reads (JSON Schema 2020-12). A copy is the published file with LF line endings (the repository normalises line endings, and a working copy of the spec on Windows may have CRLF), so it is equal to the published file in content, and its sha256 is that of the git blob. They are not Praenora document formats: they are not in `spec/schemas/`, have no `kind` and are embedded under `ode-uq/`.

| File | Source | sha256 |
|---|---|---|
| `target.0.0.schema.json` | `schemas/target.schema.json`, ode-uq-spec branch `start`, commit d540e28 | `0c364a8e754cdd961b740c61d1229fbb79f545f9b063b34ce21436f09589f910` |

## License and attribution

The files in the table are the work of the ODE-UQ Specification contributors, taken unchanged (but for line endings) from [INFLECT-Praenora/ode-uq-spec](https://github.com/INFLECT-Praenora/ode-uq-spec) at the commit the table names, and are redistributed here, and embedded in the runtime library, under that repository's MIT license: Copyright (c) 2026 ODE-UQ Specification contributors. [`LICENSE`](LICENSE) in this directory is a copy of the `LICENSE` file of ode-uq-spec at that commit (LF line endings), with the copyright notice and the permission notice that the license asks to keep with every copy. The ode-uq-spec maintainers agreed to the publication of these copies in this repository. They are not under this repository's own license ([`LICENSE`](../../LICENSE)), which covers everything else here. Because the schema is compiled into the runtime library, every installation and release archive holds the license file as `share/praenora/licenses/ode-uq-spec/LICENSE` ([developer-guide.md](../../docs/developer-guide.md#license-files)).

## Updating

To update one, copy the new file over it (LF line endings) and change the row above and the hash in `TargetDescriptorSchema.IsTheFileThatTheReadmeRecords`, which runs everywhere and fails when they differ; copy the spec's `LICENSE` over the one here too when it changed (`TargetDescriptorSchema.TheLicenseBesideItIsTheSpecsLicense` holds its hash and what it must say). `TargetDescriptorSchema.IsTheOneThatOdeUqSpecPublishes` compares the embedded copy, and the `LICENSE` here, with a checkout of the ode-uq-spec when the environment variable `PRAENORA_ODE_UQ_SPEC_DIR` names one (it skips otherwise; line endings do not matter to it). `TargetDescriptorSchema.EnumerationsAndConstantsAreTheOnesTheRuntimeKnows` fails when an enumeration or constant changes (a new role, a new duplicate policy), and `TargetDescriptorDigest.EveryPropertyOfTheSchemaIsHashedOrExcluded` fails until every property that a new version adds is classified in `src/runtime/io/target_descriptor.cpp` ([ADR-0048](../../docs/adr/ADR-0048-target-descriptor-intake.md)).
