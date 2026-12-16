"""One subdivision level for streamed Catmull-Clark geometry."""

import numpy as np


def catmull_clark(pts, counts, ids, rgb, boundary="edgeAndCorner"):
    """Refine the control cage while preserving the original corner/subface order.

    Input RGB is face-varying. Keep it face-varying across seams. The caller
    can then replace it with Ptex subface samples without a second remap.
    """
    pts = np.asarray(pts, dtype="f")
    counts = np.asarray(counts, dtype=np.int64)
    ids = np.asarray(ids, dtype=np.uint32)
    rgb = np.asarray(rgb, dtype="f")
    starts = counts.cumsum() - counts
    ends = starts + counts - 1
    forward = np.arange(len(ids)) + 1
    forward[ends] = starts
    backward = np.arange(len(ids)) - 1
    backward[starts] = ends

    # The two half-edges of an interior edge share one new vertex, even
    # when the mesh contains inconsistent winding.
    other = ids[forward]
    a, b = np.minimum(ids, other), np.maximum(ids, other)
    key = (a.astype(np.uint64) << 32) | b
    unique, edge, incidence = np.unique(key, return_inverse=True, return_counts=True)
    a, b = (unique >> 32).astype(np.uint32), unique.astype(np.uint32)
    centers = np.add.reduceat(pts[ids], starts) / counts.astype("f")[:, None]
    corner_centers = np.repeat(centers, counts, axis=0)
    middle = (pts[a] + pts[b]) * 0.5
    edge_points = np.zeros_like(middle)
    np.add.at(edge_points, edge, corner_centers)
    edge_points = middle * 0.5 + edge_points * 0.25
    edge_points[incidence != 2] = middle[incidence != 2]

    # Interior control point rule: (F + 2R + (n-3)P) / n.
    n = np.bincount(ids, minlength=len(pts)).astype("f")[:, None]
    total = np.zeros_like(pts)
    np.add.at(total, ids, corner_centers)
    np.add.at(total, a, middle * 2)
    np.add.at(total, b, middle * 2)
    refined = pts.copy()
    incident = np.bincount(np.concatenate([a, b]), minlength=len(pts))
    interior = (n[:, 0] >= 3) & (incident == n[:, 0])
    m = n[interior]
    refined[interior] = (total[interior] / m + (m - 3) * pts[interior]) / m

    # Cubic boundary rule. Hold corners, non-manifold edges and unused
    # vertices in place instead of creating cracks or invalid coordinates.
    if boundary != "none":
        e = incidence == 1
        neighbors = np.zeros_like(pts)
        np.add.at(neighbors, a[e], pts[b[e]])
        np.add.at(neighbors, b[e], pts[a[e]])
        along = np.bincount(np.concatenate([a[e], b[e]]), minlength=len(pts)) == 2
        if boundary == "edgeAndCorner":
            along &= n[:, 0] > 1
        refined[along] = pts[along] * 0.75 + neighbors[along] * 0.125
    refined[a[incidence > 2]] = pts[a[incidence > 2]]
    refined[b[incidence > 2]] = pts[b[incidence > 2]]

    vertices = np.concatenate([refined, edge_points, centers])
    center_ids = np.arange(len(counts), dtype=np.uint32) + len(pts) + len(edge_points)
    edge_ids = edge.astype(np.uint32) + len(pts)
    quads = np.stack([ids, edge_ids, np.repeat(center_ids, counts), edge_ids[backward]], axis=1)
    average = np.add.reduceat(rgb, starts) / counts.astype("f")[:, None]
    midpoint = (rgb + rgb[forward]) * 0.5
    colors = np.stack([rgb, midpoint, np.repeat(average, counts, axis=0), midpoint[backward]], axis=1)
    return vertices, quads.reshape(-1), colors.reshape(-1, 3)
