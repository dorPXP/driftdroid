#!/usr/bin/env python3
"""Checks that the builder's list of mods (Mods.cs), the runtime's (mod_product.h) and the
translator's profiles (recomp.yml) agree. Exits with 1 and says what differs when they do not."""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def read(*path):
    with open(os.path.join(ROOT, *path), encoding="utf-8") as f:
        return f.read()


cs = {m[0]: m for m in re.findall(
    r'new\("([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)",\s*"([0-9a-f]{64})"\)',
    read("tools", "pc-builder", "DriftDroidBuilder", "Mods.cs"))}
cpp = {m[0]: m for m in re.findall(
    r'\{"([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)",\s*"([0-9a-f]{64})"\}',
    read("runtime", "include", "mod_product.h"))}
yml = read("projects", "mkwii", "recomp.yml")

problems = [] if cs else ["no mods found in Mods.cs"]
if cs.keys() != cpp.keys():
    problems.append(f"Mods.cs has {sorted(cs)}, mod_product.h has {sorted(cpp)}")
for mod_id in cs.keys() & cpp.keys():
    _, name, _, folder, xml, pack, nro, _, sha = cs[mod_id]
    if (mod_id, name, folder, nro, sha) != cpp[mod_id]:
        problems.append(f"{mod_id}: Mods.cs and mod_product.h differ")
    profile = re.search(rf"^  {re.escape(mod_id)}:\n((?:    .*\n|\n)+)", yml, re.M)
    if not profile:
        problems.append(f"{mod_id}: no profile in recomp.yml")
        continue
    for wanted in (f"code_pul: PulsarPacks/completed/{pack}/{folder}/Binaries/Code.pul",
                   f"mod_root: PulsarPacks/completed/{pack}/{folder}", f"xml: ../riivolution/{xml}"):
        if wanted not in profile[1]:
            problems.append(f"{mod_id}: recomp.yml has no '{wanted}'")
print("\n".join(problems) or f"mods agree: {', '.join(sorted(cs))}")
sys.exit(bool(problems))
