import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


OWNER = "qigao"
BASE = "salts-base"
CNET = "salts-cnet"
META = "cmeta"
UTILS = "salts-utils"
HTTP = "chttp"
DB = "turbodb"
RAFT = "turboraft"
CACHE = "vcpkg-cache"
VERSION = r"(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)"
SHA = r"[0-9a-f]{40}"

# CMeta qualifies against CNet in CI. Its published libraries need Base only.
SPLIT_SDKS = (CACHE, BASE, CNET, META, UTILS)
STAGES = {
    CNET: ("ci.yml", (CACHE, BASE)),
    META: ("native-sdk-release.yml", (CACHE, BASE, CNET)),
    UTILS: ("ci.yml", (CACHE, BASE, META)),
    HTTP: ("ci.yml", SPLIT_SDKS),
    DB: ("ci.yml", SPLIT_SDKS),
    RAFT: (None, (*SPLIT_SDKS, HTTP, DB)),
}
KEYS = {
    CACHE: "VCPKG_CACHE_VERSION",
    BASE: "SALTS_BASE_VERSION",
    CNET: "SALTS_CNET_VERSION",
    META: "CMETA_VERSION",
    UTILS: "SALTS_UTILS_VERSION",
    HTTP: "CHTTP_VERSION",
    DB: "TURBODB_VERSION",
    "cmeta-ref": "CMETA_REF",
}
MANIFEST_KEYS = {
    CACHE: "vcpkg-cache", BASE: "SaltsBase", CNET: "SaltsCNet",
    META: "CMeta", UTILS: "SaltsUtils",
}


def api(endpoint, *, body=None, binary=False, public=False):
    args = ["gh", "api", endpoint]
    if binary:
        args += ["-H", "Accept: application/octet-stream"]
    if body is not None:
        args += ["--input", "-"]
    env = os.environ.copy()
    if public and (read_token := env.get("SDK_ROLLOUT_READ_TOKEN")):
        env["GH_TOKEN"] = read_token
    result = subprocess.run(
        args, input=None if body is None else json.dumps(body).encode(),
        stdout=subprocess.PIPE, check=True, env=env,
    ).stdout
    return result if binary else json.loads(result)


def repo_path(repo):
    return f"repos/{OWNER}/{repo}"


def release_manifest(repo, version=None):
    path = f"{repo_path(repo)}/releases"
    release = api(f"{path}/tags/v{version}" if version else f"{path}/latest", public=True)
    tag = release["tag_name"]
    if release["draft"] or release["prerelease"] or not re.fullmatch(f"v{VERSION}", tag):
        raise ValueError(f"{repo}: expected a published stable SDK release, got {tag}")
    version = tag[1:]
    name = f"{repo}-{version}-manifest.json"
    assets = [entry for entry in release["assets"] if entry["name"] == name]
    if len(assets) != 1:
        raise ValueError(f"{repo}: expected one {name} on release {tag}")
    asset = assets[0]
    raw = api(f"{path}/assets/{asset['id']}", binary=True, public=True)
    if len(raw) != asset["size"] or f"sha256:{hashlib.sha256(raw).hexdigest()}" != asset["digest"]:
        raise ValueError(f"{repo}: release manifest asset size or digest mismatch for {tag}")
    manifest = json.loads(raw)
    identity = manifest["repository"].removeprefix("https://github.com/")
    if (
        identity != f"{OWNER}/{repo}"
        or manifest["version"] != version
        or manifest.get("tag", tag) != tag
        or not re.fullmatch(SHA, manifest["commit"])
    ):
        raise ValueError(f"{repo}: release manifest identity mismatch for {tag}")
    return version, manifest


