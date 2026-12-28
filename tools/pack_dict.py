import json, struct, sys

def fnv1a32(b: bytes) -> int:
    h = 2166136261
    for c in b:
        h ^= c
        h = (h * 16777619) & 0xffffffff
    return h | 1

def build_table(mapping: dict, pool: bytearray, cap_min: int):
    cap = 64
    while cap < max(cap_min, len(mapping) * 3):
        cap *= 2
    slots = [None] * cap
    for k, v in mapping.items():
        kb = k.encode('utf-8')
        vb = v.encode('utf-8')
        key_off = len(pool)
        pool.extend(kb + b'\x00')
        val_off = len(pool)
        pool.extend(vb + b'\x00')
        h = fnv1a32(kb)
        idx = h & (cap - 1)
        while slots[idx] is not None:
            idx = (idx + 1) & (cap - 1)
        slots[idx] = (h, key_off, val_off)
    return slots

def pack(global_map: dict, ctx_flat: dict, out_path: str, safe_map: dict | None = None):
    safe_map = safe_map or {}
    pool = bytearray(b'\x00')
    gslots = build_table(global_map, pool, 64)
    cslots = build_table(ctx_flat, pool, 64)
    sslots = build_table(safe_map, pool, 16) if safe_map else []

    header_size = 32
    g_off = header_size
    c_off = g_off + len(gslots) * 16
    s_off = c_off + len(cslots) * 16
    pool_off = s_off + len(sslots) * 16
    total_size = pool_off + len(pool)

    buf = bytearray(total_size)
    # Magic stays EDEMZH01; safe_table capacity is derived from pool_off in runtime (backward compatible).
    struct.pack_into('<8sIIIIII', buf, 0, b'EDEMZH01', len(gslots), len(cslots), pool_off, total_size, len(global_map), len(ctx_flat))

    pos = g_off
    for tbl in (gslots, cslots, sslots):
        for s in tbl:
            if s is None:
                struct.pack_into('<IIII', buf, pos, 0, 0, 0, 0)
            else:
                struct.pack_into('<IIII', buf, pos, s[0], s[1], s[2], 0)
            pos += 16
    buf[pool_off:pool_off+len(pool)] = pool

    with open(out_path, 'wb') as f:
        f.write(buf)

    verify_lookup(buf, pool_off, g_off, len(gslots), global_map)
    verify_lookup(buf, pool_off, c_off, len(cslots), ctx_flat)
    if sslots:
        verify_lookup(buf, pool_off, s_off, len(sslots), safe_map)
    return len(global_map), len(ctx_flat), total_size

def verify_lookup(buf, pool_off, table_off, cap, expected_map):
    for k, v in expected_map.items():
        kb = k.encode('utf-8')
        h = fnv1a32(kb)
        idx = h & (cap - 1)
        found = None
        for _ in range(cap):
            h2, ko, vo, _ = struct.unpack_from('<IIII', buf, table_off + idx*16)
            if ko == 0:
                break
            if h2 == h:
                kpos = pool_off + ko
                end = buf.index(b'\x00', kpos)
                if bytes(buf[kpos:end]) == kb:
                    vpos = pool_off + vo
                    vend = buf.index(b'\x00', vpos)
                    found = bytes(buf[vpos:vend]).decode('utf-8')
                    break
            idx = (idx + 1) & (cap - 1)
        assert found == v, f'Lookup mismatch for {k!r}: got {found!r} expected {v!r}'

if __name__ == '__main__':
    inp, outp = sys.argv[1], sys.argv[2]
    d = json.load(open(inp, encoding='utf-8'))
    raw_ctx = d.get('ctx', {})
    if raw_ctx and not isinstance(next(iter(raw_ctx.values())), str):
        ctx_flat = {ctx + '\x1f' + src: zh for ctx, sub in raw_ctx.items() for src, zh in sub.items()}
    else:
        ctx_flat = raw_ctx
    ng, nc, sz = pack(d['global'], ctx_flat, outp, d.get('safe_table', {}))
    print(f'Packed OK: global={ng}, ctx={nc}, safe_table={len(d.get("safe_table", {}))}, bytes={sz} -> {outp}')
