# ADR-0014: Versioning and compatibility policy

- Status: Accepted (scope noted in Decision)
- Date: 2026-11-10
- Supersedes: none
- Superseded by: none

## Context

The runtime, SDK, protocol, documents, catalog entries and modules evolve at different rates, and independent teams ship modules. The host must reject incompatible combinations early and say why.

## Decision

Status split: SemVer for packages and an ABI version independent of package versions are Accepted (required by the project); the compatibility rules are Proposed.

Accepted:
- Runtime package, SDK, PMP, document formats, catalog entries and modules follow SemVer. Runtime, SDK and PMP start at 0.1.0.
- The ABI version is a `major.minor` pair starting at 0.0, owned by `include/praenora/sdk/abi.h`, independent of package versions.

Proposed rules:
- **ABI:** the host accepts iff the major is equal; the minor is negotiated through `struct_size` on both tables.
- **PMP:** compatible iff the compatibility class matches (`0.y.*` with `0.y.*` before 1.0; equal major afterwards) and module version is not newer than the host.
- **Document formats:** the host lists supported versions; anything else is `FORMAT_VERSION_UNSUPPORTED`.
- **Catalog entries:** v0 requires exact version equality on connections and between step capabilities and those declared by modules (OQ-7).
- **SDK version:** informational; modules report it in `describe` and it is recorded.
- **C++ adapter:** refuses `create` with `UNSUPPORTED` when a host function it needs is missing (negotiated through `struct_size`).
- **Modules:** configuration pins an exact version (OQ-4).
- **Pre-1.0:** a change in `y` of `0.y.z` may break compatibility, a change in `z` must not.
- **CMake package version file:** `SameMinorVersion` for a request for one version while the version is 0.x; a request for a version range accepts every version in the range, so a consumer can name a minimum. The shared library gets the runtime version as its `VERSION` (`<major>.<minor>.<patch>`) and `<major>.<minor>` as its `SOVERSION`.
- **Deprecation:** a feature is deprecated one release before removal in the next breaking release.
- CMake owns package, SDK and PMP versions (`cmake/PraenoraVersions.cmake`).

### Builder notes (Proposed)

