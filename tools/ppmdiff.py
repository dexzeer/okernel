import sys

def read_ppm(p):
    d = open(p, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def diff_pixels(pa, wa, ha, pb, wb, hb):
    n = 0
    minx = miny = 10 ** 9
    maxx = maxy = -1
    for y in range(min(ha, hb)):
        for x in range(min(wa, wb)):
            i = (y * wa + x) * 3
            j = (y * wb + x) * 3
            if pa[i:i + 3] != pb[j:j + 3]:
                n += 1
                if x < minx: minx = x
                if x > maxx: maxx = x
                if y < miny: miny = y
                if y > maxy: maxy = y
    return n, (minx, miny, maxx, maxy) if n else None

if __name__ == "__main__":
    wa, ha, a = read_ppm(sys.argv[1])
    wb, hb, b = read_ppm(sys.argv[2])
    print("sizes", (wa, ha), (wb, hb))
    n, bbox = diff_pixels(a, wa, ha, b, wb, hb)
    print("diff", n, "bbox", bbox)
