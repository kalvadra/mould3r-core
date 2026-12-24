// SampleJob.cpp — see SampleJob.h.
#include "SampleJob.h"

#include <cmath>
#include <utility>

namespace SampleJob
{
using namespace Flow3D;

Case Plate(bool thermal)
{
    const int n[3] = { 24, 12, 4 };
    const double size[3] = { 24.0, 12.0, 2.0 };
    Case c;
    auto id = [&](int i, int j, int k) { return (int32_t)(i + (n[0] + 1) * (j + (n[1] + 1) * k)); };
    for (int k = 0; k <= n[2]; ++k)
        for (int j = 0; j <= n[1]; ++j)
            for (int i = 0; i <= n[0]; ++i)
                for (double v : { size[0] * i / n[0], size[1] * j / n[1], size[2] * k / n[2] }) c.mesh.verts.push_back(v);
    const int perm[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
    for (int k = 0; k < n[2]; ++k)
        for (int j = 0; j < n[1]; ++j)
            for (int i = 0; i < n[0]; ++i)
                for (int p = 0; p < 6; ++p)
                {
                    int at[3] = { i, j, k };
                    int32_t t[4] = { id(at[0], at[1], at[2]) };
                    for (int s = 0; s < 3; ++s) { ++at[perm[p][s]]; t[s + 1] = id(at[0], at[1], at[2]); }
                    if (p == 1 || p == 2 || p == 5) std::swap(t[2], t[3]);   // odd permutations: keep it positive
                    c.mesh.tets.insert(c.mesh.tets.end(), t, t + 4);
                }

    const std::vector<int32_t> nb = TetMesh::TetFaceNeighbours(c.mesh);
    c.bc.slotTag.assign(nb.size(), TagInterior);
    c.bc.slotRegion.assign(nb.size(), -1);
    BoundaryRegion gate;
    gate.label = "Gate 1";
    gate.feedNode = 2;
    for (size_t s = 0; s < nb.size(); ++s)
    {
        if (nb[s] >= 0) continue;
        double m[3] = {};
        for (int q = 0; q < 3; ++q)
            for (int a = 0; a < 3; ++a) m[a] += c.mesh.verts[3 * (size_t)c.mesh.tets[4 * (s / 4) + (size_t)TetMesh::kTetFace[s % 4][q]] + (size_t)a] / 3.0;
        const bool in = m[0] < 1e-9 && std::abs(m[1] - 6.0) < 2.0;
        c.bc.slotTag[s] = in ? TagInlet : TagWall;
        if (in) { c.bc.slotRegion[s] = 0; ++gate.faces; }
        ++c.bc.faces[c.bc.slotTag[s]];
    }
    c.bc.regions.push_back(gate);

    FillSetup& S = c.setup;
    const TestMaterial::PolymerMaterial poly = TestMaterial::kGenericPolypropylene;
    S.netNodes = 3;
    S.sourceNode = 0;
    S.netNodeLabels = { "Nozzle", "Sprue foot", "Gate 1" };
    S.regionNetNode = { 2 };
    S.beams.resize(2);
    S.beams[0] = { 0, 1, 40.0, Flow::MakeCircleSection(5.0f), "Sprue" };
    S.beams[1] = { 1, 2, 15.0, Flow::MakeCircleSection(3.0f), "Runner" };
    S.viscosity = poly.viscosity;
    S.meltK = 230.0 + TestMaterial::kZeroC;
    S.flowRateMm3s = 24.0 * 12.0 * 2.0 / 0.5;
    S.targetSteps = 30;
    S.snapshots = 12;
    S.thermal.enabled = thermal;
    S.thermal.viscosity = poly.viscosity;
    S.thermal.meltK = S.meltK;
    S.thermal.noFlowK = poly.noFlowTempC + TestMaterial::kZeroC;
    S.thermal.rhoCp = poly.densityMelt * poly.specificHeat;
    S.thermal.k = poly.thermalConductivity;
    S.pack.enabled = thermal;
    S.pack.pvt = poly.pvt;
    S.pack.ejectionTempC = poly.ejectionTempC;
    S.pack.gateRadiusMm = { 0.0, 0.0, 1.5 };
    S.pack.frames = 10;
    return c;
}
}
