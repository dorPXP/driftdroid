#!/usr/bin/env python3
"""Puts a recorded Switch profile (.gcda files) where a MKW_PGO=use build looks for it.

GCC reads the profile of X.o from X.gcda next to it. The recording build wrote one .gcda per object,
but translated shards are named after their content, so a regenerated shard (a new Retro Rewind
release, a translator fix) no longer finds its file even though nearly every function in it is
unchanged. GCC itself matches the functions INSIDE a file by a hash of their linker name and checks
each one's control flow, so this tool looks functions up by name in the whole recording and writes a
.gcda for every shard of the current build. A function whose control flow did change is refused by
GCC (-Wcoverage-mismatch) and compiled without counts.

usage: place_pgo_profile.py --build-dir switch-build-ninja --profile DIR_OR_TGZ [--dry-run]

Run after the cmake configure (it reads build.ninja) and before the build.
Objects are never touched: after placing a new profile, delete the shard objects or use a fresh
build folder, because ninja does not know the .gcda files are inputs.
"""
import argparse
import collections
import os
import re
import struct
import tarfile

TAG_FUNCTION = 0x01000000
TAG_OBJECT_SUMMARY = 0xA1000000
FUNCTION_DEFINITION = re.compile(r'^extern "C" (?:[A-Z_]+ )*void (\w+)\(CpuContext\s*\*[^;]*$', re.M)
GAME_SOURCE = re.compile(r"/(generated/build_shards|build/mods)/")


def name_ident(name):
    """GCC's coverage_compute_profile_id for a public function: CRC-32 (MSB first) of the name."""
    crc = 0
    for byte in name.encode() + b"\0":
        crc ^= byte << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc & 0x7FFFFFFF


