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

set(PRAENORA_RUNTIME_PYENV_VERSION "0.3.0")
set(PRAENORA_RUNTIME_PYENV_REPOSITORY "https://github.com/INFLECT-Praenora/praenora-runtime-pyenv")
set(PRAENORA_RUNTIME_PYENV_PLATFORMS
    "linux-x64-release;macos-arm64-release;windows-x64-release;windows-x64-debug")

set(PRAENORA_RUNTIME_PYENV_LINUX_X64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.3.0-linux-x86_64-cp312-gcc13-release.tar.xz")
set(PRAENORA_RUNTIME_PYENV_LINUX_X64_RELEASE_SHA256
    "d86eb5c6d318935b4c6c48bc10d26aea74ccf5a94c58d1c681802c62564b9704")

set(PRAENORA_RUNTIME_PYENV_MACOS_ARM64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.3.0-macos-arm64-cp312-appleclang21-release.tar.xz")
set(PRAENORA_RUNTIME_PYENV_MACOS_ARM64_RELEASE_SHA256
    "447817f2bf00963395e0141ec4fe77ac977a61884b60af872a15b86391e59815")

set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_RELEASE_ARCHIVE
    "praenora-runtime-pyenv-0.3.0-windows-x86_64-cp312-msvc143-release.zip")
set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_RELEASE_SHA256
    "b2ae1cd90ab1fd45c15b8e5815b3db39c6a57403fabaa93a216a2062d5b6cb47")

set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_DEBUG_ARCHIVE
    "praenora-runtime-pyenv-0.3.0-windows-x86_64-cp312-msvc143-release.zip")
set(PRAENORA_RUNTIME_PYENV_WINDOWS_X64_DEBUG_SHA256
    "b2ae1cd90ab1fd45c15b8e5815b3db39c6a57403fabaa93a216a2062d5b6cb47")
