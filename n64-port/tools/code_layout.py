"""Where the busy code and the busy small variables go in memory (the linker's order), and a check
of it after the link.

The CPU keeps the last 16 KB of code and the last 8 KB of data it used, and every address has one
place in each: two things a multiple of 16 KB (8 KB) apart push each other out every time they
take turns. A third of a frame went on that (Ares, laggy Survival spot, 2026-12-23), and how much
changed by 2-4 ms with every build, because any change moved everything after it.
- layout_code.txt: the functions a frame runs, in the order that takes turns least. Each has its
  own place, so one that shrinks, or grows by no more than its slack, moves nothing else. One that
  outgrows it pushes the rest out of theirs, which cost 2-3 ms: the check warns, and refit moves it
  to the end of the list and fills its old place with code that a frame doesn't run (the ~ lines).
- layout_data.txt: the small variables and tables a frame uses, next to each other (one on its own
  takes a 16-byte line for 4 bytes), at the place in the 8 KB that the stack uses least.
Both came from replaying what the CPU did in seven scenes (Survival with and without aliens, a
campaign level, split screen; 4 and 8 MB) against thousands of orders, not from reading the code:
moving a line in them by hand changes what it shares its place with. RAM: about 6 KB of slack for
the code, and a gap of 0 to 8 KB before the data, which code that grows fills first.

  code_layout.py script <libdragon's n64.ld> <out.ld>   the linker script with this order put in
  code_layout.py check <the link's .map>                how it came out (stops the build if it's wrong)
  code_layout.py refit <the link's .map>                layout_code.txt brought up to date after that warning"""
import fnmatch, os, re, sys

ICACHE, DCACHE = 16384, 8192
HERE = os.path.dirname(os.path.abspath(__file__))
TEXT, START = 0x400, 0x480  # from the start of RAM: .text, and right after .boot, which has to stay first

def read(name):
    """[(must be there, room in bytes, object file, section, mark)]"""
    out = []
    for n, line in enumerate(open(os.path.join(HERE, name)), 1):
        f = line.split("#")[0].split()
        if not f:
            continue
        if len(f) != 4 or f[0] not in "+-~":
            sys.exit("code_layout: %s line %d is not '+|-|~ bytes object section'" % (name, n))
        out.append((f[0] == "+", int(f[1]), f[2], f[3], f[0]))
    return out

def colour():
    m = re.search(r"^# colour ([0-9a-f]+)$", open(os.path.join(HERE, "layout_data.txt")).read(), re.M)
    return int(m.group(1), 16) if m else sys.exit("code_layout: layout_data.txt has no '# colour' line")

def places():
    """The code list with each function's place, from the start of RAM"""
    at, out = START, []
    for need, room, obj, sec, mark in read("layout_code.txt"):
        out.append((need, room, obj, sec, at, mark))
        at += (room + 31) & ~31
    return out, at

def small(sec):
    return sec.startswith(".sdata")

def script(src, out):
    text = open(src).read()
    def put(mark, new):
        nonlocal text
        if text.count(mark) != 1:
            sys.exit("code_layout: libdragon's n64.ld has changed: not one %r to put the order at" % mark.strip())
        text = text.replace(mark, new)
    code, end = places()
    lines = "        /* tools/code_layout.py: the busy code, each function in its own place */\n"
    for _, _, obj, sec, at, _ in code:
        if obj != "spare":
            lines += "        . = MAX(., 0x%x); *%s(%s)\n" % (at - TEXT, obj, sec)
    lines += "        . = MAX(., 0x%x);\n" % (end - TEXT)
    put("        *(.text)\n", lines + "        *(.text)\n")
    data = read("layout_data.txt")
    pick = lambda want: "".join("        *%s(%s)\n" % (o, s) for _, _, o, s, _ in data if small(s) == want)
    # the gap: up to the data's place in the 8 KB
    put("    .sdata : {\n", "    . = . + ((0x%x - .) & %d);\n    .sdata : {\n        __layout_data = .;\n" % (colour(), DCACHE - 1))
    put("        *(.sdata)\n", pick(True) + "        *(.sdata)\n")
    put("        *(.sbss)\n", "        . = ALIGN(16);\n        __layout_bss = .;\n" + pick(False) + "        __layout_bss_end = .;\n        *(.sbss)\n")
    open(out, "w").write(text)