def select_stages(base_version):
    version, base = release_manifest(BASE, base_version)
    dependency = base["dependencies"]
    cache = dependency["release"]
    if dependency["repository"] != f"{OWNER}/{CACHE}" or not re.fullmatch(f"v{VERSION}", cache):
        raise ValueError(f"{BASE} {version}: expected an exact {CACHE} release")
    selected = {BASE: version, CACHE: cache[1:]}
    cmeta_commit = None
    for repo, (workflow, upstreams) in STAGES.items():
        waiting = [name for name in upstreams if name not in selected]
        if waiting:
            yield repo, workflow, {}, f"Waiting for matching {' and '.join(waiting)} releases"
            continue
        pins = {name: selected[name] for name in upstreams}
        if workflow:
            candidate, manifest = release_manifest(repo)
            if repo == CNET:
                recorded = {BASE: manifest["base_version"], CACHE: manifest["cache_version"]}
            else:
                recorded = {name: manifest["dependencies"][MANIFEST_KEYS[name]] for name in upstreams}
            if recorded == pins:
                selected[repo] = candidate
                if repo == META:
                    cmeta_commit = manifest["commit"]
                status = f"[{repo} v{candidate}](https://github.com/{OWNER}/{repo}/releases/tag/v{candidate}) matches"
            else:
                differences = ", ".join(
                    f"{name} {recorded[name]} → {pins[name]}" for name in pins if pins[name] != recorded[name]
                )
                status = f"Waiting for a release after v{candidate} ({differences})"
        else:
            status = "Both CHttp and TurboDB have matching releases"
        if repo in (UTILS, HTTP):
            pins["cmeta-ref"] = cmeta_commit
        yield repo, workflow, pins, status


def version_key(repo, dependency):
    if repo == META and dependency == CNET:
        return "SALTS_CORE_VERSION"
    return KEYS[dependency]


def update_pins(repo, path, original, pins):
    text = original
    for dependency, wanted in pins.items():
        key = version_key(repo, dependency)
        value = SHA if key == "CMETA_REF" else VERSION
        if path == ".env.example":
            pattern = rf"(?m)^({key}=)({value})(?=\r?$)"
        else:
            pattern = (
                rf"(?m)^(  {key}: \$\{{\{{ inputs\.[a-z_]+ \|\| )"
                rf"(?:vars\.[A-Z_]+ \|\| )?'({value})(?=' \}}\}}\r?$)"
            )
        matches = list(re.finditer(pattern, text))
        if len(matches) != 1:
            raise ValueError(f"{repo}/{path}: expected one default for {key}, found {len(matches)}")
        match = matches[0]
        current = match[2]
        if value == VERSION and tuple(map(int, wanted.split("."))) < tuple(map(int, current.split("."))):
            raise ValueError(f"{repo}/{path}: refusing to downgrade {key} from {current} to {wanted}")
        if path == ".env.example":
            text = text[:match.start(2)] + wanted + text[match.end(2):]
        else:
            text = text[:match.start()] + match[1] + "'" + wanted + text[match.end():]
        if path == ".env.example" and current != wanted:
            text = re.sub(
                rf"(?m)^(.*(?:=|/){re.escape(dependency)}-){re.escape(current)}(?=[-/])",
                rf"\g<1>{wanted}",
                text,
            )
    return text


def contents(path, filename, commit):
    blob = api(f"{path}/contents/{filename}?ref={commit}")
    return base64.b64decode(blob["content"]).decode("utf-8")


def pull_status(path, pr):
    link = f"[PR #{pr['number']}]({pr['html_url']})"
    if pr["state"] == "closed":
        return f"{link} (closed)"
    runs = api(f"{path}/actions/runs?event=pull_request&status=failure&head_sha={pr['head']['sha']}")
    if runs["workflow_runs"]:
        failed = runs["workflow_runs"][0]
        return f"{link} ([CI failed]({failed['html_url']}))"
    return link


