#!/usr/bin/env python3
"""
Knight Online 1298/1299 -> KO-Clientless (KONAV001 + KOWebMap) Harita Baker.

KnightOnline-Godot/converted/zones/ altindaki tum hazir (.terrain + _collision.bin)
bolgeleri tarar ve KOWebClient/Web/public/levelbakes/ko_1298/<key>/ altina:
  - navigation.bin  (KONAV001 2.5D katmanli 8-komsu navigasyon grafigi)
  - <key>.png       (1298 minimap goruntusu, sol=minX ust=maxZ)
  - manifest.json   (KOWebMap v1 sinir ve meta verisi)
dosyalarini uretir.

Kullanim:
  python bake-1298-maps.py --godot "C:\\Users\\SMTSYLK\\Desktop\\KnightOnline-Godot"
"""

import argparse
import hashlib
import json
import math
import os
import shutil
import struct
import sys
import time
from collections import defaultdict
from pathlib import Path

import numpy as np
from PIL import Image


ZONE_DISPLAY_NAMES = {
    10: "Luferson Castle (1298)",
    20: "El Morad Castle (1298)",
    110: "Karus Eslant (1298)",
    120: "El Morad Eslant (1298)",
    210: "Moradon (1298)",
    300: "Delos (1298)",
    320: "Abyss Dungeon (1298)",
    330: "Hell Abyss (1298)",
    480: "Arena (1298)",
    1010: "Lunar War (1298)",
    1020: "Dark Lunar War (1298)",
    1030: "Nereid's Island (1298)",
    2010: "Colony Zone (1298)",
    2020: "Ardream (1298)",
}


def load_terrain(path: Path):
    with open(path, "rb") as f:
        magic = f.read(4)
        if magic != b"N3TR":
            raise ValueError(f"Gecersiz terrain imzasi: {magic!r}")
        version, map_size = struct.unpack("<II", f.read(8))
        if version != 2:
            raise ValueError(f"Desteklenmeyen terrain surumu: {version}")
        count = map_size * map_size
        heights = np.frombuffer(f.read(count * 4), dtype="<f4").reshape(map_size, map_size)
    # terrain.gd: _height_cell(ix, iz) = _heights[ix * map_size + iz]
    return map_size, heights


def sample_terrain_grid(map_size: int, heights: np.ndarray, cell: float, tile_size: float = 4.0):
    """Vectorized terrain height & normal_y sampling matching Godot terrain.gd exactly."""
    world_size = (map_size - 1) * tile_size
    cols = int(round(world_size / cell))
    rows = int(round(world_size / cell))

    xs = (np.arange(cols, dtype=np.float64) + 0.5) * cell
    zs = (np.arange(rows, dtype=np.float64) + 0.5) * cell
    gx, gz = np.meshgrid(xs, zs)  # shape (rows, cols)

    ix = np.clip((gx / tile_size).astype(np.int32), 0, map_size - 2)
    iz = np.clip((gz / tile_size).astype(np.int32), 0, map_size - 2)
    dx = (gx - ix * tile_size) / tile_size
    dz = (gz - iz * tile_size) / tile_size

    h00 = heights[ix, iz].astype(np.float64)
    h10 = heights[ix + 1, iz].astype(np.float64)
    h01 = heights[ix, iz + 1].astype(np.float64)
    h11 = heights[ix + 1, iz + 1].astype(np.float64)

    even = ((ix + iz) & 1) == 0
    # 4 triangle cases:
    # A: even & dz > dx   -> (0,0), (0,1), (1,1): h = h00 + (h01 - h00)*dz + (h11 - h01)*dx
    # B: even & dz <= dx  -> (0,0), (1,1), (1,0): h = h00 + (h10 - h00)*dx + (h11 - h10)*dz
    # C: odd & dx + dz < 1 -> (0,0), (0,1), (1,0): h = h00 + (h10 - h00)*dx + (h01 - h00)*dz
    # D: odd & dx + dz >= 1 -> (1,1), (1,0), (0,1): h = h11 + (h01 - h11)*(1-dx) + (h10 - h11)*(1-dz)
    dh_dx = np.empty_like(h00)
    dh_dz = np.empty_like(h00)
    hy = np.empty_like(h00)

    mA = even & (dz > dx)
    mB = even & (~mA)
    mC = (~even) & ((dx + dz) < 1.0)
    mD = (~even) & (~mC)

    hy[mA] = h00[mA] + (h01[mA] - h00[mA]) * dz[mA] + (h11[mA] - h01[mA]) * dx[mA]
    dh_dx[mA] = (h11[mA] - h01[mA]) / tile_size
    dh_dz[mA] = (h01[mA] - h00[mA]) / tile_size

    hy[mB] = h00[mB] + (h10[mB] - h00[mB]) * dx[mB] + (h11[mB] - h10[mB]) * dz[mB]
    dh_dx[mB] = (h10[mB] - h00[mB]) / tile_size
    dh_dz[mB] = (h11[mB] - h10[mB]) / tile_size

    hy[mC] = h00[mC] + (h10[mC] - h00[mC]) * dx[mC] + (h01[mC] - h00[mC]) * dz[mC]
    dh_dx[mC] = (h10[mC] - h00[mC]) / tile_size
    dh_dz[mC] = (h01[mC] - h00[mC]) / tile_size

    hy[mD] = h11[mD] + (h01[mD] - h11[mD]) * (1.0 - dx[mD]) + (h10[mD] - h11[mD]) * (1.0 - dz[mD])
    dh_dx[mD] = (h11[mD] - h01[mD]) / tile_size
    dh_dz[mD] = (h11[mD] - h10[mD]) / tile_size

    # Surface normal of y = f(x, z) is (-dh/dx, 1, -dh/dz) / sqrt(1 + dh_dx^2 + dh_dz^2)
    ny = 1.0 / np.sqrt(1.0 + dh_dx * dh_dx + dh_dz * dh_dz)
    return cols, rows, hy.astype(np.float32), ny.astype(np.float32)


