#!/usr/bin/env python3
"""Trusted helpers for the vetting workflows (vet.yml, vet-label.yml).

Everything here comes from main. A pull request's files are only read as data: git objects, the API's file list. Nothing
from the pull request is imported or run. Standard library only; run it with `python3 -I`. Taken from F4Multiplayer's
copy, less the parts that build its menu movies.

  flags FILES.jsonl [--owner] [--changed-files N] [--comment FILE]
                                       the API's file list -> {"needs_vetting": ..., "reasons": [...]}
  inspect --repo DIR --base SHA --head SHA --api-files FILES.jsonl --out FILE
  assemble --parts DIR --out FILE      the final report, from the parts the report job wrote; exit 1 if the vet failed

vet.yml refuses to run unless its copy of this file is main's, byte for byte.
"""


import argparse
import base64
import gzip
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import traceback
import unicodedata


# What counts as a binary by its name, whatever git makes of its bytes.
BINARY_EXTENSIONS = {
    # code and libraries
    "swf", "swc", "dll", "exe", "pdb", "lib", "obj", "o", "a", "so", "dylib", "jar", "class", "pyc", "wasm", "node",
    "msi", "msix", "appx", "sys", "scr", "com", "efi", "bin", "dat",
    # archives
    "zip", "7z", "rar", "gz", "tgz", "bz2", "xz", "zst", "tar", "cab", "iso", "img", "vhd", "vhdx", "deb", "rpm", "apk",
    # images, fonts, media, documents
    "png", "jpg", "jpeg", "gif", "bmp", "tga", "dds", "ico", "webp", "psd", "tif", "tiff", "ttf", "otf", "woff", "woff2",
    "fla", "wav", "mp3", "ogg", "flac", "mp4", "webm", "bk2", "pdf",
    # the game's own formats
    "nif", "ba2", "bsa", "esp", "esm", "esl", "pex", "xwm", "fuz", "lip", "hkx",
}

# Paths where a change can run code on a machine that builds or works on the repository, or changes what the
# repository trusts: (pattern, reason, also for the owner's own PRs). Matched without regard to case, as Windows checks
# files out: `claude.md` or `.VSCode/` lands on the same file as `CLAUDE.md` or `.vscode/`.
SENSITIVE = [(re.compile(pattern, re.IGNORECASE), reason, owner) for pattern, reason, owner in [
    (r"(^|/)xmake\.lua$", "xmake.lua (build script)", False),
    (r"(^|/)(?!xmake\.lua$)[^/]+\.lua$", "Lua (xmake script)", False),
    (r"^\.github/", ".github (workflows, CI)", True),
    (r"^tools/", "tools/ (scripts)", False),
    (r"(^|/)\.gitattributes$", ".gitattributes", False),
    (r"(^|/)\.gitmodules$", ".gitmodules (submodules)", True),
    (r"(^|/)(\.githooks|\.husky|\.lefthook|git-hooks|hooks)/|(^|/)(\.pre-commit-config|\.?lefthook)\.ya?ml$",
     "git hooks", True),
    (r"^lib/", "lib/ (submodules)", False),
    # Anything an agent loads when it starts in the repository: instructions, settings, hooks, MCP servers, skills.
    (r"(^|/)(AGENTS|CLAUDE|GEMINI)(\.[\w-]+)?\.md$|(^|/)\.(claude|codex|cursor|gemini|agents|windsurf|continue)(/|$)"
     r"|(^|/)\.mcp\.json$|(^|/)\.(cursorrules|windsurfrules)$", "AI agents' config (can run commands)", True),
    (r"(^|/)\.(vscode|devcontainer|idea|vs)(/|$)", "editor config (can run tasks on open)", True),
    # Build and environment files that IDEs, MSBuild, CMake, direnv or git LFS load and act on by themselves.
    (r"(^|/)(Directory\.Build\.(props|targets)|CMakeLists\.txt|CMake(User)?Presets\.json)$|\.(sln|vcxproj|props|targets)$",
     "MSBuild, CMake or Visual Studio files (run on open or build)", True),
    (r"(^|/)\.(envrc|lfsconfig)$", ".envrc or .lfsconfig (direnv, git LFS)", True),
]]