def sections(path):
    """[(address, size, section, object)] the link kept"""
    out, held, on = [], None, False
    for line in open(path, errors="replace"):
        if not on:
            on = line.startswith("Linker script and memory map")
            continue
        m = re.match(r"^ (\S+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
        if not m and held:
            n = re.match(r"^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
            if n:
                out.append((int(n[1], 16) & 0xffffffff, int(n[2], 16), held, n[3].strip()))
        elif m and m[1] != "*fill*":
            out.append((int(m[2], 16) & 0xffffffff, int(m[3], 16), m[1], m[4].strip()))
        m = re.match(r"^ ([.A-Z]\S*)$", line)
        held = m[1] if m else None
    return [s for s in out if s[1] and s[0] >= 0x80000000]

def finder(secs):
    by = {}
    for s in secs:
        by.setdefault(s[2], []).append(s)
    def find(obj, sec):
        names = [sec] if not re.search(r"[*?\[]", sec) else [n for n in by if fnmatch.fnmatchcase(n, sec)]
        # (the map has an archive's member in brackets, the script after a colon)
        return [s for n in names for s in by.get(n, []) if fnmatch.fnmatchcase(s[3].replace("(", ":").replace(")", ""), "*" + obj)]
    return find

def refit(path):
    name = os.path.join(HERE, "layout_code.txt")
    head = [l for l in open(name) if l.startswith("#")]
    secs = sections(path); find = finder(secs)
    lines, end, listed = [], [], set()
    for need, room, obj, sec, mark in read("layout_code.txt"):
        hit = find(obj, sec) if obj != "spare" else []
        size = max(a + n for a, n, _, _ in hit) - min(a for a, _, _, _ in hit) if hit else 0
        if mark == "~" and not 0 < size <= room or obj == "spare":
            lines.append(["-", room, "spare", "spare"])
            continue
        listed.update(hit)
        if size > room:
            lines.append(["-", room, "spare", "spare"])
            end.append([mark, (size + 64 + 31) & ~31, obj, sec])
            print("moved to the end: %s, %d bytes (had %d)" % (sec, size, room))
        else:
            lines.append([mark, room, obj, sec])
    # what isn't in the list, biggest first (no clones: their numbers change)
    cold = sorted((s for s in secs if s not in listed and s[2].startswith(".text.") and "." not in s[2][6:] and s[1] >= 96
                   and re.search(r"/[^/()]+\.(cpp|c)\.o$", s[3])), key=lambda s: -s[1])
    out, left = [], 0
    for l in lines:
        if l[2] == "spare" and out and out[-1][2] == "spare":
            out[-1][1] += l[1]
        else:
            out.append(l)
    with open(name, "w", newline="\n") as f:
        f.writelines(head)
        for l in out:
            if l[2] == "spare":
                for s in list(cold):
                    room = (s[1] + 31) & ~31
                    if room <= l[1]:
                        f.write("~ %d /%s %s\n" % (room, s[3].split("/")[-1], s[2]))
                        cold.remove(s); l[1] -= room
                left += l[1]
                if not l[1]:
                    continue
            f.write("%s %d %s %s\n" % tuple(l))
        for l in end:
            f.write("%s %d %s %s\n" % tuple(l))
    print("refit: %d bytes left empty. Build again." % left)

def check(path):
    text = open(path, errors="replace").read()
    secs = sections(path)
    find = finder(secs)
    code, end = places()
    lost, moved, grown, bad, size = [], 0, [], [], 0
    code = [c for c in code if c[2] != "spare"]
    for need, room, obj, sec, at, mark in code:
        hit = find(obj, sec)
        if not hit:
            if mark == "~":
                continue
            lost.append((need, sec, obj))
            continue
        lo = min(a for a, _, _, _ in hit); hi = max(a + n for a, n, _, _ in hit); size += hi - lo
        if lo != 0x80000000 + at:
            moved += 1
        if hi - lo > room:
            grown.append("%s +%d" % (sec, hi - lo - room))
        if not 0x80000000 + at <= lo < 0x80000000 + at + ICACHE:
            bad.append(sec)
    if bad:
        sys.exit("code_layout: not where the list puts them: " + ", ".join(bad[:8]))
    print("busy code: %d functions, %d bytes with what fills their gaps, %d more kept free" % (len(code) - len(lost), size, end - START - size))
    if grown:
        print("code_layout: WARNING: these outgrew their place (%d functions are not in theirs now): %s" % (moved, ", ".join(grown)))
        # (build_wsl.sh runs a copy of this file, so it has to be said which one)
        print("  This costs speed. In the project's own folder, not the build's: python3 n64-port/tools/code_layout.py refit %s   and build again" % os.path.abspath(path))
    data, spots = read("layout_data.txt"), []
    for need, room, obj, sec, _ in data:
        hit = find(obj, sec)
        if not hit:
            lost.append((need, sec, obj))
        spots += hit
    sym = lambda n: int(re.search(r"^\s+0x([0-9a-f]+)\s+%s = " % re.escape(n), text, re.M)[1], 16) & 0xffffffff
    at, bss, bss_end = sym("__layout_data"), sym("__layout_bss"), sym("__layout_bss_end")
    if (at - colour()) & (DCACHE - 1):
        sys.exit("code_layout: the busy data is at %08x, not at %x in its 8 KB" % (at, colour()))
    for a, n, s, o in spots:
        if not (small(s) and a < bss or bss <= a < bss_end):
            sys.exit("code_layout: %s is not with the busy data" % s)
    room = sum((r + 3) & ~3 for _, r, _, s, _ in data if not small(s))
    before = max(a + n for a, n, s, _ in secs if a < at)
    print("busy data: %d variables and tables, %d bytes at %08x, after a gap of %d; the heap starts at %x in its 8 KB"
          % (len(spots), bss_end - at, at, at - before, max(a + n for a, n, s, _ in secs) & (DCACHE - 1)))
    if bss_end - bss > room + 512:
        print("code_layout: WARNING: the busy data grew from %d to %d bytes" % (room, bss_end - bss))
    if lost:
        must = ["%s (%s)" % (s, o) for need, s, o in lost if need]
        if must:
            sys.exit("code_layout: gone or renamed, and too busy to leave out: %s\n  Put the new name in tools/layout_code.txt or layout_data.txt." % ", ".join(must))
        print("code_layout: not in this build: " + ", ".join(s for _, s, _ in lost))

if len(sys.argv) == 4 and sys.argv[1] == "script": script(*sys.argv[2:])
elif len(sys.argv) == 3 and sys.argv[1] == "check": check(sys.argv[2])
elif len(sys.argv) == 3 and sys.argv[1] == "refit": refit(sys.argv[2])
else: sys.exit(__doc__)
