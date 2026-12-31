#!/usr/bin/env python3
"""Export tracked files of ~/nuvi-nuttx into the public repo ~/nuvi-nuttx-public.

Default (incremental): ~/nuvi-nuttx-public holds the published history. For each repo (nuttx, apps, then the
superproject) the current private tree, minus HOLD_PATHS, becomes ONE new normal commit on top of the published
tip (nothing is rewritten; push without --force). Private history never enters the public history. The commit
message lists the private commit subjects since the last export (state in private/export_state.json).

--initial: rebuild ~/nuvi-nuttx-public from scratch as a short history (one superproject commit; nuttx: upstream
base + KEEP_COMMITS + one port commit; apps: upstream base + one commit). Only for the first publication: pushing
it over an existing public history needs a force push.

Both modes pin the sjd1976 identity/credentials and run scripts/scrub_check.py --strict on the result.

Usage:
  python3 scripts/export_public.py [--out DIR] [--message TEXT] [--initial]
"""
import argparse
import os
import shutil
import subprocess
import sys

DEV = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_OUT = os.path.join(os.path.dirname(DEV), "nuvi-nuttx-public")
GH_USER = "sjd1976"
GH_EMAIL = "360515098+sjd1976@users.noreply.github.com"      # numeric noreply: links commits to the account
# Paths kept out of the PUBLIC history (every commit) until released; README lines that reference them are dropped.
HOLD_PATHS = ["BLOG_POST.md", "CLAUDE.md", "AGENTS.md", "docs/agents", "scripts/review_export.py"]   # agent notes stay private; blog not released yet
HOLD_FILE = os.path.join(DEV, "private", "hold_paths.txt")               # more held paths, one per line; required
CRED_FILE = os.environ.get("NUVI_PUBLIC_CREDENTIALS", os.path.expanduser("~/.config/git/nuvi52-public.credentials"))
# If ~/.ssh/config defines this host alias (key of the public account), pushes go over SSH; fetch stays HTTPS.
SSH_HOST = os.environ.get("NUVI_PUBLIC_SSH_HOST", f"github-{GH_USER}")


