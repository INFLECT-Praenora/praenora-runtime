# The pin of the dependency bundles that CI jobs and developers build the runtime against: a
# release of praenora-runtime-deps and, for each platform, the name and SHA-256 of its archive
# there. cmake/praenora_fetch_runtime_deps.cmake reads it; the project's build does not include it.
#
# Defines PRAENORA_RUNTIME_DEPS_VERSION (the release, v<version>), PRAENORA_RUNTIME_DEPS_REPOSITORY,
# PRAENORA_RUNTIME_DEPS_PLATFORMS (the platform keys) and, for each key, with <KEY> the key in
# upper case and each '-' as '_', PRAENORA_RUNTIME_DEPS_<KEY>_ARCHIVE (the archive's file name in
# the release) and PRAENORA_RUNTIME_DEPS_<KEY>_SHA256 (its SHA-256, as the release's .sha256 file
# beside it gives it).
#
# The pin is changed only after the maintainer confirms the change: raised to a published release,
# with every archive name and SHA-256 of that release, or corrected within one
# (docs/releasing.md).

set(PRAENORA_RUNTIME_DEPS_VERSION "0.2.0")
set(PRAENORA_RUNTIME_DEPS_REPOSITORY "https://github.com/INFLECT-Praenora/praenora-runtime-deps")
set(PRAENORA_RUNTIME_DEPS_PLATFORMS
    "linux-x64-release;macos-arm64-release;windows-x64-release;windows-x64-debug")

set(PRAENORA_RUNTIME_DEPS_LINUX_X64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.2.0-linux-x86_64-gcc13-release.tar.xz")
set(PRAENORA_RUNTIME_DEPS_LINUX_X64_RELEASE_SHA256
    "63cde091bfef1a64e48c67fc81c3f9af105fee5dd1a3b8509f1258f66a04fca1")

set(PRAENORA_RUNTIME_DEPS_MACOS_ARM64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.2.0-macos-arm64-appleclang21-release.tar.xz")
set(PRAENORA_RUNTIME_DEPS_MACOS_ARM64_RELEASE_SHA256
    "cd91a7bef11d7110cec4e9cf23a18dda7de61543c47385ddd166c5da48607db2")

set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.2.0-windows-x86_64-msvc143-release.zip")
set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_RELEASE_SHA256
    "25fa86003aa72f7d64b6f62fc26d95b676d8cea26b8bf17f892f532481485d58")

set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_DEBUG_ARCHIVE
    "praenora-runtime-deps-0.2.0-windows-x86_64-msvc143-debug.zip")
set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_DEBUG_SHA256
    "b39da4c0e1e330f7e91c4afc799fe8ee8731171a27546b2c15191f66b5cac93b")
