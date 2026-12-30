# mould3r-core

The code that [Mould3r](https://github.com/kalvadra/mould3r-alpha) and the [compute server](https://github.com/kalvadra/mould3r-server) share. Both include it as a Git submodule named `core`, so they always agree on the job files and the network messages.

| Folder | What it is |
|---|---|
| `m3sim` | The 3D simulation: mesh and fill job files, the fill solver, and `SimJob`, the one way to run a job |
| `m3net` | The network side: `JobServer` takes jobs, `RemoteJobRunner` sends them, over encrypted connections between paired programs (`Identity`, `Pairing`); `Discovery` finds servers on the network |
| `third_party` | AMGCL, cpp-httplib, and the build of the fTetWild mesher (`m3tetmesh`) |
| `tests` | `fill_job_test` and `net_test` |
| `docs` | The network protocol |

There is no UI code here: no wxWidgets, OpenGL or OpenCASCADE.

## Using it in a Visual Studio project

Import `m3sim\m3sim.vcxitems` and `m3net\m3net.vcxitems` in the project's `Shared` import group. The files compile as part of the project, with its own settings and vcpkg packages. It needs `glm`, `eigen3`, `nlohmann-json` and `openssl` (3.0 or newer). For the mesher, also import `third_party\m3tetmesh\m3tetmesh.props` after the project's own item definitions.

New `.cpp` or `.h` files must be added to the `.vcxitems` file of their folder.

## Using it in a CMake project

`add_subdirectory(core)` and link `m3core`. For the mesher on Linux, run `third_party/m3tetmesh/build_linux.sh` first; the build finds what it made.

## Changing it

1. Commit and push the change here.
2. In each program that should get it: `git submodule update --remote core`, build, then commit the new `core` version.

When a change alters what is in a job file, raise its version number (`kFillJobVersion` in `Fill3DJob.h`, `kVersion` in `TetMeshJob.cpp`). When it alters a network message, raise `kProtocol` in `Protocol.h` and update `docs/protocol.md`.

## Tests

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## License

GPL-3.0. See `LICENSE` and `THIRD_PARTY_NOTICES.md`.
