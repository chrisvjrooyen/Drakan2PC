# Setup could not install CMake (issue #52)

The [v0.1.88 report](https://github.com/chrisvjrooyen/Drakan2PC/issues/52)
passed the Visual Studio check. That check uses `--instance-only`, which only
looks for a C++ compiler. The first full toolchain lookup then tried to run
`python -m pip` under Setup's embedded Python 3.12.10 and failed.

Reproduced on Windows with Visual Studio 2019 Build Tools and no suitable CMake.
After fetching the kit tools with `package_builder_kit.py --fetch-tools build/kit-tools`,
running `build/kit-tools/python/python.exe -I scripts/buildtool/vs_toolchain.py`
produced the same missing-pip error before the fix.

With the fix, the same command verified and unpacked CMake 4.2.3. A second run
with `--no-install` selected the cached executable. A separate temporary kit
also recovered from an unusable cached executable using the verified wheel.
The selected CMake configured the `runtime-tests` preset with the embedded
interpreter and Visual Studio 2019. The PAL and USA disc-profile tests both
built and passed. These checks need no game data.