- The runtime package version has one source: `project(VERSION)` in the top-level `CMakeLists.txt`, where packaging tools can read it. `cmake/PraenoraVersions.cmake` republishes it as `PRAENORA_RUNTIME_VERSION`, defines `PRAENORA_SDK_VERSION`, `PRAENORA_PMP_VERSION` and `PRAENORA_FORMAT_VERSION`, and reads `PRAENORA_ABI_MAJOR` and `PRAENORA_ABI_MINOR` from `abi.h`. Without that header the ABI version is 0.0; a header that cannot be parsed fails the configuration.
- `praenora::version_info()` reports `formats` for the nine document kinds that carry `format_version`, all at `0.1.0`; `platform` as `<os>-<arch>` in manifest vocabulary (for example `macos-arm64`); `compiler` as the CMake compiler id and version; and `build_type` as the build configuration.
- The host platform comes from the compiler's target macros (`_WIN32`, `__APPLE__`, `__linux__`; `__x86_64__`/`_M_X64`, `__aarch64__`/`__arm64__`/`_M_ARM64`); anything else is `unknown`, which no manifest matches. A test checks that it agrees with `version_info().platform`, which the build derives the way `praenora_add_module()` writes manifests.
- `check_module_compat()` returns the first rule a manifest breaks as an error diagnostic located at the manifest file and the field's pointer (`/platform`, `/abi/major`, `/pmp_version`, `/capabilities`), naming the module. Any ABI minor is accepted. A pre-release of the runtime's own PMP version precedes it, so it is accepted. Capability versions must be equal by SemVer precedence (build metadata ignored).
- The installed `PraenoraConfigVersion.cmake` (`cmake/PraenoraConfigVersion.cmake.in`) hands a request for a version range to `PraenoraConfigVersionRange.cmake`, from `write_basic_package_version_file(... COMPATIBILITY AnyNewerVersion)`, which accepts every version in the range, and any other request to `PraenoraConfigVersionSameMinor.cmake`, from `write_basic_package_version_file(... COMPATIBILITY SameMinorVersion)`; both refuse a consumer of another pointer size that has enabled C or C++, since the package holds a compiled library. `SameMinorVersion` alone left a consumer no way to name a minimum: it requires both ends of a range to share the package's major and minor, so `find_package(Praenora 0.4...<1.0)` refused every installation, 0.4.0 included (the range's upper end may not pass the next minor). A range is CMake's own syntax for a lower and an upper bound, and keeping `SameMinorVersion` for one version leaves every existing `find_package(Praenora 0.4)` as it was; `AnyNewerVersion` for every request was rejected because it would have turned those into "0.4 or later", 1.x included. The bound is the consumer's choice and its risk before 1.0; it decides what a module builds against, not what loads it, which the runtime's checks of a manifest decide alone. The installed `PraenoraConfig.cmake` defines `PRAENORA_SDK_VERSION`, `PRAENORA_PMP_VERSION`, `PRAENORA_ABI_MAJOR` and `PRAENORA_ABI_MINOR`, the versions the package was built with; `praenora_add_module()` writes them into the manifests of modules built against the installation, as `cmake/PraenoraVersions.cmake` does for the modules of this repository.
- In a Python wheel build the runtime library's `VERSION` is its `SOVERSION` (`<major>.<minor>`), so the wheel holds one library file named by its soname instead of a second copy for the soname link, which a wheel cannot store; its Mach-O current version stays the full runtime version ([ADR-0018](ADR-0018-python-bindings-with-swig.md), [python.md](../python.md#building-a-wheel)). Builds and installations keep the full runtime version as `VERSION`.
- Later: [ADR-0026](ADR-0026-runtime-service-providers.md) makes the document format versions per kind (`PRAENORA_FORMAT_VERSIONS` replaces `PRAENORA_FORMAT_VERSION`).
- Later: [ADR-0033](ADR-0033-describe-and-manifest-agree-on-the-sdk-version.md) keeps the SDK version out of compatibility, but a module's manifest and `describe()` must report the same one (`MODULE_IDENTITY_MISMATCH`).
- Later: [ADR-0036](ADR-0036-describe-and-manifest-agree-on-every-field-they-share.md) leaves the rules unchanged but requires the `abi` and `pmp_version` that `describe()` reports to equal the manifest's (`MODULE_IDENTITY_MISMATCH`), so a decision made from the manifest holds for the library.
- Versions are not bumped for now (maintainers' decision, [AGENTS.md](../../AGENTS.md#change-rules)): nothing outside this repository uses the runtime, the SDK, the ABI, the document formats or the catalog yet, so changes go into the current versions in place, schemas, catalog entries and this repository's modules included. Until versions are bumped again, only the rules for raising a version wait, as [compatibility-policy.md](../specs/compatibility-policy.md#changing-a-version) lists them (among them the pre-1.0 and deprecation rules above); what a change requires besides a version, such as an ADR, applies now, and the compatibility checks the runtime enforces do not change. [ADR-0028](ADR-0028-error-records-keep-location-and-details.md) is the first change made this way: it changes the `status-snapshot` 0.1 and `run-record` 0.2 schemas in place.

## Alternatives considered

- **SemVer ranges and a lock file for modules.** More flexible, but needs resolution rules and a lock format. Deferred (OQ-4, OQ-14).
- **Tying the ABI version to the package version.** Forces module rebuilds on every runtime release.
- **Compatible-by-schema checks only.** Cannot express behavioral changes.

## Consequences

- Compatibility decisions are mechanical and testable.
- Exact pins make configurations reproducible but require editing on module updates.
- Pre-1.0 versions need care: any `y` bump can break consumers.

## References

- [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html)
- [docs/specs/compatibility-policy.md](../specs/compatibility-policy.md)
- [docs/open-questions.md](../open-questions.md)
