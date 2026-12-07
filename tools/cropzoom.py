import zlib, struct, sys

def crop_zoom(src, dst, x0, y0, cw, ch, sc):
    d = open(src, "rb").read()
    p = d.split(b"\n", 3)
    w, h = map(int, p[1].split())
    px = p[3]
    rows = []
    for y in range(ch):
        row = b""
        for x in range(cw):
            i = ((y0 + y) * w + (x0 + x)) * 3
            row += px[i:i + 3] * sc
        for _ in range(sc):
            rows.append(b"\x00" + row)
    raw = b"".join(rows)
    W, H = cw * sc, ch * sc
    def ck(t, dd):
        c = t + dd
        return struct.pack(">I", len(dd)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)
    open(dst, "wb").write(b"\x89PNG\r\n\x1a\n" + ck(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
                          + ck(b"IDAT", zlib.compress(raw, 6)) + ck(b"IEND", b""))
    print("ok", W, H)

if __name__ == "__main__":
    crop_zoom(sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]),
              int(sys.argv[5]), int(sys.argv[6]), int(sys.argv[7]))