# Text whose URLs are left out: prose.
PROSE = re.compile(r"\.(md|txt)$", re.IGNORECASE)
URL = re.compile(r"""(?i)\b(?:https?|ftps?|wss?|git|ssh|file|s3|gs|sftp)://[^\s"'<>`\\)\]}|]+|\bgit@[\w.-]+:[\w./~-]+""")
LONG_LINE = 1000  # an added line this long may be data in disguise (base64, a minified blob)
REPORT_LIMIT = 400  # rows per list
LINE_LIMIT = 300  # characters per row; a longer one is cut and says so
# GitHub drops a job summary over 1 MiB without failing the step, so a report that big could vanish from a green run.
# inspect and assemble fail instead, with a short report saying why.
REPORT_BYTES_LIMIT = 900_000
# What vet.yml's inspect job sends in place of a trusted part too long for a job output; assemble fails the vet on it.
TRUSTED_STAND_IN = "## Trusted inspection\n\nToo long to pass on"


# Invisible or blank characters that are not format characters: the combining grapheme joiner, the variation
# selectors, the Hangul fillers, the Khmer inherent vowels, the Mongolian variation selectors and the braille blank.
INVISIBLE = re.compile("[\u034f\u115f\u1160\u17b4\u17b5\u180b-\u180f\u2800\u3164\ufe00-\ufe0f\uffa0"
                       "\U000e0100-\U000e01ef]")


def clean(text):
    """PR-controlled text made safe for a Markdown code block: no control characters (C0 as '?', C1 as <U+XXXX>), no
    line breaks, and invisible characters (format characters such as a right-to-left override, private use,
    separators, spaces other than U+0020, the INVISIBLE ones, and a file name's bytes that aren't UTF-8, which
    surrogateescape keeps as U+DC80 to U+DCFF) shown as <U+XXXX>."""
    out = []
    for ch in str(text):
        if ord(ch) < 32 or ord(ch) == 127:
            out.append("?")
        elif (unicodedata.category(ch) in ("Cc", "Cf", "Co", "Cs", "Cn", "Zl", "Zp")
              or (unicodedata.category(ch) == "Zs" and ch != " ") or INVISIBLE.match(ch)):
            out.append(f"<U+{ord(ch):04X}>")
        else:
            out.append(ch)
    return "".join(out)


def neutral(text):
    """One line for a job's log. The runner obeys a workflow command found anywhere in a log line ("##[add-mask]...",
    "::stop-commands::..."), so after clean() no two colons and no two hashes stay side by side."""
    return re.sub(r"#(?=#)", "# ", re.sub(r":(?=:)", ": ", clean(text)))


def log(text):
    """Write to stderr, neutralized line by line: what goes to a log may hold a PR's file names."""
    for line in str(text).splitlines() or [""]:
        print(neutral(line), file=sys.stderr)


def cut(text, limit=LINE_LIMIT):
    """One cleaned row of at most `limit` characters, marked when cut."""
    shown = clean(text)
    if len(shown) <= limit:
        return shown
    return shown[:limit] + f" ... (cut: {len(str(text))} characters)"


def block(lines, limit=REPORT_LIMIT):
    """Lines as an indented Markdown code block (nothing in it is rendered), or '(none)'."""
    lines = list(lines)
    if not lines:
        return "    (none)\n"
    shown = lines[:limit]
    out = "".join("    " + cut(line) + "\n" for line in shown)
    if len(lines) > limit:
        out += f"    ... and {len(lines) - limit} more\n"
    return out


def write_report(path, text, title):
    """Write a report for a job summary; when it is over REPORT_BYTES_LIMIT, write a short one saying so and fail."""
    size = len(text.encode("utf-8"))
    if size <= REPORT_BYTES_LIMIT:
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return
    with open(path, "w", encoding="utf-8") as f:
        f.write(f"{title}\n\n**Vet FAILED: this report came to {size} bytes, over the {REPORT_BYTES_LIMIT} a job summary "
                "can be trusted to hold (GitHub drops one over 1 MiB without a word).** A PR can make it that big on "
                "purpose; read its changes another way before going on.\n\n")
    sys.exit(f"report too large: {size} bytes")


