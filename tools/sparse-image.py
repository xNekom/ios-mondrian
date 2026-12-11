"""Read and write Android sparse images as if they were raw block devices.

The iOS root images in this tree are Android sparse images (`simg2simg`
output, magic 0xED26FF3A): a 64 GiB HFS+ volume whose used blocks are stored
as raw chunks. The cache patcher (`tools/dsc-patch.py`) and the HFS reader
(`tools/hfs-audit.py`) both address the image by byte offset, so this module
hands them a file-like object instead of the plain file:

    from sparse_image import open_image
    img = open_image("out/ios-root-bundle.simg", "r+b")
    img.seek(1024); img.read(512)

`read` returns zeros for fill and "don't care" chunks, which is what the
volume holds there. `write` is only accepted inside a raw chunk: converting a
fill chunk would change the file layout, and no caller needs it today.
"""

import struct

MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_FILL = 0xCAC2
CHUNK_DONT_CARE = 0xCAC3
CHUNK_CRC32 = 0xCAC4


class SparseImage:
    def __init__(self, path, mode="rb"):
        self.path = path
        self.mode = mode
        self.file = open(path, mode)
        header = self.file.read(28)
        if len(header) < 28:
            raise ValueError("%s: short sparse header" % path)
        (magic, major, minor, file_hdr, chunk_hdr, block, total_blocks,
         total_chunks, checksum) = struct.unpack("<IHHHHIIII", header)
        if magic != MAGIC:
            raise ValueError("%s: not an Android sparse image" % path)
        if (major, minor) != (1, 0):
            raise ValueError("%s: sparse version %d.%d" % (path, major, minor))
        self.block = block
        self.chunks = []        # (first block, type, data offset, blocks)
        self.file.seek(file_hdr)
        out = 0
        for _ in range(total_chunks):
            hdr = self.file.read(chunk_hdr)
            if len(hdr) < 12:
                raise ValueError("%s: short chunk header" % path)
            ctype, _reserved, blocks, total = struct.unpack("<HHII", hdr)
            data = self.file.tell()
            self.chunks.append((out, ctype, data, blocks))
            self.file.seek(total - chunk_hdr, 1)
            out += blocks
        self.size = out * block
        if total_blocks and total_blocks != out:
            raise ValueError("%s: %d blocks in the header, %d in the chunks"
                             % (path, total_blocks, out))
        self.pos = 0

    # file protocol ---------------------------------------------------------
    def seek(self, offset, whence=0):
        if whence == 0:
            self.pos = offset
        elif whence == 1:
            self.pos += offset
        else:
            self.pos = self.size + offset
        if self.pos < 0:
            raise ValueError("negative seek")
        return self.pos

    def tell(self):
        return self.pos

    def close(self):
        self.file.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _chunk_at(self, block):
        best = None
        for first, ctype, data, blocks in self.chunks:
            if first <= block < first + blocks:
                return first, ctype, data, blocks
            if first > block:
                break
            best = (first, ctype, data, blocks)
        return best if best and best[0] <= block < best[0] + best[3] else None

    def read(self, count=-1):
        if count is None or count < 0:
            count = self.size - self.pos
        count = min(count, self.size - self.pos)
        out = bytearray()
        while count > 0:
            block = self.pos // self.block
            hit = self._chunk_at(block)
            if hit is None:
                out += b"\x00" * count
                self.pos += count
                break
            first, ctype, data, blocks = hit
            inside = self.pos - first * self.block
            span = min(count, blocks * self.block - inside)
            if ctype == CHUNK_RAW:
                self.file.seek(data + inside)
                out += self.file.read(span)
            elif ctype == CHUNK_FILL:
                self.file.seek(data)
                pattern = self.file.read(4)
                out += (pattern * ((span + 3) // 4))[:span]
            else:
                out += b"\x00" * span
            self.pos += span
            count -= span
        return bytes(out)

    def write(self, data):
        view = memoryview(data)
        while view:
            block = self.pos // self.block
            hit = self._chunk_at(block)
            if hit is None:
                raise ValueError("write outside the image")
            first, ctype, offset, blocks = hit
            if ctype != CHUNK_RAW:
                raise ValueError("write inside a %#x chunk is not supported"
                                 % ctype)
            inside = self.pos - first * self.block
            span = min(len(view), blocks * self.block - inside)
            self.file.seek(offset + inside)
            self.file.write(view[:span])
            self.pos += span
            view = view[span:]
        return len(data)


def is_sparse(path):
    with open(path, "rb") as f:
        head = f.read(4)
    return len(head) == 4 and struct.unpack("<I", head)[0] == MAGIC


def open_image(path, mode="rb"):
    """A raw-file stand-in for PATH: the file itself, or a SparseImage."""
    if is_sparse(path):
        return SparseImage(path, mode)
    return open(path, mode)