def _quat_to_mat(qx, qy, qz, qw):
    if qw == 0.0:
        return np.eye(3, dtype=np.float64)
    # Match ko_collision.gd rotation_matrix (columns = basis x, y, z)
    return np.array([
        [1.0 - 2.0 * (qy * qy + qz * qz), 2.0 * (qx * qy - qz * qw),       2.0 * (qx * qz + qy * qw)],
        [2.0 * (qx * qy + qz * qw),       1.0 - 2.0 * (qx * qx + qz * qz), 2.0 * (qy * qz - qx * qw)],
        [2.0 * (qx * qz - qy * qw),       2.0 * (qy * qz + qx * qw),       1.0 - 2.0 * (qx * qx + qy * qy)],
    ], dtype=np.float64)


def load_collision_triangles(path: Path, out_gates: list | None = None) -> np.ndarray:
    """Load world-space collision triangles from N3CL v2 (aggregate + visible static shapes).
    Optionally appends warp gates (event_type == 5) to out_gates."""
    if not path.is_file():
        return np.zeros((0, 3, 3), dtype=np.float32)

    with open(path, "rb") as f:
        data = f.read()

    if data[:4] != b"N3CL":
        raise ValueError(f"Gecersiz collision imzasi: {data[:4]!r}")
    ver, = struct.unpack_from("<I", data, 4)
    if ver != 2:
        raise ValueError(f"Desteklenmeyen collision surumu: {ver}")

    off = 8 + 8  # skip 2 floats (width, depth)
    tri_count, = struct.unpack_from("<I", data, off)
    off += 4
    tri_bytes = tri_count * 36
    agg_tris = np.frombuffer(data, dtype="<f4", count=tri_count * 9, offset=off).reshape(tri_count, 3, 3).copy()
    off += tri_bytes

    cols, rows = struct.unpack_from("<II", data, off)
    off += 8
    for _ in range(cols * rows):
        present, = struct.unpack_from("<I", data, off)
        off += 4
        if present == 0:
            continue
        n_shapes, = struct.unpack_from("<I", data, off)
        off += 4 + n_shapes * 4
        for _ in range(16):
            n_idx, = struct.unpack_from("<I", data, off)
            off += 4 + n_idx * 4

    shape_tris = []
    if off + 4 <= len(data):
        shape_count, = struct.unpack_from("<I", data, off)
        off += 4
        for _ in range(shape_count):
            flags, = struct.unpack_from("<I", data, off); off += 4
            px, py, pz = struct.unpack_from("<fff", data, off); off += 12
            qx, qy, qz, qw = struct.unpack_from("<ffff", data, off); off += 16
            sx, sy, sz = struct.unpack_from("<fff", data, off); off += 12
            off += 24 + 4  # min, max, radius
            event_id, event_type = struct.unpack_from("<II", data, off); off += 8
            v_count, = struct.unpack_from("<I", data, off); off += 4
            verts = np.frombuffer(data, dtype="<f4", count=v_count * 3, offset=off).reshape(v_count, 3) if v_count else None
            off += v_count * 12
            i_count, = struct.unpack_from("<I", data, off); off += 4
            indices = np.frombuffer(data, dtype="<I", count=i_count, offset=off) if i_count else None
            off += i_count * 4
            p_count, = struct.unpack_from("<I", data, off); off += 4
            off += p_count * (12 + 4 + 12 + 12)

            if out_gates is not None and event_type == 5 and event_id > 0:
                out_gates.append({
                    "eventId": int(event_id),
                    "x": round(float(px), 2),
                    "y": round(float(py), 2),
                    "z": round(float(pz), 2),
                })

            # Skip dynamic doors/events that are invisible by default (keep static objects & gates)
            visible = (event_id == 0) or (event_type in (0, 5))
            if not visible or v_count == 0:
                continue
            mat = _quat_to_mat(qx, qy, qz, qw) @ np.diag([sx, sy, sz])
            w_verts = (verts.astype(np.float64) @ mat.T + np.array([px, py, pz])).astype(np.float32)
            if i_count >= 3:
                f_idx = indices[: (i_count // 3) * 3].reshape(-1, 3)
                valid = np.all(f_idx < v_count, axis=1)
                if np.any(valid):
                    shape_tris.append(w_verts[f_idx[valid]])
            elif v_count >= 3:
                shape_tris.append(w_verts[: (v_count // 3) * 3].reshape(-1, 3, 3))

    if shape_tris:
        return np.concatenate([agg_tris] + shape_tris, axis=0)
    return agg_tris


def bake_zone(
    name: str,
    terrain_path: Path,
    collision_path: Path,
    cell: float,
    radius: float = 0.45,
    height: float = 1.8,
    step: float = 0.35,
    slope_deg: float = 45.0,
):
    t0 = time.perf_counter()
    map_size, heights = load_terrain(terrain_path)
    world_size = (map_size - 1) * 4.0
    cols, rows, terr_y, terr_ny = sample_terrain_grid(map_size, heights, cell)
    cos_slope = math.cos(math.radians(slope_deg))
    tan_slope = math.tan(math.radians(slope_deg))

    raw_gates = []
    tris = load_collision_triangles(collision_path, raw_gates)
    n_tris = len(tris)

    # Classify collision triangles
    if n_tris > 0:
        v0, v1, v2 = tris[:, 0], tris[:, 1], tris[:, 2]
        cross = np.cross(v1 - v0, v2 - v0)
        lens = np.linalg.norm(cross, axis=1)
        valid = lens > 1e-5
        tris = tris[valid]
        normals = cross[valid] / lens[valid, None]
        ny = normals[:, 1]
    else:
        normals = np.zeros((0, 3), dtype=np.float32)
        ny = np.zeros((0,), dtype=np.float32)

    # 1. Start with walkable terrain cells (respecting KO edge margin ~ 8m so routes stay inside playable terrain)
    edge_cells = max(1, int(math.ceil(6.0 / cell)))
    # Store candidate walkable y-values per cell; start with terrain layer
    cell_floors = {}  # (r, c) -> list of y floats
    walk_terr = terr_ny >= cos_slope
    walk_terr[:edge_cells, :] = False
    walk_terr[-edge_cells:, :] = False
    walk_terr[:, :edge_cells] = False
    walk_terr[:, -edge_cells:] = False

    # 2. Rasterize collision triangles into:
    #    - extra walkable floors (bridges, stairs, castle decks): ny >= cos_slope
    #    - vertical obstacles / ceilings (any triangle at cell center with y in [floor + step, floor + height])
    #    - wall blocker intervals (steep triangles |ny| < cos_slope expanded by radius)
    extra_floors = defaultdict(list)  # (r, c) -> [y, ...]
    wall_spans = defaultdict(list)    # (r, c) -> [(y_min, y_max), ...]
    ceil_hits = defaultdict(list)     # (r, c) -> [y, ...]

    for idx in range(len(tris)):
        tri = tris[idx]
        x0, y0, z0 = float(tri[0, 0]), float(tri[0, 1]), float(tri[0, 2])
        x1, y1, z1 = float(tri[1, 0]), float(tri[1, 1]), float(tri[1, 2])
        x2, y2, z2 = float(tri[2, 0]), float(tri[2, 1]), float(tri[2, 2])
        tri_ny = float(ny[idx])

        min_x = min(x0, x1, x2)
        max_x = max(x0, x1, x2)
        min_z = min(z0, z1, z2)
        max_z = max(z0, z1, z2)
        min_y = min(y0, y1, y2)
        max_y = max(y0, y1, y2)

        is_wall = abs(tri_ny) < cos_slope
        if is_wall:
            # Expand wall footprint by agent radius so A* keeps clearance from walls
            pad = radius
            c0 = max(edge_cells, int(math.floor((min_x - pad) / cell)))
            c1 = min(cols - 1 - edge_cells, int(math.floor((max_x + pad) / cell)))
            r0 = max(edge_cells, int(math.floor((min_z - pad) / cell)))
            r1 = min(rows - 1 - edge_cells, int(math.floor((max_z + pad) / cell)))
            if c0 > c1 or r0 > r1:
                continue
            # 2D distance from cell center to triangle's 3 edges in XZ (and point-in-triangle)
            e01x, e01z = x1 - x0, z1 - z0
            e12x, e12z = x2 - x1, z2 - z1
            e20x, e20z = x0 - x2, z0 - z2
            l01 = e01x * e01x + e01z * e01z
            l12 = e12x * e12x + e12z * e12z
            l20 = e20x * e20x + e20z * e20z
            pad2 = pad * pad
            for rr in range(r0, r1 + 1):
                cz = (rr + 0.5) * cell
                for cc in range(c0, c1 + 1):
                    cx = (cc + 0.5) * cell
                    hit = False
                    # Check distance to each edge segment in XZ
                    for ax, az, ex, ez, ll in (
                        (x0, z0, e01x, e01z, l01),
                        (x1, z1, e12x, e12z, l12),
                        (x2, z2, e20x, e20z, l20),
                    ):
                        if ll > 1e-9:
                            t = ((cx - ax) * ex + (cz - az) * ez) / ll
                            if t < 0.0:
                                t = 0.0
                            elif t > 1.0:
                                t = 1.0
                            dx_ = cx - (ax + t * ex)
                            dz_ = cz - (az + t * ez)
                        else:
                            dx_, dz_ = cx - ax, cz - az
                        if dx_ * dx_ + dz_ * dz_ <= pad2:
                            hit = True
                            break
                    if hit:
                        wall_spans[(rr, cc)].append((min_y, max_y))
            continue

        # Walkable floor (tri_ny >= cos_slope) or ceiling (tri_ny <= -cos_slope)
        c0 = max(edge_cells, int(math.floor(min_x / cell)))
        c1 = min(cols - 1 - edge_cells, int(math.floor(max_x / cell)))
        r0 = max(edge_cells, int(math.floor(min_z / cell)))
        r1 = min(rows - 1 - edge_cells, int(math.floor(max_z / cell)))
        if c0 > c1 or r0 > r1:
            continue

        # Barycentric test in XZ
        denom = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2)
        if abs(denom) < 1e-9:
            continue
        inv_d = 1.0 / denom
        is_floor = tri_ny >= cos_slope

        for rr in range(r0, r1 + 1):
            cz = (rr + 0.5) * cell
            for cc in range(c0, c1 + 1):
                cx = (cc + 0.5) * cell
                w0 = ((z1 - z2) * (cx - x2) + (x2 - x1) * (cz - z2)) * inv_d
                if w0 < -1e-4:
                    continue
                w1 = ((z2 - z0) * (cx - x2) + (x0 - x2) * (cz - z2)) * inv_d
                if w1 < -1e-4:
                    continue
                w2 = 1.0 - w0 - w1
                if w2 < -1e-4:
                    continue
                hy = w0 * y0 + w1 * y1 + w2 * y2
                if is_floor:
                    extra_floors[(rr, cc)].append(hy)
                else:
                    ceil_hits[(rr, cc)].append(hy)

    # 3. Build layered nodes per cell, applying vertical clearance & wall blocking
    nodes_x = []
    nodes_y = []
    nodes_z = []
    cell_offsets = np.zeros(cols * rows + 1, dtype=np.uint32)
    cell_node_lists = []  # indexed by r * cols + c -> list of node ids

    for rr in range(rows):
        cz = (rr + 0.5) * cell
        for cc in range(cols):
            cell_idx = rr * cols + cc
            cell_offsets[cell_idx] = len(nodes_x)
            cands = []
            if walk_terr[rr, cc]:
                cands.append(float(terr_y[rr, cc]))
            ef = extra_floors.get((rr, cc))
            if ef:
                cands.extend(ef)
            if not cands:
                cell_node_lists.append(())
                continue

            # Sort ascending and merge floors within 0.6m (keep higher floor, e.g. bridge deck over ground close by)
            cands.sort()
            merged = []
            for y in cands:
                if merged and (y - merged[-1]) < 0.6:
                    merged[-1] = y
                else:
                    merged.append(y)

            # Filter out floors that lack vertical headroom (ceiling or wall blocking [y + step, y + height])
            wspans = wall_spans.get((rr, cc))
            ceils = ceil_hits.get((rr, cc))
            kept = []
            for i, y in enumerate(merged):
                blocked = False
                # Another floor right above within body height (tight space under bridge)
                if i + 1 < len(merged) and (merged[i + 1] - y) < height:
                    blocked = True
                if not blocked and ceils:
                    for cy in ceils:
                        if y + step < cy < y + height:
                            blocked = True
                            break
                if not blocked and wspans:
                    lo = y + step
                    hi = y + height
                    for wy0, wy1 in wspans:
                        if wy1 > lo and wy0 < hi:
                            blocked = True
                            break
                if not blocked:
                    kept.append(y)

            if not kept:
                cell_node_lists.append(())
                continue

            cx = (cc + 0.5) * cell
            ids = []
            for y in kept:
                nid = len(nodes_x)
                nodes_x.append(cx)
                nodes_y.append(y)
                nodes_z.append(cz)
                ids.append(nid)
            cell_node_lists.append(tuple(ids))

    node_count = len(nodes_x)
    cell_offsets[cols * rows] = node_count

    # 4. Build 8-neighbour directed edges (matching NavMesh: max vertical step = max(step, dist * tan(slope)))
    max_dy_ortho = max(step, cell * tan_slope)
    max_dy_diag = max(step, cell * math.sqrt(2.0) * tan_slope)
    dirs = (
        (-1, 0, max_dy_ortho, False),
        (1, 0, max_dy_ortho, False),
        (0, -1, max_dy_ortho, False),
        (0, 1, max_dy_ortho, False),
        (-1, -1, max_dy_diag, True),
        (-1, 1, max_dy_diag, True),
        (1, -1, max_dy_diag, True),
        (1, 1, max_dy_diag, True),
    )

    first_edge = np.zeros(node_count, dtype=np.uint32)
    edge_count_arr = np.zeros(node_count, dtype=np.uint32)
    edges = []

    for rr in range(rows):
        row_base = rr * cols
        for cc in range(cols):
            src_ids = cell_node_lists[row_base + cc]
            if not src_ids:
                continue
            for sid in src_ids:
                sy = nodes_y[sid]
                start_e = len(edges)
                for dr, dc, max_dy, is_diag in dirs:
                    nr, nc = rr + dr, cc + dc
                    if nr < 0 or nr >= rows or nc < 0 or nc >= cols:
                        continue
                    dst_ids = cell_node_lists[nr * cols + nc]
                    if not dst_ids:
                        continue
                    # Prevent diagonal corner-cutting around walls: both cardinal neighbors must have a compatible node
                    if is_diag:
                        n1 = cell_node_lists[rr * cols + nc]
                        n2 = cell_node_lists[nr * cols + cc]
                        if not n1 or not n2:
                            continue
                        ok1 = any(abs(nodes_y[k] - sy) <= max_dy_ortho for k in n1)
                        ok2 = any(abs(nodes_y[k] - sy) <= max_dy_ortho for k in n2)
                        if not (ok1 and ok2):
                            continue
                    best_dst = -1
                    best_dy = max_dy + 1e-5
                    for did in dst_ids:
                        dy = abs(nodes_y[did] - sy)
                        if dy <= best_dy:
                            best_dy = dy
                            best_dst = did
                    if best_dst >= 0:
                        edges.append(best_dst)
                first_edge[sid] = start_e
                edge_count_arr[sid] = len(edges) - start_e

    edge_count = len(edges)

    # 5. Pack KONAV001 binary
    header = struct.pack(
        "<8sfffffffIIIIII",
        b"KONAV001",
        float(world_size),
        float(world_size),
        float(cell),
        float(radius),
        float(height),
        float(step),
        float(slope_deg),
        cols,
        rows,
        node_count,
        edge_count,
        cols * rows + 1,
        node_count,
    )
    assert len(header) == 60

    node_dtype = np.dtype([("x", "<f4"), ("y", "<f4"), ("z", "<f4"), ("first", "<u4"), ("count", "<u4")])
    node_buf = np.empty(node_count, dtype=node_dtype)
    node_buf["x"] = np.asarray(nodes_x, dtype="<f4")
    node_buf["y"] = np.asarray(nodes_y, dtype="<f4")
    node_buf["z"] = np.asarray(nodes_z, dtype="<f4")
    node_buf["first"] = first_edge
    node_buf["count"] = edge_count_arr

    edge_buf = np.asarray(edges, dtype="<u4")
    cell_nodes_buf = np.arange(node_count, dtype="<u4")

    nav_bytes = header + node_buf.tobytes() + edge_buf.tobytes() + cell_offsets.tobytes() + cell_nodes_buf.tobytes()
    expected = 60 + node_count * 20 + (edge_count + (cols * rows + 1) + node_count) * 4
    assert len(nav_bytes) == expected, f"Size mismatch: {len(nav_bytes)} != {expected}"

    elapsed = time.perf_counter() - t0
    return {
        "nav_bytes": nav_bytes,
        "world_size": world_size,
        "cell": cell,
        "radius": radius,
        "height": height,
        "step": step,
        "slope": slope_deg,
        "nodes": node_count,
        "edges": edge_count,
        "tris": len(tris),
        "gates": raw_gates,
        "elapsed": elapsed,
    }


def format_zone_gates(key: int, zone_name: str, raw_gates: list) -> list:
    zone = key // 10
    out = []
    for idx, g in enumerate(raw_gates):
        eid = g["eventId"]
        out.append({
            "id": 900000 + key * 100 + idx + 1,
            "name": f"Gate #{eid} ({int(round(g['x']))}, {int(round(g['z']))})",
            "zone": zone,
            "x": g["x"],
            "y": g["y"],
            "z": g["z"],
            "ssid": 0,
            "type": 5,
            "tag": zone_name,
            "eventId": eid,
            "objectId": 0,
            "nation": 0,
        })
    return out


def main():
    ap = argparse.ArgumentParser(description="Bake 1298 Godot zones into KO-Clientless KONAV001 levelbakes.")
    ap.add_argument("--godot", default=r"C:\Users\SMTSYLK\Desktop\KnightOnline-Godot", help="KnightOnline-Godot klasoru")
    ap.add_argument("--out", default=None, help="Cikti levelbakes/ko_1298 klasoru")
    ap.add_argument("--gates-only", action="store_true", help="Sadece gate listesini manifest.json ve gates.json icine yaz")
    args = ap.parse_args()

    godot_dir = Path(args.godot)
    zones_dir = godot_dir / "converted" / "zones"
    tex_dir = godot_dir / "converted" / "textures"
    index_path = zones_dir / "index.json"
    if not index_path.is_file():
        print(f"HATA: {index_path} bulunamadi", file=sys.stderr)
        sys.exit(1)

    if args.out:
        out_root = Path(args.out)
    else:
        out_root = Path(__file__).resolve().parent.parent / "public" / "levelbakes" / "ko_1298"
    out_root.mkdir(parents=True, exist_ok=True)

    index = json.loads(index_path.read_text(encoding="utf-8"))
    baked_cache = {}  # zone_name -> bake result dict
    all_gates = []
    written = 0

    for key_str, meta in sorted(index.items(), key=lambda kv: int(kv[0])):
        key = int(key_str)
        name = meta["name"]
        terrain_path = zones_dir / f"{name}.terrain"
        if not terrain_path.is_file():
            continue

        collision_path = zones_dir / f"{name}_collision.bin"
        zone_out = out_root / str(key)

        if args.gates_only:
            raw_gates = []
            load_collision_triangles(collision_path, raw_gates)
            zone_gates = format_zone_gates(key, name, raw_gates)
            all_gates.extend(zone_gates)
            manifest_path = zone_out / "manifest.json"
            if manifest_path.is_file():
                m = json.loads(manifest_path.read_text(encoding="utf-8"))
                m["gates"] = zone_gates
                manifest_path.write_text(json.dumps(m, indent=2, ensure_ascii=False), encoding="utf-8")
                print(f"[GATES] key={key} ({name}): {len(zone_gates)} gate yazildi", flush=True)
            written += 1
            continue

        world_size = float(meta.get("world_size", (meta["map_size"] - 1) * meta.get("tile_size", 4)))
        cell = 1.0 if world_size <= 512.0 else 2.0

        if name not in baked_cache:
            print(f"[BAKE] {name} (world={world_size:.0f}m, cell={cell}m) ...", flush=True)
            baked_cache[name] = bake_zone(name, terrain_path, collision_path, cell=cell)
            b = baked_cache[name]
            print(
                f"  -> {b['nodes']:,} dugum, {b['edges']:,} kenar, {b['tris']:,} carpisma ucgeni, "
                f"{len(b['gates'])} gate, {len(b['nav_bytes'])/1048576:.2f} MB ({b['elapsed']:.2f}s)",
                flush=True,
            )

        b = baked_cache[name]
        zone_out.mkdir(parents=True, exist_ok=True)
        zone_gates = format_zone_gates(key, name, b["gates"])
        all_gates.extend(zone_gates)

        nav_file = zone_out / "navigation.bin"
        nav_file.write_bytes(b["nav_bytes"])
        nav_sha = hashlib.sha256(b["nav_bytes"]).hexdigest()

        # Find minimap PNG (prefer converted/textures/<minimap>, fallback <name>_color.png)
        minimap_rel = meta.get("minimap") or ""
        img_src = None
        if minimap_rel and (tex_dir / minimap_rel).is_file():
            img_src = tex_dir / minimap_rel
        elif (zones_dir / f"{name}_color.png").is_file():
            img_src = zones_dir / f"{name}_color.png"

        img_name = f"{key}.png"
        img_w = img_h = 0
        if img_src:
            img_dst = zone_out / img_name
            shutil.copy2(img_src, img_dst)
            with Image.open(img_dst) as im:
                img_w, img_h = im.size
        else:
            img_name = ""

        manifest = {
            "format": "KOWebMap",
            "version": 1,
            "profile": "ko_1298",
            "zoneId": key,
            "sourceName": name,
            "name": ZONE_DISPLAY_NAMES.get(key, f"{name} (1298)"),
            "bounds": {"minX": 0, "minZ": 0, "maxX": b["world_size"], "maxZ": b["world_size"]},
            "coordinates": {"up": "Y", "units": "metres", "imageLeft": "minX", "imageTop": "maxZ"},
            "image": {"width": img_w, "height": img_h, "full": img_name},
            "gates": zone_gates,
            "navigation": {
                "file": "navigation.bin",
                "sha256": nav_sha,
                "cell": b["cell"],
                "radius": b["radius"],
                "height": b["height"],
                "step": b["step"],
                "slope": b["slope"],
                "nodes": b["nodes"],
                "edges": b["edges"],
                "algorithm": "A*; shortest 3D distance on baked 8-neighbour layered graph (1298 N3TR+N3CL)",
                "endpointSnapMax": 3,
            },
        }
        (zone_out / "manifest.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False), encoding="utf-8")
        print(f"[OK] key={key} ({manifest['name']}) -> {zone_out} (img={img_w}x{img_h}, gates={len(zone_gates)})", flush=True)
        written += 1

    (out_root / "gates.json").write_text(json.dumps(all_gates, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"\nTamamlandi: {written} harita, toplam {len(all_gates)} gate -> {out_root / 'gates.json'}")


if __name__ == "__main__":
    main()