def extension(path):
    name = path.rsplit("/", 1)[-1]
    return name.rsplit(".", 1)[-1].lower() if "." in name else ""


def sensitive_reasons(path, owner=False):
    """Why `path` is sensitive; for the owner's own PR, only the reasons that count there."""
    return [reason for pattern, reason, for_owner in SENSITIVE if pattern.search(path) and (for_owner or not owner)]


def read_json_stream(path):
    """JSON values one after another (what `gh api --paginate --jq '.[]'` writes)."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    decoder = json.JSONDecoder()
    at, values = 0, []
    while True:
        while at < len(text) and text[at].isspace():
            at += 1
        if at >= len(text):
            return values
        value, at = decoder.raw_decode(text, at)
        values.append(value)


def run(args, **kwargs):
    return subprocess.run(args, check=True, capture_output=True, **kwargs).stdout


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


# ---------------------------------------------------------------------------------------------------------- flags


# In xmake.lua, the lines that fetch something: package requirements, package repositories and definitions, includes.
XMAKE_FETCH = re.compile(r"^[-+].*\b(add_requires|add_requireconfs|add_repositories|package|add_urls|set_urls|add_versions|includes)\s*\(",
                         re.MULTILINE)


def patch_urls(patch):
    """URLs on the lines a patch adds, less those on the lines it removes (a URL moved within the file is not new)."""
    added, removed = set(), set()
    for line in patch.splitlines():
        if line.startswith("+") and not line.startswith("+++"):
            added.update(url.rstrip(".,;:") for url in URL.findall(line))
        elif line.startswith("-") and not line.startswith("---"):
            removed.update(url.rstrip(".,;:") for url in URL.findall(line))
    return sorted(added - removed)


FILES_API_LIMIT = 3000  # the most files the API lists for a pull request


def count(f, key):
    """An entry's count field; anything but a whole number counts as 1, so a missing diff is still flagged."""
    value = f.get(key, 0)
    return value if isinstance(value, int) and not isinstance(value, bool) and value >= 0 else 1


def api_flags(files, owner=False, changed_files=None):
    """Why a PR needs vetting, from the API's file list alone (vet-label.yml reads nothing else).

    An outside PR is labelled whatever this says (vet-label.yml); for it, these are what its report will look at: any
    binary, submodule change or sensitive path. The owner's own PR is flagged only for new or changed binaries, new URLs
    in code, scripts or build files, changes under .github/, submodules, agents' and editors' config and git hooks, and
    xmake.lua lines that fetch packages; plain edits under tools/ and the like don't count."""
    reasons = []
    if changed_files is not None and (len(files) >= FILES_API_LIMIT or len(files) < changed_files):
        reasons.append(f"the API listed {len(files)} of the PR's {changed_files} changed files: the rest can't be read here")
    for f in files:
        if not isinstance(f, dict):
            reasons.append("an entry in the API's file list that isn't an object")
            continue
        path, status = str(f.get("filename") or ""), str(f.get("status") or "")
        previous = str(f.get("previous_filename") or "")
        has_patch = isinstance(f.get("patch"), str)
        patch = f["patch"] if has_patch else ""
        names = sorted({path, previous} - {""})
        if status != "removed":
            for name in names:
                if extension(name) in BINARY_EXTENSIONS:
                    reasons.append(f"binary ({status}): {name}")
            if not has_patch and count(f, "changes") == 0 and status in ("added", "modified", "copied", "changed", "renamed"):
                reasons.append(f"no text diff, likely binary ({status}): {path}")
        if re.search(r"^[-+]Subproject commit", patch, re.MULTILINE):
            reasons.append(f"submodule pointer ({status}): {path}")
        for name in names:
            for reason in sensitive_reasons(name, owner=owner):
                reasons.append(f"{reason} ({status}): {name}")
        if not owner:
            continue
        if re.search(r"(^|/)xmake\.lua$", path, re.IGNORECASE):
            if not has_patch and count(f, "changes") > 0:
                reasons.append(f"xmake.lua with no diff to read ({status}): {path}")
            elif XMAKE_FETCH.search(patch):
                reasons.append(f"xmake.lua package requirements ({status}): {path}")
        if not PROSE.search(path):
            if not has_patch and count(f, "additions") > 0:
                reasons.append(f"no diff to read for URLs ({status}): {path}")
            for url in patch_urls(patch):
                reasons.append(f"new URL: {path}: {url}")
    return reasons


