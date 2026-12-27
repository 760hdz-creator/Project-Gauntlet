"""Gauntlet: Dark Legacy (Xbox) ANIM.PS2 skeleton + animation parser.

Pure stdlib, Python 3.9+, importable inside Blender. Format notes with
evidence tags are in ANIM_FORMAT.md next to this file.

    trees = load_file(path)            # every "atree" header in the file
    nodes = load_skeleton(path)        # node table of the first header
    seqs  = load_anims(path)           # sequences of the first header that has any
    pose  = sample(seq, nodes, frame)  # per-node local transform, as the game computes it
    world = world_matrices(pose, nodes)

Conventions (from the game code, see ANIM_FORMAT.md):
  * Matrices are 4x4, row-major, ROW vectors: v' = v * M, translation in row 3.
  * world(node) = local(node) * world(parent).
  * local = S * R with translation (bind + animated xyz) written into row 3.
  * Angles are radians, stored as (pitch, yaw, roll) = rotation about (X, Y, Z).
  * Elementary matrices (upper 3x3, rows):
        P(a) = [1,0,0],[0,c,-s],[0,s,c]
        Y(a) = [c,0,-s],[0,1,0],[s,0,c]
        R(a) = [c,-s,0],[s,c,0],[0,0,1]
    order "PYR" (track flag 0x8000, CreatePYRMatrix): M = R * Y * P
    order "RYP" (flag clear,        CreateRYPMatrix): M = P * Y * R
"""
import math
import struct
import sys

PI = math.pi
F_PITCH, F_YAW, F_ROLL = 0x001, 0x002, 0x004
F_X, F_Y, F_Z = 0x010, 0x020, 0x040
F_SX, F_SY, F_SZ = 0x100, 0x200, 0x400
F_ANY = 0x0FFF          # node is animated in this sequence if any of these is set
F_COMPRESSED = 0x2000   # keys after the first are u8 indices into delta tables
F_CONSTANT = 0x4000     # one key only, no key bitmask
F_PYR_ORDER = 0x8000    # CreatePYRMatrix, else CreateRYPMatrix

NODE_SIZE = 0x3C
SEQ_SIZE = 0x30
DIR_SIZE = 0x24


def _f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def _cstr(b):
    return b.split(b"\0", 1)[0].decode("latin-1")


class Node:
    """One record of the node table (0x3C bytes)."""

    def __init__(self, index, data, off):
        raw = data[off:off + NODE_SIZE]
        self.index = index
        self.name = _cstr(raw[0:0x20])
        self.name_tail = raw[0x14:0x20]          # particle-system parameters when type == 4
        self.bind_translation = struct.unpack_from("<3f", raw, 0x20)
        self.type, flags, pad = struct.unpack_from("<hBB", raw, 0x2C)
        self.flags = flags
        self.pad = pad
        self.no_mesh = bool(flags & 1)           # dummy transform node, no model object
        self.mb_flags, self.track_offset, self.parent = struct.unpack_from("<IIi", raw, 0x30)
        # the file stores no bind rotation or scale: identity / (1,1,1)
        self.bind_rotation = (0.0, 0.0, 0.0)
        self.bind_scale = (1.0, 1.0, 1.0)

    def object_name(self, prefix):
        """Model object this node drives: (prefix + node name)[:15]; None for dummy nodes."""
        if self.no_mesh or not self.name:
            return None
        return (prefix[:15] + self.name)[:15]

    def __repr__(self):
        return "Node(%d, %r, parent=%d)" % (self.index, self.name, self.parent)


