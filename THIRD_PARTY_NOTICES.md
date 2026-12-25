# Third-party software

| Component | Used for | License |
|---|---|---|
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) 0.72.0 | HTTP server and client (vendored unmodified in `third_party/httplib`) | MIT |
| [OpenSSL](https://www.openssl.org/) 3 | Encrypted connections and pairing | Apache-2.0 |
| [AMGCL](https://github.com/ddemidov/amgcl) 1.4.4 | Algebraic multigrid solver for the 3D fill (vendored unmodified in `third_party/amgcl`) | MIT |
| [Eigen](https://eigen.tuxfamily.org/) | Linear algebra | MPL-2.0 |
| [GLM](https://github.com/g-truc/glm) | Math library | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON messages | MIT |
| [fTetWild](https://github.com/wildmeshing/fTetWild) | 3D tetrahedral meshing (built separately into `m3tetmesh.dll`) | MPL-2.0 |
| [wxWidgets](https://www.wxwidgets.org/) | The server's window | wxWindows Library Licence 3.1 |

`m3tetmesh.dll` brings in more libraries. Mould3r's own `THIRD_PARTY_NOTICES.md` lists them all, and the build collects their license texts into `third_party/m3tetmesh/out/licenses/`.