def cmd_flags(args):
    reasons = api_flags(read_json_stream(args.files), owner=args.owner, changed_files=args.changed_files)
    needs = bool(reasons) or not args.owner  # every outside PR is vetted, whatever its files
    json.dump({"needs_vetting": needs, "reasons": reasons}, sys.stdout)
    sys.stdout.write("\n")
    if args.comment:
        if args.owner:
            intro = ("This pull request adds or changes binary files, download URLs, workflows, submodules, agents' or "
                     "editors' config, git hooks or xmake.lua's packages, so it is labelled `needs-vetting`")
        else:
            intro = "Every pull request from outside the project is labelled `needs-vetting`"
        with open(args.comment, "w", encoding="utf-8") as f:
            f.write(
                intro + ": before anything from it is built or run on the maintainer's machines, the owner runs the "
                "vetting workflow on its head (it builds the code on GitHub's throwaway machines) and adds `vetted` "
                "after reading the report. Nothing committed in binary form is shipped; it is built from source "
                "(CONTRIBUTING.md, \"Binaries and new dependencies\").\n\n"
                + ("What the vetting will look at first:\n\n" + block(reasons, 60) if reasons else "")
            )


# -------------------------------------------------------------------------------------------------------- inspect


def git(repo, *args):
    # --literal-pathspecs: a PR's file name such as ':(exclude)*' is a name, not pathspec magic.
    return run(["git", "--literal-pathspecs", "-C", repo, "-c", "core.quotePath=false", *args])


def added_lines(repo, old_blob, new_blob):
    """(line number, text) of the lines `new_blob` adds to `old_blob`. Blob ids, not paths: no file name goes back to
    git, so a name git can't be handed exactly (bytes that aren't UTF-8) can't hide its lines. Git's default context, as
    --numstat counts with: its hunks depend on the context asked for, and -U0's held a few lines fewer than the count in one
    file of F4Multiplayer's PR 379 (2442 against 2445), which failed the vet over lines no one could have hidden."""
    out = git(repo, "diff", "--no-color", "--no-ext-diff", "--no-textconv", old_blob, new_blob)
    lines, line_no, in_hunk = [], 0, False
    for raw in out.split(b"\n"):
        if raw.startswith(b"@@"):
            match = re.match(rb"@@ -\S+ \+(\d+)", raw)
            line_no, in_hunk = (int(match.group(1)) if match else 0), True
        elif in_hunk and raw.startswith(b"+"):
            lines.append((line_no, raw[1:].decode("utf-8", "replace")))
            line_no += 1
        elif in_hunk and raw.startswith(b" "):
            line_no += 1
    return lines


