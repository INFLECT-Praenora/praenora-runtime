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

set(PRAENORA_RUNTIME_DEPS_VERSION "0.3.0")
set(PRAENORA_RUNTIME_DEPS_REPOSITORY "https://github.com/INFLECT-Praenora/praenora-runtime-deps")
set(PRAENORA_RUNTIME_DEPS_PLATFORMS
    "linux-x64-release;macos-arm64-release;windows-x64-release;windows-x64-debug")

set(PRAENORA_RUNTIME_DEPS_LINUX_X64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.3.0-linux-x86_64-gcc13-release.tar.xz")
set(PRAENORA_RUNTIME_DEPS_LINUX_X64_RELEASE_SHA256
    "be6b61fd8e5ddac8481db7c29e98cb4a322c81be6f26f7d466ed65cf695ce726")

set(PRAENORA_RUNTIME_DEPS_MACOS_ARM64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.3.0-macos-arm64-appleclang21-release.tar.xz")
set(PRAENORA_RUNTIME_DEPS_MACOS_ARM64_RELEASE_SHA256
    "24a6d315c5c90ce18065715e68c122b6df1f34519ac1ad57d0d97785035fe677")

set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_RELEASE_ARCHIVE
    "praenora-runtime-deps-0.3.0-windows-x86_64-msvc143-release.zip")
set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_RELEASE_SHA256
    "9057989d53a1fd8d20564a226694547b523392f2a6fe8b9399cefecc5b02022f")

set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_DEBUG_ARCHIVE
    "praenora-runtime-deps-0.3.0-windows-x86_64-msvc143-debug.zip")
set(PRAENORA_RUNTIME_DEPS_WINDOWS_X64_DEBUG_SHA256
    "b0a23b7bb1ac97a1f45038b20a60bd96070e06db93e685e05b5cf197f51dfa25")
