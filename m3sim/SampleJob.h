#pragma once
// ===========================================================================
// SampleJob — a small, complete 3D fill that needs no part and no mesher: a
// 24 x 12 x 2 mm plate of 6912 elements, polypropylene, fed through the middle
// of one short edge by a sprue and a runner. It solves in seconds. Used by the
// tests, and by the server's "Run a test job".
// ===========================================================================

#include "Flow3DFill.h"

namespace SampleJob
{
    struct Case { TetMesh::Mesh mesh; Flow3D::Boundary bc; Flow3D::FillSetup setup; };

    // thermal: with heat transfer, packing and cooling; otherwise isothermal, filling only.
    Case Plate(bool thermal);
}