def cmd_inspect(args):
    repo, head = args.repo, args.head
    merge_base = git(repo, "merge-base", args.base, head).decode().strip()
    api = read_json_stream(args.api_files)

    # Names stay bytes as git gives them (-z: no quoting). Shown, each is decoded with surrogateescape, so a byte that
    # isn't UTF-8 shows as <U+DCxx>; nothing hands a name back to git.
    raw = git(repo, "diff", "--raw", "-z", "--no-abbrev", "--no-renames", "--no-ext-diff", "--no-textconv", merge_base, head).split(b"\0")
    entries = []  # (old mode, new mode, old blob, new blob, status, raw path)
    for meta, raw_path in zip(raw[0::2], raw[1::2]):
        if not meta:
            continue
        old_mode, new_mode, old_blob, new_blob, status = meta.decode().lstrip(":").split()
        entries.append((old_mode, new_mode, old_blob, new_blob, status[0], raw_path))
    numstat = {}
    for item in git(repo, "diff", "--numstat", "-z", "--no-renames", "--no-ext-diff", "--no-textconv", merge_base, head).split(b"\0"):
        if item:
            added, deleted, raw_path = item.split(b"\t", 2)
            numstat[raw_path] = (added.decode(), deleted.decode())
    names_only = [n for n in git(repo, "diff", "--name-only", "-z", "--no-renames", merge_base, head).split(b"\0") if n]
    empty_blob = run(["git", "-C", repo, "hash-object", "-w", "--stdin"], input=b"").decode().strip()

    problems, bad_names, unread = [], [], []
    binaries, modes, sensitive, urls, long_lines = [], [], [], [], []
    url_files = set()
    lines_read = 0
    for old_mode, new_mode, old_blob, blob, status, raw_path in entries:
        path = raw_path.decode("utf-8", "surrogateescape")
        try:
            raw_path.decode("utf-8")
        except UnicodeDecodeError as error:
            bad_names.append(f"{status}  not UTF-8 at byte {error.start}  {path}")
        for reason in sensitive_reasons(path):
            sensitive.append(f"{status}  {reason:42}  {path}")
        if new_mode == "160000" or old_mode == "160000":
            modes.append(f"{status}  submodule pointer  {path}")
        if status == "D":
            continue
        if new_mode == "120000":
            target = git(repo, "cat-file", "blob", blob).decode("utf-8", "replace")
            modes.append(f"{status}  symlink -> {target}  {path}")
            continue
        if new_mode == "160000":
            continue
        if new_mode == "100755" and old_mode != "100755":
            modes.append(f"{status}  executable bit  {path}")
        git_added = numstat.get(raw_path, ("?", ""))[0]
        is_binary = git_added == "-"
        data = git(repo, "cat-file", "blob", blob)
        why = "git: binary" if is_binary else f"by name (.{extension(path)})" if extension(path) in BINARY_EXTENSIONS else ""
        if not why:
            # git looks for a NUL byte only in the first 8000 bytes: read the whole file.
            if b"\0" in data:
                why = "NUL past 8000 bytes"
            else:
                try:
                    data.decode("utf-8")
                except UnicodeDecodeError as error:
                    why = f"not UTF-8 at byte {error.start}"
        if why:
            binaries.append(f"{status}  {len(data):>9} B  sha256 {hashlib.sha256(data).hexdigest()}  {why:20}  {path}")
        if is_binary:
            continue
        # A submodule pointer replaced by a file: the old side is a commit of another repository, no blob here, so every
        # line of the file is new (git's numstat counts it so too).
        added = added_lines(repo, empty_blob if set(old_blob) == {"0"} or old_mode == "160000" else old_blob, blob)
        lines_read += len(added)
        if not git_added.isdigit() or int(git_added) > len(added):
            unread.append(f"{status}  git counts {git_added} added lines, {len(added)} read  {path}")
        for line_no, text in added:
            if len(text) >= LONG_LINE:
                long_lines.append(f"{path}:{line_no}  {len(text)} characters")
            if not PROSE.search(path):
                for url in URL.findall(text):
                    urls.append(f"{path}:{line_no}  {url.rstrip('.,;:')}")
                    url_files.add(path)

    git_added_total = sum(int(a) for a, _ in numstat.values() if a.isdigit())
    if len(names_only) > len(entries) or len(numstat) > len(entries):
        problems.append(f"git lists {max(len(names_only), len(numstat))} changed files, and only {len(entries)} were read")
    if unread:
        problems.append(f"fewer added lines were read than git counts in {len(unread)} file(s)")
    if bad_names:
        problems.append(f"{len(bad_names)} file name(s) aren't UTF-8")
    git_paths = {e[5].decode("utf-8", "surrogateescape") for e in entries}
    api_paths = {f.get("filename") for f in api} | {f.get("previous_filename") for f in api if f.get("previous_filename")}
    unseen = sorted(p for p in api_paths - git_paths if p)

    out = [
        "## Trusted inspection\n\n",
        (f"**PROBLEMS (the vet fails):** " + "; ".join(problems) + ".\n\n") if problems else "",
        f"The PR's commits were fetched as git objects and read as data; nothing from them ran here. Diff: merge base "
        f"`{merge_base}` to head `{head}`, {len(entries)} files ({len(api)} in the API's list); {lines_read} added lines "
        f"read of the {git_added_total} git counts in text files.\n\n",
        f"### File names that aren't UTF-8 ({len(bad_names)}; bytes that aren't show as <U+DCxx>)\n\n", block(bad_names), "\n",
        f"### Binary or non-text files added or changed ({len(binaries)}; text that isn't UTF-8 shows here too)\n\n", block(binaries), "\n",
        f"### Symlinks, submodule pointers, executable bits ({len(modes)})\n\n", block(modes), "\n",
        f"### Sensitive paths ({len(sensitive)})\n\n", block(sensitive), "\n",
        f"### URLs in added lines ({len(urls)} in {len(url_files)} files; prose and translations left out)\n\n",
        block(urls), "\n",
        f"### Added lines of {LONG_LINE}+ characters, possibly encoded data ({len(long_lines)})\n\n", block(long_lines), "\n",
    ]
    if unread:
        out += ["### Files whose added lines were not all read\n\n", block(unread), "\n"]
    if unseen:
        out += ["### In the API's file list but not in the git diff\n\n", block(unseen), "\n"]
    write_report(args.out, "".join(out), "## Trusted inspection")
    if problems:
        sys.exit("inspect: " + "; ".join(problems))


