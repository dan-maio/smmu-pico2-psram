#!/usr/bin/env python3
"""doccheck.py REPO [DOC...]: names in backticks in the docs (file paths,
C/C++ identifiers, shell commands' scripts) that no longer exist in the
repository's code. Prints doc:line: token. Not a proof, a list to read."""
import os, re, subprocess, sys

root = os.path.abspath(sys.argv[1])
files = subprocess.run(["git", "-C", root, "ls-files"], capture_output=True, text=True).stdout.split()
docs = sys.argv[2:] or [f for f in files if f.endswith(".md")]
code_ext = (".c", ".cpp", ".h", ".hpp", ".S", ".s", ".ld", ".cmake", ".txt", ".py", ".sh", ".json", ".jsonc", ".tcl", ".typ")
code = [f for f in files if f.endswith(code_ext) or os.path.basename(f) in ("Makefile", "CMakeLists.txt")]
blob = ""
for f in code:
    try:
        blob += open(os.path.join(root, f), errors="replace").read() + "\n"
    except OSError:
        pass
# the dependencies the code uses (µOS++, SCL): names from there are real too
for dep in ("build/xpacks",):
    d = os.path.join(root, dep)
    if os.path.isdir(d):
        out = subprocess.run(["grep", "-rhoE", "[A-Za-z_][A-Za-z0-9_]{3,}", "--include=*.h", "--include=*.hpp",
                              "--include=*.cpp", "--include=*.c", "--include=*.S", d],
                             capture_output=True, text=True).stdout
        blob += out
words = set(re.findall(r"[A-Za-z_][A-Za-z0-9_]*", blob))
ondisk = list(files)
for dep in ("build/xpacks", "xpacks"):
    for dp, dn, fn in os.walk(os.path.join(root, dep)):
        if "/.git" in dp or "/node_modules" in dp:
            continue
        rel = os.path.relpath(dp, root)
        ondisk += [os.path.join(rel, f) for f in fn + dn]
paths = set(ondisk) | {os.path.basename(f) for f in ondisk}
dirs = set()
for f in ondisk:
    parts = f.split("/")
    for i in range(len(parts)):                  # every run of its parts
        for j in range(i + 1, len(parts) + 1):
            dirs.add("/".join(parts[i:j]))
tops = {f.split("/")[0] for f in ondisk} | {c for f in ondisk for c in f.split("/")}
ident = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*(::[A-Za-z_~][A-Za-z0-9_]*)*(\s*\(.*\))?$")
for doc in docs:
    try:
        text = open(os.path.join(root, doc), errors="replace").read()
    except OSError:
        continue
    infence = False
    for n, line in enumerate(text.splitlines(), 1):
        if line.lstrip().startswith("```"):
            infence = not infence
            continue
        if infence:
            continue
        for tok in re.findall(r"`([^`\n]+)`", line):
            t = tok.strip()
            bad = None
            if "/" in t and " " not in t and not t.startswith(("http", "/dev", "-", "0x")) and re.search(r"[A-Za-z]", t):
                p = t.rstrip("/").split(":")[0]
                p = re.sub(r"^\./", "", p)
                if "*" in p or "<" in p or "{" in p or "$" in p or p.startswith(("~", "/home", "/tmp", "build/")):
                    continue
                p = re.sub(r"\.\.\.[^/]*$", "", p)  # an abbreviated name: its start
                if p in blob or ("." not in p and p.split("/")[0] not in tops):
                    continue  # made by the build (named in the code), or "a/b" meaning "a or b"
                cand = [p, os.path.normpath(os.path.join(os.path.dirname(doc), p))]
                if not any(c in paths or c in dirs for c in cand) and not any(d.startswith(p) for d in dirs if p.endswith("-")):
                    bad = "path"
            elif re.search(r"\.(c|cpp|h|hpp|S|ld|py|sh|md|json|cmake|tcl)$", t) and " " not in t:
                if os.path.basename(t) not in paths:
                    bad = "file"
            elif ident.match(t) and ("_" in t or "::" in t) and len(t) > 4:
                name = re.split(r"\s*\(", t)[0].split("::")[-1].lstrip("~")
                if name not in words and not name.isupper():
                    bad = "name"
            if bad:
                print(f"{doc}:{n}: [{bad}] {t}")