def propose(repo, workflow, pins, apply):
    path = repo_path(repo)
    branch = api(path)["default_branch"]
    head = api(f"{path}/git/ref/heads/{branch}")["object"]["sha"]
    files = [".env.example"]
    if workflow:
        files.append(f".github/workflows/{workflow}")
    edits = {}
    for filename in files:
        original = contents(path, filename, head)
        updated = update_pins(repo, filename, original, pins)
        if updated != original:
            edits[filename] = updated
    if not edits:
        return "Defaults already match"

    base = pins[BASE]
    digest = hashlib.sha256(json.dumps(pins, sort_keys=True).encode()).hexdigest()[:12]
    ref = f"sdk-rollout/base-{base}-{digest}"
    pull = api(f"{path}/pulls?state=all&head={OWNER}:{ref}&base={branch}")
    if pull:
        return pull_status(path, pull[0])
    open_rollouts = [
        pr for pr in api(f"{path}/pulls?state=open&base={branch}&per_page=100")
        if pr["head"]["repo"] and pr["head"]["repo"]["full_name"] == f"{OWNER}/{repo}"
        and pr["head"]["ref"].startswith("sdk-rollout/")
    ]
    if open_rollouts:
        return f"Waiting for {pull_status(path, open_rollouts[0])} to close"
    if not apply:
        return "Would open an upgrade PR"

    full_ref = f"refs/heads/{ref}"
    existing = [
        entry for entry in api(f"{path}/git/matching-refs/heads/{ref}")
        if entry["ref"] == full_ref
    ]
    if not existing:
        api(f"{path}/git/refs", body={"ref": full_ref, "sha": head})
        ref_head = head
    else:
        ref_head = existing[0]["object"]["sha"]
    title = f"build: update SDKs for SaltsBase {base}"
    if ref_head == head:
        api("graphql", body={
            "query": (
                "mutation($input: CreateCommitOnBranchInput!) {"
                " createCommitOnBranch(input: $input) { commit { oid } } }"
            ),
            "variables": {"input": {
                "branch": {"repositoryNameWithOwner": f"{OWNER}/{repo}", "branchName": ref},
                "expectedHeadOid": head,
                "message": {"headline": title},
                "fileChanges": {"additions": [
                    {"path": filename, "contents": base64.b64encode(text.encode()).decode()}
                    for filename, text in edits.items()
                ]},
            }},
        })
    else:
        commit = api(f"{path}/commits/{ref_head}")
        if (
            commit["commit"]["message"] != title
            or {entry["filename"] for entry in commit["files"]} != edits.keys()
            or any(contents(path, filename, ref_head) != text for filename, text in edits.items())
        ):
            raise ValueError(f"{repo}: existing {ref} contains unexpected changes")
    body = "Proposed exact SDK releases:\n\n" + "\n".join(
        f"- [{name} v{version}](https://github.com/{OWNER}/{name}/releases/tag/v{version})"
        for name, version in pins.items() if name != "cmeta-ref"
    )
    if "cmeta-ref" in pins:
        body += f"\n\nCMeta source commit: `{pins['cmeta-ref']}`."
    pr = api(f"{path}/pulls", body={"title": title, "head": ref, "base": branch, "body": body})
    return f"[PR #{pr['number']}]({pr['html_url']})"


def report(message):
    print(message, flush=True)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as output:
            output.write(message + "\n")


def main():
    parser = argparse.ArgumentParser(description="Reconcile downstream SDK pin PRs for SaltsBase.")
    parser.add_argument("--base", default="", help="Exact Base version, or empty for latest published")
    parser.add_argument("--apply", action="store_true", help="Allow creation of downstream PRs")
    args = parser.parse_args()
    if args.base and not re.fullmatch(VERSION, args.base):
        parser.error("--base must be a stable version without a leading v")

    report("| Repository | Published SDK | Upgrade PR |")
    report("| --- | --- | --- |")
    for repo, workflow, pins, status in select_stages(args.base):
        action = propose(repo, workflow, pins, args.apply) if pins else "Waiting"
        report(f"| {repo} | {status} | {action} |")


if __name__ == "__main__":
    main()
