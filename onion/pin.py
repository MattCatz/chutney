"""Points Onion's code at the store paths it is built with.

    pin.py OUT DEPS ABSENT FILE...

    @onion@/p   OUT/p     Onion itself: applets, scripts, res
    @deps@/p    DEPS/p    everything else it calls (onion-deps)
    @bin@/name  OUT/bin/name or DEPS/bin/name, whichever has it
    @path@      OUT/bin:DEPS/bin

A path must exist, or only its directory when $, %, { or * follows it.
ABSENT (space-separated) names what the store does not carry: programs by
name, paths by a glob relative to OUT or DEPS.
"""
import fnmatch
import os
import re
import sys

out, deps, absent, files = sys.argv[1], sys.argv[2], set(sys.argv[3].split()), sys.argv[4:]
token = re.compile(rb"@(onion|deps)@(/[A-Za-z0-9._/+-]*)?|@bin@/([A-Za-z0-9._+-]+)|@path@")
roots = {b"onion": out.encode(), b"deps": deps.encode()}
errors = []


def check(path, partial, where):
    p = path.decode().rstrip("/")
    if os.path.exists(p) or partial and os.path.isdir(os.path.dirname(p)):
        return
    rel = p.split("/", 4)[-1]   # /nix/store/<hash>-<name>/<rel>
    if not any(fnmatch.fnmatchcase(rel, a) for a in absent if "/" in a):
        errors.append(f"{where}: {p} does not exist")


def resolve(m, text, where):
    if m.group(0) == b"@path@":
        return f"{out}/bin:{deps}/bin".encode()
    if m.group(3) is not None:
        name = m.group(3).decode()
        for root in (out, deps):
            if os.path.exists(f"{root}/bin/{name}"):
                return f"{root}/bin/{name}".encode()
        if name not in absent:
            errors.append(f"{where}: no program {name}")
        return f"{out}/bin/{name}".encode()
    path = roots[m.group(1)] + (m.group(2) or b"")
    check(path, text[m.end():m.end() + 1] in (b"$", b"%", b"{", b"*"), where)
    return path


for f in files:
    with open(f, "rb") as h:
        text = h.read()
    new = token.sub(lambda m: resolve(m, text, f), text)
    if b"@onion@" in new or b"@deps@" in new or b"@bin@" in new or b"@path@" in new:
        errors.append(f"{f}: placeholder left unresolved")
    if new != text:
        with open(f, "wb") as h:
            h.write(new)

if errors:
    print("\n".join(errors), file=sys.stderr)
    sys.exit(1)