class Track:
    """Keys of one node in one sequence."""

    def __init__(self, tree, node_index, seq_index, num_frames):
        self.node_index = node_index
        self.flags = 0
        self.ncomp = 0
        self.offset = 0
        self._tree = tree
        self._num_frames = num_frames
        self._keys = None
        node = tree.nodes[node_index]
        if node.type == 1 and tree.anim_header is not None:
            o = tree.anim_header + node.track_offset + seq_index * 8
            self.flags, self.ncomp, self.offset = struct.unpack_from("<HHI", tree.data, o)

    animated = property(lambda s: bool(s.flags & F_ANY))
    constant = property(lambda s: bool(s.flags & F_CONSTANT))
    compressed = property(lambda s: bool(s.flags & F_COMPRESSED))
    order = property(lambda s: "PYR" if s.flags & F_PYR_ORDER else "RYP")

    def _unpack(self, vals):
        """Spread `ncomp` stored components over (pyr, xyz, scale) defaults."""
        it = iter(vals)
        fl = self.flags
        pyr = [next(it) if fl & m else 0.0 for m in (F_PITCH, F_YAW, F_ROLL)]
        xyz = [next(it) if fl & m else 0.0 for m in (F_X, F_Y, F_Z)]
        scl = [next(it) if fl & m else 1.0 for m in (F_SX, F_SY, F_SZ)]
        return pyr, xyz, scl

    def keys(self):
        """[(frame, pyr, xyz, scale)] with absolute (decompressed) float32 values.

        The first key is always frame 0. Empty list when the node is not animated."""
        if self._keys is not None:
            return self._keys
        t = self._tree
        self._keys = keys = []
        if not self.animated:
            return keys
        d = t.data
        n = self.ncomp
        p = t.key_base + self.offset
        if self.constant:
            keys.append((0,) + tuple(self._unpack(struct.unpack_from("<%df" % n, d, p))))
            return keys
        nf = self._num_frames
        words = (nf + 31) >> 5
        mask = struct.unpack_from("<%dI" % words, d, p) if words else ()
        p += words * 4
        # bit 0 is never tested by the game: the first key is frame 0 by definition
        frames = [0] + [f for f in range(1, nf) if mask[f >> 5] >> (f & 31) & 1]
        first = struct.unpack_from("<%df" % n, d, p)
        p += n * 4
        keys.append((0,) + tuple(self._unpack(first)))
        if self.compressed:
            fl = self.flags
            tabs = ([t.pyr_table] * bin(fl & 0x007).count("1")
                    + [t.xyz_table] * bin(fl & 0x070).count("1")
                    + [t.scale_table] * bin(fl & 0x700).count("1"))
            cur = list(first)
            for f in frames[1:]:
                idx = d[p:p + n]
                p += n
                cur = [_f32(c + tab[i]) for c, tab, i in zip(cur, tabs, idx)]
                keys.append((f,) + tuple(self._unpack(cur)))
        else:
            for f in frames[1:]:
                keys.append((f,) + tuple(self._unpack(struct.unpack_from("<%df" % n, d, p))))
                p += n * 4
        self.data_end = p
        return keys

    def sample(self, frame):
        """(pyr, xyz, scale) as GetAnimAngXYZVal returns them for forward playback.

        `frame` is a float already clamped to [0, num_frames-1]. xyz is the
        animated offset only (the bind translation is added by the caller)."""
        keys = self.keys()
        if not keys:
            return [0.0] * 3, [0.0] * 3, [1.0] * 3
        if self.constant or frame == 0.0:
            k = keys[0]
            return list(k[1]), list(k[2]), list(k[3])
        # last key with frame < `frame` is "cur", the following one is "next"
        i = 0
        while i + 1 < len(keys) and keys[i + 1][0] < frame:
            i += 1
        if i + 1 >= len(keys):
            # past the last key: the game clamps the frame to it
            k = keys[-1]
            return [_wrap(a) for a in k[1]], list(k[2]), list(k[3])
        cur, nxt = keys[i], keys[i + 1]
        if nxt[0] - frame > 0.125:
            t = (frame - cur[0]) * _f32(1.0 / (nxt[0] - cur[0]))
            pyr = []
            for a, b in zip(cur[1], nxt[1]):
                dlt = _f32(b - a)
                # a jump of 90 degrees or more is not interpolated: the old key is held
                pyr.append(_f32(dlt * t + a) if -PI / 2 < dlt < PI / 2 else a)
            xyz = [_f32((b - a) * t + a) for a, b in zip(cur[2], nxt[2])]
            scl = [_f32((b - a) * t + a) for a, b in zip(cur[3], nxt[3])]
        else:
            pyr, xyz, scl = list(nxt[1]), list(nxt[2]), list(nxt[3])
        return [_wrap(a) for a in pyr], xyz, scl


def _wrap(a):
    if a > PI:
        return _f32(a - 2 * PI)
    if a <= -PI:
        return _f32(a + 2 * PI)
    return a