def run(cmd, cwd=None):
    print("+", " ".join(cmd), f"(in {cwd or os.getcwd()})", flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


HOLD_README_FILTER = r"""
import re, sys
hold = sys.argv[1:]
try:
    lines = open("README.md", encoding="utf-8").read().split("\n")
except FileNotFoundError:
    sys.exit(0)
out, skip = [], False
for ln in lines:
    if ln.startswith("### Screenshots") and any(h.startswith("docs/images") for h in hold):
        skip = True
        continue
    if skip:
        if ln.startswith("---") or ln.startswith("## "):
            skip = False
            while out and out[-1] == "":
                out.pop()
            out.append("")
        else:
            continue
    if any(h in ln for h in hold):
        if out and out[-1] == "" and ln.startswith("!["):
            out.pop()
        continue
    out.append(ln)
open("README.md", "w", encoding="utf-8").write("\n".join(out))
"""


def hold_back(repo):
    """Remove HOLD_PATHS from every commit of the export and drop README lines that reference them."""
    if not HOLD_PATHS:
        return
    flt = os.path.join(repo, ".git", "hold_readme.py")
    with open(flt, "w") as f:
        f.write(HOLD_README_FILTER)
    tree = "rm -rf " + " ".join(HOLD_PATHS) + f"; {sys.executable} {flt} " + " ".join(HOLD_PATHS)
    env = dict(os.environ, FILTER_BRANCH_SQUELCH_WARNING="1")
    print("+ hold back:", HOLD_PATHS, flush=True)
    subprocess.run(["git", "filter-branch", "-f", "--prune-empty", "--tree-filter", tree, "main"], cwd=repo,
                   env=env, check=True)
    # nothing but the filtered main may keep the held objects reachable (clone left refs/remotes/origin/*)
    refs = subprocess.check_output(["git", "for-each-ref", "--format=%(refname)"], cwd=repo, text=True).split()
    for r in refs:
        if r != "refs/heads/main":
            subprocess.run(["git", "update-ref", "-d", r], cwd=repo, check=True)
    subprocess.run(["git", "reflog", "expire", "--expire=now", "--all"], cwd=repo, check=True)
    subprocess.run(["git", "gc", "-q", "--prune=now"], cwd=repo, check=True)
    os.remove(flt)


# Public history is SHORT: the private per-change history (older file versions, notes in old commits) never
# leaves the dev machine.  nuvi-nuttx = one commit; nuttx = upstream base + KEEP_COMMITS (self-contained
# upstreamable fixes, kept separate) + one squashed port commit; apps = upstream base + one commit.
SQUASH_MSG = {
    "nuvi-nuttx": "nuvi-nuttx: NuttX + LVGL on the Garmin nuvi 52 (MT3351) and nuvi 1390 (STA206x)\n\n"
                  "Bare-metal boot monitors, host tools and documentation for running Apache NuttX with an\n"
                  "LVGL launcher on two Garmin nuvi navigators. The NuttX and apps changes live in the\n"
                  "nuttx/ and apps/ submodules (branch nuvi).\n",
    "nuttx": "arch/arm: add Garmin nuvi 52 (MT3351) and nuvi 1390 (STA206x) ports\n\n"
             "Chip support (arch/arm/src/mt3351, arch/arm/src/sta206x) and boards\n"
             "(boards/arm/mt3351/nuvi52, boards/arm/sta206x/nuvi1390).\n",
    "apps": "examples/nuvi*: add shared launcher, GPS receiver/solver, and Bluetooth apps\n",
}
# commit subjects on the submodule's nuvi branch to keep as their own commits (must touch only their own files)
KEEP_SUBJECTS = {"nuttx": ["fs/fat, usbdev/usbmsc: cache coherence, syncfs, WRMULTIPLE and eject fixes"]}


def git(repo, *args, env=None):
    return subprocess.check_output(["git", *args], cwd=repo, text=True, env=env).strip()


def commit_env(repo):
    """Author/committer = public identity, date = the tip commit's date in UTC."""
    epoch = git(repo, "log", "-1", "--format=%at")
    return dict(os.environ, GIT_AUTHOR_NAME=GH_USER, GIT_AUTHOR_EMAIL=GH_EMAIL, GIT_COMMITTER_NAME=GH_USER,
                GIT_COMMITTER_EMAIL=GH_EMAIL, GIT_AUTHOR_DATE=f"@{epoch} +0000", GIT_COMMITTER_DATE=f"@{epoch} +0000",
                TZ="UTC")


def drop_other_refs(repo, keep):
    for r in git(repo, "for-each-ref", "--format=%(refname)").split():
        if r not in keep:
            subprocess.run(["git", "update-ref", "-d", r], cwd=repo, check=True)
    subprocess.run(["git", "reflog", "expire", "--expire=now", "--all"], cwd=repo, check=True)
    subprocess.run(["git", "gc", "-q", "--prune=now"], cwd=repo, check=True)


def squash_submodule(dst, name):
    """nuvi = master + kept commits (re-parented, content unchanged) + one commit with the nuvi tree."""
    env = commit_env(dst)
    parent = git(dst, "rev-parse", "master")
    for subj in KEEP_SUBJECTS.get(name, []):
        found = git(dst, "log", "--format=%H", "--fixed-strings", "--grep", subj, "master..nuvi").split()
        if len(found) != 1:
            sys.exit(f"export_public: {name}: expected one commit '{subj}', found {len(found)}")
        c = found[0]
        files = git(dst, "show", "--name-only", "--format=", c).split()
        later = git(dst, "log", "--format=", "--name-only", f"{c}..nuvi", "--", *files)
        if later:
            sys.exit(f"export_public: {name}: kept commit '{subj}' files are changed later: {later.split()}")
        # its own change applied onto the new parent (parent = upstream base or the previous kept commit)
        idx = os.path.join(dst, ".git", "squash_index")
        ienv = dict(env, GIT_INDEX_FILE=idx)
        subprocess.run(["git", "read-tree", parent], cwd=dst, env=ienv, check=True)
        for fn in files:
            entry = git(dst, "ls-tree", c, "--", fn)
            if entry:
                mode, _, rest = entry.partition(" ")
                sha = rest.split()[1]
                subprocess.run(["git", "update-index", "--add", "--cacheinfo", f"{mode},{sha},{fn}"], cwd=dst,
                               env=ienv, check=True)
            else:
                subprocess.run(["git", "update-index", "--force-remove", fn], cwd=dst, env=ienv, check=True)
        tree = git(dst, "write-tree", env=ienv)
        os.remove(idx)
        parent = git(dst, "commit-tree", tree, "-p", parent, "-m", git(dst, "log", "-1", "--format=%B", c), env=env)
    new = git(dst, "commit-tree", "nuvi^{tree}", "-p", parent, "-m", SQUASH_MSG[name], env=env)
    if git(dst, "rev-parse", f"{new}^{{tree}}") != git(dst, "rev-parse", "nuvi^{tree}"):
        sys.exit(f"export_public: {name}: squashed tree differs")
    run(["git", "reset", "-q", "--hard", new], cwd=dst)
    drop_other_refs(dst, {"refs/heads/nuvi", "refs/heads/master"})
    return new


def squash_superproject(out, gitlinks):
    """main = one root commit with main's tree, gitlinks pointing at the squashed submodule commits."""
    env = commit_env(out)
    idx = os.path.join(out, ".git", "squash_index")
    ienv = dict(env, GIT_INDEX_FILE=idx)
    subprocess.run(["git", "read-tree", "main"], cwd=out, env=ienv, check=True)
    for path, sha in gitlinks.items():
        subprocess.run(["git", "update-index", "--cacheinfo", f"160000,{sha},{path}"], cwd=out, env=ienv, check=True)
    tree = git(out, "write-tree", env=ienv)
    os.remove(idx)
    new = git(out, "commit-tree", tree, "-m", SQUASH_MSG["nuvi-nuttx"], env=env)
    run(["git", "update-ref", "refs/heads/main", new], cwd=out)
    run(["git", "reset", "-q", "--hard", "main"], cwd=out)


def pin_identity(repo):
    """Pushes and commits from the export always use the public account: repo-local credential store for
    GH_USER (replacing any inherited helper, e.g. another account's gh login) and its noreply identity."""
    run(["git", "config", "credential.helper", ""], cwd=repo)
    run(["git", "config", "--add", "credential.helper", f"store --file {CRED_FILE}"], cwd=repo)
    run(["git", "config", "credential.username", GH_USER], cwd=repo)
    run(["git", "config", "user.name", GH_USER], cwd=repo)
    run(["git", "config", "user.email", GH_EMAIL], cwd=repo)
    url = git(repo, "remote", "get-url", "origin")
    prefix = f"https://github.com/{GH_USER}/"
    if url.startswith(prefix) and ssh_alias_configured():
        run(["git", "config", "remote.origin.pushurl", f"git@{SSH_HOST}:{GH_USER}/{url[len(prefix):]}"], cwd=repo)


def ssh_alias_configured():
    try:
        with open(os.path.expanduser("~/.ssh/config")) as f:
            return any(line.split()[:2] == ["Host", SSH_HOST] for line in f)
    except OSError:
        return False


def filter_readme(text, hold):
    """README.md with lines that reference held paths removed (and the screenshot gallery if images are held)."""
    out, skip = [], False
    for ln in text.split("\n"):
        if ln.startswith("### Screenshots") and any(h.startswith("docs/images") for h in hold):
            skip = True
            continue
        if skip:
            if ln.startswith("---") or ln.startswith("## "):
                skip = False
                while out and out[-1] == "":
                    out.pop()
                out.append("")
            else:
                continue
        if any(h in ln for h in hold):
            if out and out[-1] == "" and ln.startswith("!["):
                out.pop()
            continue
        out.append(ln)
    return "\n".join(out)


STATE = os.path.join(DEV, "private", "export_state.json")
REPOS = (("nuttx", "nuttx", "nuvi"), ("apps", "nuttx-apps", "nuvi"))   # (dir, GitHub repo, branch)


def load_state():
    import json
    try:
        return json.load(open(STATE))
    except FileNotFoundError:
        return {}


def save_state(state):
    import json
    os.makedirs(os.path.dirname(STATE), exist_ok=True)
    json.dump(state, open(STATE, "w"), indent=1)


def subjects(src, since, ref):
    rng = f"{since}..{ref}" if since else f"-1 {ref}"
    return [l for l in git(src, "log", "--no-merges", "--format=%s", *rng.split()).split("\n") if l.strip()]


def incremental_commit(out_repo, src_repo, src_ref, branch, hold, gitlinks, msg):
    """One normal commit on out_repo's branch whose tree = src_ref's tree minus HOLD (README filtered),
    gitlinks replaced. Returns the new tip (unchanged tip if the tree is identical)."""
    env = commit_env(out_repo)
    tip = git(out_repo, "rev-parse", branch)
    tmp = "refs/export/src"
    subprocess.run(["git", "fetch", "-q", "--no-tags", "--recurse-submodules=no", f"file://{src_repo}", f"+{src_ref}:{tmp}"], cwd=out_repo,
                   check=True)
    idx = os.path.join(out_repo, ".git", "export_index")
    ienv = dict(env, GIT_INDEX_FILE=idx)
    subprocess.run(["git", "read-tree", tmp], cwd=out_repo, env=ienv, check=True)
    for h in hold:
        subprocess.run(["git", "rm", "-q", "-r", "--cached", "--ignore-unmatch", "--", h], cwd=out_repo, env=ienv,
                       check=True)
    entry = git(out_repo, "ls-files", "-s", "--", "README.md", env=ienv)
    if entry and hold:
        mode, sha = entry.split()[0], entry.split()[1]
        text = git(out_repo, "cat-file", "blob", sha)
        new = subprocess.run(["git", "hash-object", "-w", "--stdin"], cwd=out_repo, input=filter_readme(text, hold)
                             + "\n", text=True, capture_output=True, check=True).stdout.strip()
        subprocess.run(["git", "update-index", "--cacheinfo", f"{mode},{new},README.md"], cwd=out_repo, env=ienv,
                       check=True)
    for path, sha in gitlinks.items():
        subprocess.run(["git", "update-index", "--cacheinfo", f"160000,{sha},{path}"], cwd=out_repo, env=ienv,
                       check=True)
    tree = git(out_repo, "write-tree", env=ienv)
    os.remove(idx)
    subprocess.run(["git", "update-ref", "-d", tmp], cwd=out_repo, check=True)
    if tree == git(out_repo, "rev-parse", f"{tip}^{{tree}}"):
        print(f"= {os.path.basename(out_repo)}: no changes", flush=True)
        return tip
    now = dict(env, GIT_AUTHOR_DATE=None, GIT_COMMITTER_DATE=None)
    now = {k: v for k, v in now.items() if v is not None}
    new = git(out_repo, "commit-tree", tree, "-p", tip, "-m", msg, env=now)
    run(["git", "update-ref", f"refs/heads/{branch}", new, tip], cwd=out_repo)
    run(["git", "reset", "-q", "--hard", branch], cwd=out_repo)
    # drop the fetched private objects again (they were never referenced by a public commit)
    subprocess.run(["git", "reflog", "expire", "--expire=now", "--all"], cwd=out_repo, check=True)
    subprocess.run(["git", "gc", "-q", "--prune=now"], cwd=out_repo, check=True)   # also drops packed ones
    return new


def check_published(repo, branch):
    """The local public repo must be exactly what GitHub has (no unpushed or diverged state)."""
    remote = git(repo, "ls-remote", "origin", f"refs/heads/{branch}").split()
    local = git(repo, "rev-parse", branch)
    if not remote or remote[0] != local:
        sys.exit(f"export_public: {repo} {branch} = {local[:10]} but GitHub has "
                 f"{remote[0][:10] if remote else 'nothing'}; push or re-sync first")


def export_incremental(out, message):
    state = load_state()
    if not os.path.isdir(os.path.join(out, ".git")):
        sys.exit(f"export_public: {out} is not the public repo; run with --initial for a first publication")
    for d, _, branch in REPOS:
        check_published(os.path.join(out, d), branch)
    check_published(out, "main")
    gitlinks, new_state, notes = {}, {}, []
    for d, _, branch in REPOS:
        src, dst = os.path.join(DEV, d), os.path.join(out, d)
        if git(src, "rev-parse", "master") != git(dst, "rev-parse", "master"):
            sys.exit(f"export_public: {d}: the upstream base (master) moved; incremental export cannot carry a "
                     "rebase onto new upstream - decide how to publish that first")
        subj = subjects(src, state.get(d), branch)
        msg = message or (f"Update ({d})\n\n" + "\n".join(f"- {x}" for x in subj) + "\n")
        gitlinks[d] = incremental_commit(dst, src, f"refs/heads/{branch}", branch, [], {}, msg)
        new_state[d] = git(src, "rev-parse", branch)
        notes += subj
    subj = subjects(DEV, state.get("main"), "main")
    msg = message or ("Update\n\n" + "\n".join(f"- {x}" for x in dict.fromkeys(subj + notes)) + "\n")
    incremental_commit(out, DEV, "refs/heads/main", "main", HOLD_PATHS, gitlinks, msg)
    new_state["main"] = git(DEV, "rev-parse", "main")
    return new_state


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--message", help="commit message for the new public commits (default: private subjects)")
    ap.add_argument("--initial", action="store_true", help="rebuild from scratch as a short history (force push)")
    args = ap.parse_args()
    out = os.path.abspath(os.path.expanduser(args.out))
    if out == DEV:
        sys.exit("export_public: refusing to overwrite dev workspace")

    if not os.path.isfile(HOLD_FILE):
        sys.exit(f"export_public: {HOLD_FILE} is missing; without it, private paths could be published")
    with open(HOLD_FILE) as f:
        HOLD_PATHS.extend(ln.strip() for ln in f if ln.strip() and not ln.startswith("#"))

    # Refuse if tracked changes are uncommitted
    for rel in (".", "nuttx", "apps"):
        p = os.path.join(DEV, rel)
        st = subprocess.check_output(["git", "-C", p, "status", "--porcelain", "--untracked-files=no"], text=True)
        if st.strip():
            sys.exit(f"export_public: uncommitted tracked changes in {p}; commit first:\n{st}")

    if not args.initial:
        state = export_incremental(out, args.message)
        scrub(out)
        save_state(state)
        print(f"\nPublic repo updated at: {out} (push normally: submodules nuvi first, then main)")
        return

    if os.path.exists(out):
        shutil.rmtree(out)

    # Clone superproject cleanly from tracked commits only (no private/, blobs/, captures/)
    run(["git", "clone", "--no-hardlinks", "--branch", "main", f"file://{DEV}", out])
    run(["git", "remote", "set-url", "origin", f"https://github.com/{GH_USER}/nuvi-nuttx.git"], cwd=out)
    pin_identity(out)

    gitlinks = {}
    # Clone clean nuttx & apps submodules (both master + nuvi branches, no alternates)
    for sub, repo in (("nuttx", "nuttx"), ("apps", "nuttx-apps")):
        src = os.path.join(DEV, sub)
        dst = os.path.join(out, sub)
        if os.path.exists(dst):
            shutil.rmtree(dst)
        run(["git", "clone", "--no-hardlinks", "--branch", "nuvi", f"file://{src}", dst])
        # Also keep local master ref at upstream base so scrub_check diff master..HEAD works
        base = subprocess.check_output(["git", "-C", src, "rev-parse", "master"], text=True).strip()
        run(["git", "branch", "master", base], cwd=dst)
        run(["git", "remote", "set-url", "origin", f"https://github.com/{GH_USER}/{repo}.git"], cwd=dst)
        run(["git", "remote", "add", "upstream", f"https://github.com/apache/{repo}.git"], cwd=dst)
        pin_identity(dst)
        gitlinks[sub] = squash_submodule(dst, sub)

    squash_superproject(out, gitlinks)
    hold_back(out)       # one commit now: drops HOLD_PATHS, prunes every other ref, gc

    scrub(out)
    save_state({d: git(os.path.join(DEV, d), "rev-parse", b) for d, _, b in REPOS} | {"main": git(DEV, "rev-parse", "main")})
    print(f"\nClean public export ready at: {out}")


def scrub(out):
    """Strict scrub check on the exported public tree."""
    cmd = [sys.executable, os.path.join(out, "scripts", "scrub_check.py"), "--strict"]
    extra = os.path.join(DEV, "private", "scrub_extra.txt")
    if os.path.isfile(extra):
        cmd += ["--extra-patterns", extra]
    if os.path.isfile(HOLD_FILE):
        cmd += ["--hold-paths", HOLD_FILE]
    run(cmd, cwd=out)


if __name__ == "__main__":
    main()
