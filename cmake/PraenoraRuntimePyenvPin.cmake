# The pin of the Python environment bundles that CI jobs build the runtime against, with
# PRAENORA_WITH_PYTHON_ENVIRONMENT: a release of praenora-runtime-pyenv and, for each platform key,
# the name and SHA-256 of its archive there. cmake/praenora_fetch_runtime_pyenv.cmake reads it; the
# project's build does not include it.
#
# Defines PRAENORA_RUNTIME_PYENV_VERSION (the release, v<version>),
# PRAENORA_RUNTIME_PYENV_REPOSITORY, PRAENORA_RUNTIME_PYENV_PLATFORMS (the platform keys, those of
# PraenoraRuntimeDepsPin.cmake) and, for each key, with <KEY> the key in upper case and each '-' as
# '_', PRAENORA_RUNTIME_PYENV_<KEY>_ARCHIVE (the archive's file name in the release) and
# PRAENORA_RUNTIME_PYENV_<KEY>_SHA256 (its SHA-256, as the release's .sha256 file beside it and
# GitHub's digest of the asset give it). The environment is built in Release only, so
# windows-x64-debug names the archive of windows-x64-release.
#
# The pin is changed only after the maintainer confirms the change: raised to a published release,
# with every archive name and SHA-256 of that release, or corrected within one
# (docs/releasing.md).

set(PRAENORA_RUNTIME_PYENV_VERSION "0.4.0")
set(PRAENORA_RUNTIME_PYENV_REPOSITORY "https://github.com/INFLECT-Praenora/praenora-runtime-pyenv")
set(PRAENORA_RUNTIME_PYENV_PLATFORMS
    "linux-x64-release;macos-arm64-release;windows-x64-release;windows-x64-debug")

set(PRAENORA_RUNTIME_PYENV_LINUX_X64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.4.0-linux-x86_64-cp312-gcc13-release.tar.xz")
set(PRAENORA_RUNTIME_PYENV_LINUX_X64_RELEASE_SHA256
    "3acac7c1662cba51e158ceacf437bcf04a71bf1054de1e24836693a888567040")

set(PRAENORA_RUNTIME_PYENV_MACOS_ARM64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.4.0-macos-arm64-cp312-appleclang21-release.tar.xz")
set(PRAENORA_RUNTIME_PYENV_MACOS_ARM64_RELEASE_SHA256
    "9037a81fd66812bb235b63492bdff6bb4082b93768e8e6fee46da423719d2733")

set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.4.0-windows-x86_64-cp312-msvc143-release.zip")
set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_RELEASE_SHA256
    "266d00e647b6d09eca29690a22127b6659a9aae02ecfc1ff9f5697cb09d46e5a")

set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_DEBUG_ARCHIVE
    "praenora-runtime-pyenv-0.4.0-windows-x86_64-cp312-msvc143-release.zip")
set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_DEBUG_SHA256
    "266d00e647b6d09eca29690a22127b6659a9aae02ecfc1ff9f5697cb09d46e5a")