class Sequence:
    """One record of the sequence table (0x30 bytes) plus its per-node tracks."""

    def __init__(self, tree, index, off):
        d = tree.data
        self.index = index
        self.name = _cstr(d[off:off + 0x20])
        (self.num_frames, self.rate, self.loop, self.flags, self.pad27,
         self.word28, self.flags2a, self.pad2b, self.texmod) = struct.unpack_from("<hhhBBHBBi", d, off + 0x20)
        self.fix_pos = bool(self.flags & 1)            # AnimFixPos applied when the sequence is started
        self.texmod_reverse = bool(self.flags2a & 1)   # texture-mod frame counted from the end
        # seconds per frame = (1/30) * rate/30 * instance speed; rate <= 0 means "keep speed"
        self.fps = 900.0 / self.rate if self.rate > 0 else 30.0
        self.tree = tree
        self.nodes = tree.nodes
        self.tracks = [Track(tree, n, index, self.num_frames) for n in range(len(tree.nodes))]

    def __repr__(self):
        return "Sequence(%d, %r, frames=%d, rate=%d, loop=%d)" % (
            self.index, self.name, self.num_frames, self.rate, self.loop)


class AnimTree:
    """One named header ("atree") of an ANIM.PS2 file: nodes + sequences."""

    def __init__(self, data, dir_name, off):
        self.data = data
        self.dir_name = dir_name
        self.offset = off
        (self.seq_offset, self.anim_header_offset, self.oanim_offset, self.node_offset,
         self.num_nodes, self.num_seqs) = struct.unpack_from("<6I", data, off)
        self.name = _cstr(data[off + 0x18:off + 0x38])
        self.nodes = [Node(i, data, off + self.node_offset + i * NODE_SIZE) for i in range(self.num_nodes)]
        self.anim_header = None
        self.pyr_table = self.xyz_table = self.scale_table = ()
        self.key_base = 0
        if self.anim_header_offset:
            a = self.anim_header = off + self.anim_header_offset
            (o_pyr, o_xyz, o_scl, o_keys, self.track_tables_offset,
             self.hdr_num_seqs, self.hdr_num_nodes) = struct.unpack_from("<7I", data, a)
            self.key_base = a + o_keys
            # a zero offset means "no table" (it would alias the header itself)
            self.pyr_table = struct.unpack_from("<256f", data, a + o_pyr) if o_pyr else ()
            self.xyz_table = struct.unpack_from("<256f", data, a + o_xyz) if o_xyz else ()
            self.scale_table = struct.unpack_from("<256f", data, a + o_scl) if o_scl else ()
        self.sequences = [Sequence(self, i, off + self.seq_offset + i * SEQ_SIZE) for i in range(self.num_seqs)]

    def find_sequence(self, name):
        for s in self.sequences:
            if s.name == name:
                return s
        return None

    def __repr__(self):
        return "AnimTree(%r, nodes=%d, seqs=%d)" % (self.name, self.num_nodes, self.num_seqs)


def load_file(path):
    """All atree headers of an ANIM.PS2 file, in directory order (may be empty)."""
    with open(path, "rb") as f:
        data = f.read()
    count, version, dir_off = struct.unpack_from("<hHI", data, 0)
    if version & 0x8000 or not 0 <= count < 4096 or dir_off + count * DIR_SIZE > len(data):
        raise ValueError("%s: not an ANIM.PS2 file" % path)
    trees = []
    for i in range(count):
        e = dir_off + i * DIR_SIZE
        # the name field is 32 bytes; bytes after the terminator are uninitialised junk
        name = _cstr(data[e:e + 0x20])
        off, = struct.unpack_from("<I", data, e + 0x20)
        trees.append(AnimTree(data, name, off))
    return trees


def load_skeleton(path, name=None):
    """Node list of the header called `name` (default: first header of the file)."""
    trees = load_file(path)
    for t in trees:
        if name is None or t.name == name or t.dir_name == name:
            return t.nodes
    raise KeyError(name)


def load_anims(path, name=None):
    """Sequence list of the header called `name` (default: first header with sequences)."""
    trees = load_file(path)
    for t in trees:
        if (name is None and t.sequences) or (name is not None and name in (t.name, t.dir_name)):
            return t.sequences
    return []


def _base_name(n):
    # the class bank names some dummy nodes with an exporter suffix (ROOT_LHIP_2)
    return n[:-2] if n.endswith("_2") else n


def _track_map(seq, skeleton):
    """Track for every node of `skeleton`: by index when the tables line up, else by name."""
    own = seq.nodes
    if skeleton is own:
        return seq.tracks
    if len(skeleton) == len(own) and all(a.parent == b.parent for a, b in zip(skeleton, own)):
        return seq.tracks
    by_name = {_base_name(n.name): seq.tracks[n.index] for n in own}
    return [by_name.get(_base_name(n.name)) for n in skeleton]