class Gcda:
    """One .gcda: header words, (runs, sum_max), functions {ident: (lineno, cfg, [(tag, len, words)])}."""

    def __init__(self, data):
        words = struct.unpack(f"<{len(data) // 4}I", data[: len(data) // 4 * 4])
        if len(words) < 6 or words[0] != 0x67636461:
            raise ValueError("not a gcda file")
        self.header = words[:4]
        self.summary = (0, 0)
        self.functions = {}
        i, current = 4, None
        while i + 1 < len(words) and words[i] != 0:
            tag, raw = words[i], words[i + 1]
            # A negative length means "all counters zero" and carries no payload.
            length = raw - (1 << 32) if raw & 0x80000000 else raw
            count = max(length, 0) // 4
            payload = words[i + 2: i + 2 + count]
            if len(payload) != count:
                raise ValueError("truncated gcda file")
            i += 2 + count
            if tag == TAG_OBJECT_SUMMARY:
                self.summary = (payload[0], payload[1])
            elif tag == TAG_FUNCTION:
                current = None
                if count == 3:
                    current = []
                    self.functions[payload[0]] = (payload[1], payload[2], current)
            elif current is not None:
                current.append((tag, raw, payload))


def total(counters):
    return sum(p[k] | (p[k + 1] << 32) for _, _, p in counters for k in range(0, len(p), 2))


def write_gcda(path, header, summary, functions):
    out = list(header) + [TAG_OBJECT_SUMMARY, 8, *summary]
    for ident, (lineno, cfg, counters) in functions.items():
        out += [TAG_FUNCTION, 12, ident, lineno, cfg]
        for tag, raw, payload in counters:
            out += [tag, raw, *payload]
    out.append(0)
    with open(path, "wb") as f:
        f.write(struct.pack(f"<{len(out)}I", *out))


def load_profile(path):
    """{path below the recording's build folder: bytes}"""
    files = {}

    def add(name, data):
        # .../switch-build-pgo/CMakeFiles/... : the recording's build folder.
        m = re.search(r"/switch-build[^/]*/(.*)$", "/" + name)
        files[m.group(1) if m else name] = data

    if os.path.isdir(path):
        for root, _, names in os.walk(path):
            for n in names:
                if n.endswith(".gcda"):
                    full = os.path.join(root, n)
                    with open(full, "rb") as f:
                        add(full, f.read())
    else:
        with tarfile.open(path) as tar:
            for member in tar:
                if member.isfile() and member.name.endswith(".gcda"):
                    add(member.name, tar.extractfile(member).read())
    return files


def build_objects(build_dir):
    """(object path, source path) of every C/C++ compile in build.ninja, both absolute."""
    pattern = re.compile(r"^build (\S+\.(?:o|obj)): (?:CXX|C)_COMPILER\S* (\S+)")
    with open(os.path.join(build_dir, "build.ninja"), encoding="utf-8") as f:
        for line in f:
            m = pattern.match(line)
            if m:
                yield os.path.join(build_dir, m.group(1)), os.path.join(build_dir, m.group(2))


def object_key(rel):
    """target.dir + file, without the absolute source folder CMake repeats inside the path."""
    parts = rel.split("/")
    dirs = [k for k, p in enumerate(parts) if p.endswith(".dir")]
    if not dirs:
        return rel
    inside = parts[dirs[-1] + 1:]
    if "projects" in inside:  # /home/<user>/.../<repo>/...
        for marker in ("generated", "build", "runtime", "aurora-main"):
            if marker in inside:
                inside = inside[inside.index(marker):]
                break
    return parts[dirs[-1]] + "/" + "/".join(inside)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--build-dir", required=True)
    p.add_argument("--profile", required=True, help="folder or .tgz of the pulled recording")
    p.add_argument("--dry-run", action="store_true")
    args = p.parse_args()
    build_dir = os.path.realpath(args.build_dir)

    recorded, broken = {}, []
    for rel, data in load_profile(args.profile).items():
        try:
            Gcda(data)
        except ValueError as e:
            broken.append(f"{rel}: {e}")
            continue
        recorded[object_key(rel[: -len(".gcda")])] = data
    if not recorded:
        raise SystemExit("no usable .gcda files in the profile")

    # Every function of every recorded shard, by ident. Inline helpers exist once per shard that
    # used them: the copy that ran most stands for them.
    by_ident, summary, header = {}, (1, 0), None
    seen_in = collections.Counter()
    for key, data in recorded.items():
        if "shard_" not in key:
            continue
        g = Gcda(data)
        header = header or g.header
        summary = (max(summary[0], g.summary[0]), max(summary[1], g.summary[1]))
        for ident, record in g.functions.items():
            seen_in[ident] += 1
            if ident not in by_ident or total(record[2]) > total(by_ident[ident][2]):
                by_ident[ident] = record

    # Inline helpers of the shared headers, as opposed to one shard's own functions.
    helpers = {i for i, n in seen_in.items() if n >= 3}

    stats = collections.Counter()
    for obj, src in build_objects(build_dir):
        rel = os.path.relpath(obj, build_dir)
        target = os.path.splitext(obj)[0] + ".gcda"
        data = recorded.get(object_key(os.path.splitext(rel)[0]))
        if data is not None:
            stats["same file"] += 1
        elif GAME_SOURCE.search(src) and "shard_" in os.path.basename(src):
            with open(src, encoding="utf-8", errors="replace") as f:
                names = FUNCTION_DEFINITION.findall(f.read())
            wanted = {name_ident(n) for n in names}
            stats["rebuilt shard"] += 1
            stats["functions in rebuilt shards"] += len(wanted)
            stats["of them recorded"] += len(wanted & by_ident.keys())
            functions = {i: r for i, r in by_ident.items() if i in wanted or i in helpers}
            if not args.dry_run:
                os.makedirs(os.path.dirname(target), exist_ok=True)
                write_gcda(target, header, summary, functions)
            continue
        else:
            stats["no profile"] += 1
            if not args.dry_run and os.path.exists(target):
                os.remove(target)
            continue
        if not args.dry_run:
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, "wb") as f:
                f.write(data)
    for name, count in stats.items():
        print(f"{name}: {count}")
    for line in broken:
        print("skipped unusable recording file:", line)


if __name__ == "__main__":
    main()