# -------------------------------------------------------------------------------------------------------- assemble


UNTRUSTED_PART_LIMIT = 64 << 10  # bytes of an untrusted part's text kept; the rest is cut, and the report says so


def read_part(parts, name, limit=UNTRUSTED_PART_LIMIT):
    """(text, problem) of the part the report job wrote to `parts`/`name` from a job output (gzip, then base64). Text
    past `limit` bytes is cut, with a last line saying so."""
    path = os.path.join(parts, name)
    if not os.path.isfile(path):
        return "", "could not be taken from the job's output (too large to pass on, or missing)"
    raw = open(path, "rb").read().strip()
    if not raw:
        return "", "empty"
    try:
        with gzip.GzipFile(fileobj=io.BytesIO(base64.b64decode(raw, validate=True))) as packed:
            data = packed.read(limit + 1)
    except Exception as error:  # an untrusted job may hand over anything
        return "", f"unreadable ({type(error).__name__})"
    text = data[:limit].decode("utf-8", "replace")
    if len(data) > limit:
        text += f"\n... (cut at {limit} bytes)\n"
    return text, ""


def cmd_assemble(args):
    env = os.environ.get
    problems = []
    jobs = {"inspect": env("INSPECT_RESULT", "?"), "build": env("BUILD_RESULT", "?")}
    if jobs["inspect"] != "success":
        problems.append(f"the inspect job's result is {jobs['inspect']}")
    if jobs["build"] != "success":
        problems.append(f"the build and tests job's result is {jobs['build']}")

    trusted, trouble = read_part(args.parts, "inspect", limit=REPORT_BYTES_LIMIT)
    if trusted.endswith(f"(cut at {REPORT_BYTES_LIMIT} bytes)\n"):
        trouble = "is over the size limit"
    if trusted.startswith(TRUSTED_STAND_IN):
        trouble = "was too long to pass on"
    if trouble:
        problems.append(f"the trusted part {trouble}: read the inspect job's summary")
    caches = "## Caches\n\n"
    if not os.path.isfile(os.path.join(args.parts, "caches-checked")):
        problems.append("the cache check did not run")
        caches += "Not checked: the step that lists them failed.\n\n"
    else:
        # id, key, ref, created, bytes per line, from the API; a key may have been written by a PR's code.
        listed = {}
        for scope in ("main", "runner"):
            path = os.path.join(args.parts, f"caches-{scope}.tsv")
            text = open(path, encoding="utf-8", errors="replace").read() if os.path.isfile(path) else ""
            listed[scope] = [line.replace("\t", "  ") for line in text.splitlines() if line.strip()]
        if listed["main"]:
            problems.append(f"main's scope holds {len(listed['main'])} cache entr{'y' if len(listed['main']) == 1 else 'ies'}")
            caches += (f"**Main's scope holds {len(listed['main'])} cache entries.** Every branch's builds can restore "
                       "them, and no workflow saves one there any more: one may have been written by a PR's code. "
                       "Delete them (`gh cache delete --all --ref refs/heads/main`), then vet again.\n\n"
                       + block(listed["main"]) + "\n")
        else:
            caches += "Main's scope holds no cache entries.\n\n"
        caches += (f"The vet-runner scope, which only vet-runner runs can read and none restores from, holds "
                   f"{len(listed['runner'])}" + (" (`gh cache delete --all --ref refs/heads/vet-runner` clears them):\n\n"
                                                 + block(listed["runner"]) if listed["runner"] else ".\n") + "\n")

    untrusted = []
    for title, name in (("build and tests", "build"),):
        text, trouble = read_part(args.parts, name)
        if trouble:
            problems.append(f"the {title} part {trouble}")
        untrusted.append((title, text, trouble))

    head = env("SHA", "?")
    if problems:
        verdict = f"**Vet FAILED for `{head}`:** " + "; ".join(problems) + ". `vetted` would be taken off again.\n\n"
    else:
        verdict = (f"**Vet PASSED for `{head}`.** Every job succeeded and every part of the report was read; the owner "
                   "may add `vetted` once the report is read.\n\n")
    out = [
        f"# Vetting report: PR {env('PR', '?')} at {head}\n\n",
        verdict,
        f"Run: {env('RUN_URL', '')}\n\n",
        f"Jobs: inspect {jobs['inspect']}, build and tests {jobs['build']}.\n\n",
        "This job summary is the report. The trusted part was made by main's own code, which read the PR only as data, "
        "and reached this job as a job output, which no other job can write. The untrusted part comes from the job that "
        "built the PR's sources and ran its code: a hostile PR could forge it, so it is shown as plain text. "
        "The run's report artifact is only a convenience copy: code in an untrusted job could replace it.\n\n",
        trusted or "## Trusted inspection\n\n(missing: read the inspect job's summary)\n\n",
        caches,
    ]
    for title, text, trouble in untrusted:
        out.append(f"## Untrusted: {title}\n\n")
        out.append(block(text.splitlines()) if text else f"    (none: {trouble or 'this job reported nothing'})\n")
        out.append("\n")
    write_report(args.out, "".join(out), f"# Vetting report: PR {env('PR', '?')} at {head}")
    if problems:
        sys.exit("vet failed: " + "; ".join(problems))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("flags")
    p.add_argument("files")
    p.add_argument("--comment")
    p.add_argument("--owner", action="store_true", help="the repository owner's own PR: the narrower rule")
    p.add_argument("--changed-files", type=int, help="the PR's changed_files, to catch a file list the API cut short")
    p.set_defaults(func=cmd_flags)
    p = sub.add_parser("inspect")
    for name in ("--repo", "--base", "--head", "--api-files", "--out"):
        p.add_argument(name, required=True)
    p.set_defaults(func=cmd_inspect)
    p = sub.add_parser("assemble")
    p.add_argument("--parts", required=True)
    p.add_argument("--out", required=True)
    p.set_defaults(func=cmd_assemble)
    args = parser.parse_args()
    # Nothing raw reaches the log: an error message or a traceback (a failed git command's arguments, say) may hold a
    # PR's file names, and a trusted job's log must not carry a workflow command a PR wrote.
    try:
        args.func(args)
    except SystemExit as error:
        if error.code is None or isinstance(error.code, int):
            raise
        log(error.code)
        sys.exit(1)
    except BaseException:
        log(traceback.format_exc())
        sys.exit(1)


if __name__ == "__main__":
    main()