class Local:
    """Local transform of one node."""
    __slots__ = ("translation", "rotation", "scale", "order", "animated")

    def __init__(self, translation, rotation, scale, order, animated):
        self.translation = translation   # (x, y, z) = bind + animated offset
        self.rotation = rotation         # (pitch, yaw, roll) radians
        self.scale = scale               # (sx, sy, sz)
        self.order = order               # "PYR" or "RYP", see module docstring
        self.animated = animated

    def matrix(self):
        return local_matrix(self)

    def __iter__(self):
        return iter((self.translation, self.rotation, self.scale))

    def __repr__(self):
        return "Local(t=%r, pyr=%r, s=%r, %s)" % (self.translation, self.rotation, self.scale, self.order)


def clamp_frame(seq, frame):
    """The game's frame clamp: [0, num_frames - 1]."""
    return float(max(0.0, min(float(frame), float(seq.num_frames - 1))))


def sample(seq, skeleton, frame):
    """Per-node Local for `seq` at `frame` (float, in frames), no cross-fade, no mirror.

    Pass the animation bank's own node list as `skeleton` to get the game's
    exact numbers: the game builds a player from the bank's node table."""
    if skeleton is None:
        skeleton = seq.nodes
    frame = clamp_frame(seq, frame)
    out = []
    for node, trk in zip(skeleton, _track_map(seq, skeleton)):
        bind = node.bind_translation
        if trk is None or not trk.animated:
            out.append(Local(tuple(bind), (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), "RYP", False))
            continue
        pyr, xyz, scl = trk.sample(frame)
        out.append(Local(tuple(_f32(a + b) for a, b in zip(xyz, bind)), tuple(pyr), tuple(scl), trk.order, True))
    return out


def euler_matrix(pyr, order="RYP"):
    """3x3 rotation (rows) as CreatePYRMatrix / CreateRYPMatrix build it."""
    cp, sp = math.cos(pyr[0]), math.sin(pyr[0])
    cy, sy = math.cos(pyr[1]), math.sin(pyr[1])
    cr, sr = math.cos(pyr[2]), math.sin(pyr[2])
    P = [[1, 0, 0], [0, cp, -sp], [0, sp, cp]]
    Y = [[cy, 0, -sy], [0, 1, 0], [sy, 0, cy]]
    R = [[cr, -sr, 0], [sr, cr, 0], [0, 0, 1]]
    return _mul3(_mul3(R, Y), P) if order == "PYR" else _mul3(_mul3(P, Y), R)


def _mul3(a, b):
    return [[a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] for j in range(3)] for i in range(3)]


def local_matrix(loc):
    """4x4 row-vector matrix: rows 0-2 = scale[i] * rotation row i, row 3 = translation."""
    r = euler_matrix(loc.rotation, loc.order)
    s = loc.scale
    m = [[r[i][0] * s[i], r[i][1] * s[i], r[i][2] * s[i], 0.0] for i in range(3)]
    m.append([loc.translation[0], loc.translation[1], loc.translation[2], 1.0])
    return m


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def world_matrices(pose, skeleton):
    """World matrix per node: world = local * world(parent). Parents precede children."""
    out = []
    for node, loc in zip(skeleton, pose):
        m = local_matrix(loc)
        out.append(mat_mul(m, out[node.parent]) if node.parent >= 0 else m)
    return out


def world_positions(seq, skeleton, frame):
    return [tuple(m[3][:3]) for m in world_matrices(sample(seq, skeleton, frame), skeleton)]


def print_tree(tree, out=sys.stdout):
    out.write("%s: %d nodes, %d sequences\n" % (tree.name, tree.num_nodes, tree.num_seqs))
    depth = {}
    for n in tree.nodes:
        depth[n.index] = depth[n.parent] + 1 if n.parent >= 0 else 0
        out.write("  %2d %s%-16s parent=%-2d type=%d %s bind=(%.4f, %.4f, %.4f)\n" % (
            n.index, "  " * depth[n.index], n.name, n.parent, n.type,
            "dummy" if n.no_mesh else "mesh ", n.bind_translation[0], n.bind_translation[1], n.bind_translation[2]))
    for s in tree.sequences:
        anim = sum(1 for t in s.tracks if t.animated)
        out.write("  seq %3d %-20s frames=%-4d rate=%-3d (%.1f fps) loop=%d flags=%02x texmod=%d tracks=%d\n" % (
            s.index, s.name, s.num_frames, s.rate, s.fps, s.loop, s.flags, s.texmod, anim))


def main(argv):
    if len(argv) < 2:
        print("usage: gdl_anim.py ANIM.PS2 [ANIM.PS2 ...]")
        return 2
    for path in argv[1:]:
        print(path)
        for tree in load_file(path):
            print_tree(tree)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
