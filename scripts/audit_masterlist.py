#!/usr/bin/env python3
"""
Blacksmith Masterlist & Source Manifest Validator + Release Stamper (Gate A28).

Validates:
  1. `masterlist.json` (`schema = blacksmith.masterlist.v1`) against live
     `abi/bs_abi_version.h` constants, HTTPS-only URL rules, 4-part `M.A.F.P`
     version syntax, unique IDs, and zero `/Users/` leaks.
  2. `blacksmith-source.json` (`schema = blacksmith.source.v1`) for Core, App,
     Patrons, single Shelves, and multi-item Shelf catalogs, with optional
     Patron `manifest.conf` parity checks and `--require-sha256` release checks.
  3. `--stamp-release`: computes exact SHA-256 digests and byte lengths for
     built release artifacts so CI workflows never duplicate manifest logic.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import tempfile
from pathlib import Path

VER4_RE = re.compile(r"^\d+\.\d+\.\d+\.\d+$")
VER_FLEX_RE = re.compile(r"^\d+(?:\.\d+){1,3}$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
REPO_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,63}$")
VALID_SOURCE_KINDS = frozenset({"core", "sdk", "app", "patron", "shelf", "shelf_catalog"})
VALID_SHELF_KINDS = frozenset({"runner", "guest_libs", "runtime", "storefront"})


def parse_version_header(path: Path) -> tuple[str, int]:
    txt = path.read_text(encoding="utf-8")
    vm = re.search(r'^\s*#define\s+BS_VER_STRING\s+"([^"]+)"', txt, re.M)
    gm = re.search(r"^\s*#define\s+BS_ABI_GEN\s+(\d+)[uU]?", txt, re.M)
    if not vm or not gm:
        raise RuntimeError(f"Unable to parse BS_VER_STRING / BS_ABI_GEN from {path}")
    return vm.group(1), int(gm.group(1))


def parse_manifest_conf(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line or "=" not in line:
            continue
        k, v = line.split("=", 1)
        out[k.strip()] = v.strip()
    return out


def ver4_maf(ver: object) -> tuple[int, int, int] | None:
    if not isinstance(ver, str) or not VER4_RE.match(ver):
        return None
    parts = ver.split(".")
    return (int(parts[0]), int(parts[1]), int(parts[2]))


def check_https_url(label: str, url: object, errs: list[str]) -> None:
    if not isinstance(url, str) or not url.startswith("https://"):
        errs.append(f"{label}: URL must start with https:// (got {url!r})")
    elif "/Users/" in url:
        errs.append(f"{label}: hardcoded /Users/ path leaked in URL")


def verify_asset_list(
    prefix: str, assets: object, require_sha256: bool, errs: list[str]
) -> None:
    if not isinstance(assets, list) or not assets:
        errs.append(f"{prefix}: assets must be a non-empty list")
        return
    seen_files: set[str] = set()
    for i, item in enumerate(assets):
        tag = f"{prefix}.assets[{i}]"
        if not isinstance(item, dict):
            errs.append(f"{tag}: must be an object")
            continue
        fn = item.get("filename")
        if not isinstance(fn, str) or not fn or "/" in fn or "\\" in fn:
            errs.append(f"{tag}: invalid filename {fn!r}")
        elif fn in seen_files:
            errs.append(f"{tag}: duplicate filename {fn!r}")
        else:
            seen_files.add(fn)
        check_https_url(f"{tag}.url", item.get("url"), errs)
        sha = item.get("sha256", "")
        nbytes = item.get("bytes", 0)
        if not isinstance(sha, str):
            errs.append(f"{tag}.sha256: must be string")
        elif require_sha256:
            if not SHA256_RE.match(sha):
                errs.append(f"{tag}.sha256: release manifest requires 64-hex lowercase sha256")
            if not isinstance(nbytes, int) or nbytes <= 0:
                errs.append(f"{tag}.bytes: release manifest requires positive byte length")
        elif sha and not SHA256_RE.match(sha):
            errs.append(f"{tag}.sha256: malformed sha256 {sha!r}")


def verify_source_dict(
    data: object,
    label: str = "blacksmith-source.json",
    require_sha256: bool = False,
    expected_core_ver: str | None = None,
    expected_abi_gen: int | None = None,
    patron_manifest: dict[str, str] | None = None,
) -> list[str]:
    errs: list[str] = []
    if not isinstance(data, dict):
        return [f"{label}: root JSON must be an object"]
    raw_dump = json.dumps(data)
    if "/Users/" in raw_dump:
        errs.append(f"{label}: hardcoded /Users/ path leaked in manifest")

    if data.get("schema") != "blacksmith.source.v1":
        errs.append(f"{label}: schema must be 'blacksmith.source.v1'")
    kind = data.get("kind")
    if kind not in VALID_SOURCE_KINDS:
        errs.append(f"{label}: invalid kind {kind!r}")
    sid = data.get("id")
    if not isinstance(sid, str) or not ID_RE.match(sid):
        errs.append(f"{label}: invalid id {sid!r}")
    for key in ("name", "owner"):
        if not isinstance(data.get(key), str) or not str(data.get(key)).strip():
            errs.append(f"{label}: missing non-empty '{key}'")
    repo = data.get("repo")
    if not isinstance(repo, str) or not REPO_RE.match(repo):
        errs.append(f"{label}: invalid repo {repo!r}")
    if "homepage" in data:
        check_https_url(f"{label}.homepage", data.get("homepage"), errs)

    ver = data.get("version")
    ver_re = VER_FLEX_RE if kind in ("shelf", "shelf_catalog") else VER4_RE
    if not isinstance(ver, str) or not ver_re.match(ver):
        errs.append(f"{label}: invalid version {ver!r}")

    if kind in ("core", "sdk", "patron"):
        abi = data.get("abi_gen")
        if not isinstance(abi, int) or abi < 1:
            errs.append(f"{label}: abi_gen must be a positive integer")
        min_sdk = data.get("min_sdk_version")
        if not isinstance(min_sdk, str) or not VER4_RE.match(min_sdk):
            errs.append(f"{label}: min_sdk_version must be M.A.F.P (got {min_sdk!r})")

    if kind in ("core", "sdk"):
        if expected_core_ver and ver != expected_core_ver:
            errs.append(f"{label}: version {ver!r} != BS_VER_STRING {expected_core_ver!r}")
        if expected_abi_gen is not None and data.get("abi_gen") != expected_abi_gen:
            errs.append(f"{label}: abi_gen {data.get('abi_gen')!r} != BS_ABI_GEN {expected_abi_gen!r}")
    elif kind == "patron":
        if expected_abi_gen is not None and data.get("abi_gen") != expected_abi_gen:
            errs.append(f"{label}: abi_gen {data.get('abi_gen')!r} != BS_ABI_GEN {expected_abi_gen!r}")
        if expected_core_ver:
            min_maf = ver4_maf(data.get("min_sdk_version"))
            sdk_maf = ver4_maf(expected_core_ver)
            if min_maf is not None and sdk_maf is not None:
                if (min_maf[0], min_maf[1]) != (sdk_maf[0], sdk_maf[1]):
                    errs.append(
                        f"{label}: min_sdk_version {data.get('min_sdk_version')!r} ABI generation "
                        f"!= build SDK {expected_core_ver!r}"
                    )
                elif min_maf[2] > sdk_maf[2]:
                    errs.append(
                        f"{label}: min_sdk_version {data.get('min_sdk_version')!r} "
                        f"> build SDK {expected_core_ver!r}"
                    )

    if kind == "shelf_catalog":
        items = data.get("items")
        if not isinstance(items, list) or not items:
            errs.append(f"{label}: shelf_catalog requires non-empty items[]")
        else:
            seen_ids: set[str] = set()
            for i, it in enumerate(items):
                tag = f"{label}.items[{i}]"
                if not isinstance(it, dict):
                    errs.append(f"{tag}: must be object")
                    continue
                iid = it.get("id")
                if not isinstance(iid, str) or not ID_RE.match(iid):
                    errs.append(f"{tag}: invalid item id {iid!r}")
                elif iid in seen_ids:
                    errs.append(f"{tag}: duplicate item id {iid!r}")
                else:
                    seen_ids.add(iid)
                if it.get("shelf_kind") not in VALID_SHELF_KINDS:
                    errs.append(f"{tag}: invalid shelf_kind {it.get('shelf_kind')!r}")
                iver = it.get("version")
                if not isinstance(iver, str) or not VER_FLEX_RE.match(iver):
                    errs.append(f"{tag}: invalid version {iver!r}")
                verify_asset_list(tag, it.get("assets"), require_sha256, errs)
    else:
        verify_asset_list(label, data.get("assets"), require_sha256, errs)

    if patron_manifest is not None and kind == "patron":
        if patron_manifest.get("stem") != sid:
            errs.append(f"{label}: id {sid!r} != manifest.conf stem {patron_manifest.get('stem')!r}")
        if patron_manifest.get("version") != ver:
            errs.append(f"{label}: version {ver!r} != manifest.conf version {patron_manifest.get('version')!r}")
        src_msdk = data.get("min_sdk_version")
        pm_msdk = patron_manifest.get("min_sdk_version")
        src_maf = ver4_maf(src_msdk)
        pm_maf = ver4_maf(pm_msdk)
        if src_maf is None or pm_maf is None or src_maf != pm_maf:
            errs.append(
                f"{label}: min_sdk_version {src_msdk!r} != "
                f"manifest.conf {pm_msdk!r} (M.A.F floor mismatch)"
            )
    return errs


def verify_masterlist_dict(
    data: object,
    label: str = "masterlist.json",
    expected_core_ver: str | None = None,
    expected_abi_gen: int | None = None,
    expected_app_ver: str | None = None,
) -> list[str]:
    errs: list[str] = []
    if not isinstance(data, dict):
        return [f"{label}: root JSON must be an object"]
    if "/Users/" in json.dumps(data):
        errs.append(f"{label}: hardcoded /Users/ path leaked in masterlist")
    if data.get("schema") != "blacksmith.masterlist.v1":
        errs.append(f"{label}: schema must be 'blacksmith.masterlist.v1'")
    owner = data.get("owner")
    if not isinstance(owner, str) or not owner.strip():
        errs.append(f"{label}: missing owner")
    check_https_url(f"{label}.masterlist_url", data.get("masterlist_url"), errs)

    for sec in ("core", "sdk", "app"):
        obj = data.get(sec)
        if sec == "sdk" and obj is None:
            continue
        if not isinstance(obj, dict):
            errs.append(f"{label}.{sec}: must be an object")
            continue
        repo = obj.get("repo")
        if not isinstance(repo, str) or not REPO_RE.match(repo):
            errs.append(f"{label}.{sec}.repo: invalid repo {repo!r}")
        ver = obj.get("version")
        if not isinstance(ver, str) or not VER4_RE.match(ver):
            errs.append(f"{label}.{sec}.version: must be M.A.F.P (got {ver!r})")
        check_https_url(f"{label}.{sec}.source_url", obj.get("source_url"), errs)
        check_https_url(f"{label}.{sec}.release_manifest_url", obj.get("release_manifest_url"), errs)
        if sec in ("core", "sdk"):
            if expected_core_ver and ver != expected_core_ver:
                errs.append(f"{label}.{sec}.version {ver!r} != BS_VER_STRING {expected_core_ver!r}")
            if expected_abi_gen is not None and obj.get("abi_gen") != expected_abi_gen:
                errs.append(f"{label}.{sec}.abi_gen {obj.get('abi_gen')!r} != BS_ABI_GEN {expected_abi_gen!r}")
        if sec == "app" and expected_app_ver and ver != expected_app_ver:
            errs.append(f"{label}.app.version {ver!r} != expected app version {expected_app_ver!r}")

    for list_key, strict_v4 in (("patrons", True), ("shelves", False), ("casts", True)):
        entries = data.get(list_key)
        if not isinstance(entries, list) or not entries:
            errs.append(f"{label}.{list_key}: must be a non-empty list")
            continue
        seen_ids: set[str] = set()
        for i, ent in enumerate(entries):
            tag = f"{label}.{list_key}[{i}]"
            if not isinstance(ent, dict):
                errs.append(f"{tag}: must be an object")
                continue
            eid = ent.get("id")
            if not isinstance(eid, str) or not ID_RE.match(eid):
                errs.append(f"{tag}: invalid id {eid!r}")
            elif eid in seen_ids:
                errs.append(f"{tag}: duplicate id {eid!r}")
            else:
                seen_ids.add(eid)
            repo = ent.get("repo")
            if not isinstance(repo, str) or not REPO_RE.match(repo):
                errs.append(f"{tag}.repo: invalid repo {repo!r}")
            ver = ent.get("version")
            vre = VER4_RE if strict_v4 else VER_FLEX_RE
            if not isinstance(ver, str) or not vre.match(ver):
                errs.append(f"{tag}.version: invalid version {ver!r}")
            check_https_url(f"{tag}.source_url", ent.get("source_url"), errs)
            check_https_url(f"{tag}.release_manifest_url", ent.get("release_manifest_url"), errs)
            if list_key == "shelves" and ent.get("shelf_kind") not in VALID_SHELF_KINDS:
                errs.append(f"{tag}.shelf_kind: invalid {ent.get('shelf_kind')!r}")
            if list_key == "patrons":
                msdk = ent.get("min_sdk_version")
                if not isinstance(msdk, str) or not VER4_RE.match(msdk):
                    errs.append(f"{tag}.min_sdk_version: must be M.A.F.P (got {msdk!r})")
                elif expected_core_ver:
                    pm_maf = ver4_maf(msdk)
                    core_maf = ver4_maf(expected_core_ver)
                    if pm_maf is not None and core_maf is not None:
                        if (pm_maf[0], pm_maf[1]) != (core_maf[0], core_maf[1]):
                            errs.append(f"{tag}.min_sdk_version {msdk!r} ABI generation != core {expected_core_ver!r}")
                        elif pm_maf[2] > core_maf[2]:
                            errs.append(f"{tag}.min_sdk_version {msdk!r} > core {expected_core_ver!r}")

    ext = data.get("external_tools", [])
    if not isinstance(ext, list):
        errs.append(f"{label}.external_tools: must be a list")
    else:
        for i, ent in enumerate(ext):
            tag = f"{label}.external_tools[{i}]"
            if not isinstance(ent, dict) or not ent.get("on_demand"):
                errs.append(f"{tag}: external_tools entries must set on_demand=true")
            url = ent.get("appcast_url") or ent.get("source_url")
            check_https_url(f"{tag}.url", url, errs)
    return errs


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def stamp_release_manifest(
    src_path: Path,
    out_path: Path,
    tag: str,
    asset_specs: list[str],
    version_override: str | None = None,
) -> None:
    data = json.loads(src_path.read_text(encoding="utf-8"))
    if version_override:
        data["version"] = version_override
    repo = data["repo"]
    dl_prefix = f"https://github.com/{repo}/releases/download/{tag}"

    by_key: dict[str, Path] = {}
    for spec in asset_specs:
        if "=" not in spec:
            raise RuntimeError(f"--asset must be KEY=PATH, got {spec!r}")
        k, p = spec.split("=", 1)
        fp = Path(p)
        if not fp.is_file():
            raise RuntimeError(f"Release asset not found for {k!r}: {fp}")
        by_key[k.strip()] = fp

    def stamp_list(assets: list[dict], prefix_id: str = "") -> None:
        for a in assets:
            role = str(a.get("role") or "")
            aid = str(a.get("id") or "")
            fp = by_key.get(f"{prefix_id}:{role}") or by_key.get(prefix_id) or by_key.get(aid) or by_key.get(role) or by_key.get(str(a.get("filename") or ""))
            if not fp:
                raise RuntimeError(f"No --asset file provided for {prefix_id or role or a.get('filename')}")
            a["filename"] = fp.name
            a["url"] = f"{dl_prefix}/{fp.name}"
            a["sha256"] = file_sha256(fp)
            a["bytes"] = fp.stat().st_size

    if data.get("kind") == "shelf_catalog":
        for item in data.get("items", []):
            stamp_list(item.get("assets", []), prefix_id=str(item.get("id") or ""))
    else:
        stamp_list(data.get("assets", []))

    errs = verify_source_dict(data, label=str(out_path), require_sha256=True)
    if errs:
        raise RuntimeError("Stamped release manifest failed validation:\n  " + "\n  ".join(errs))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def run_self_test() -> None:
    good_src = {
        "schema": "blacksmith.source.v1",
        "kind": "patron",
        "id": "vk",
        "name": "Vulkan Patron",
        "owner": "frumplethrall",
        "repo": "frumplethrall/Blacksmith.vk.patron",
        "version": "0.2.0.0",
        "abi_gen": 4,
        "min_sdk_version": "0.4.0.0",
        "assets": [
            {
                "role": "patron",
                "filename": "vk.patron.zip",
                "url": "https://github.com/frumplethrall/Blacksmith.vk.patron/releases/latest/download/vk.patron.zip",
                "sha256": "",
                "bytes": 0,
            }
        ],
    }
    if verify_source_dict(good_src, require_sha256=False):
        sys.exit("[FAIL] audit_masterlist self-test: false positive on valid patron source")
    if not verify_source_dict(good_src, require_sha256=True):
        sys.exit("[FAIL] audit_masterlist self-test: missed empty sha256 under --require-sha256")
    bad_http = json.loads(json.dumps(good_src))
    bad_http["assets"][0]["url"] = "http://insecure.example.com/vk.patron.zip"
    if not verify_source_dict(bad_http):
        sys.exit("[FAIL] audit_masterlist self-test: missed insecure http:// URL")
    bad_ver = json.loads(json.dumps(good_src))
    bad_ver["version"] = "1.2"
    if not verify_source_dict(bad_ver):
        sys.exit("[FAIL] audit_masterlist self-test: missed non-4-part Patron version")
    bad_leak = json.loads(json.dumps(good_src))
    bad_leak["homepage"] = "https://github.com/Users/leak"
    if not verify_source_dict(bad_leak):
        sys.exit("[FAIL] audit_masterlist self-test: missed /Users/ path leak")
    if not verify_source_dict(good_src, patron_manifest={"stem": "vk", "version": "0.1.0.0", "min_sdk_version": "0.4.0.0"}):
        sys.exit("[FAIL] audit_masterlist self-test: missed manifest.conf version drift")
    if verify_source_dict(good_src, patron_manifest={"stem": "vk", "version": "0.2.0.0", "min_sdk_version": "0.4.0.1"}):
        sys.exit("[FAIL] audit_masterlist self-test: false positive on compatible P fix digit in manifest.conf")
    if not verify_source_dict(good_src, patron_manifest={"stem": "vk", "version": "0.2.0.0", "min_sdk_version": "0.4.1.0"}):
        sys.exit("[FAIL] audit_masterlist self-test: missed manifest.conf M.A.F feature-floor drift")
    if not verify_source_dict(good_src, patron_manifest={"stem": "vk", "version": "0.2.0.0", "min_sdk_version": "0.4.0"}):
        sys.exit("[FAIL] audit_masterlist self-test: missed non-4-part manifest.conf min_sdk_version")
    if verify_source_dict(
        good_src,
        expected_core_ver="0.4.4.0",
        expected_abi_gen=4,
        patron_manifest={"stem": "vk", "version": "0.2.0.0", "min_sdk_version": "0.4.0.0"},
    ):
        sys.exit("[FAIL] audit_masterlist self-test: false positive on newer additive SDK satisfying older Patron floor")
    if not verify_source_dict(good_src, expected_core_ver="0.4.4.0", expected_abi_gen=5):
        sys.exit("[FAIL] audit_masterlist self-test: missed Patron abi_gen mismatch")
    future_src = json.loads(json.dumps(good_src))
    future_src["min_sdk_version"] = "0.4.5.0"
    if not verify_source_dict(future_src, expected_core_ver="0.4.4.0", expected_abi_gen=4):
        sys.exit("[FAIL] audit_masterlist self-test: missed Patron min_sdk_version newer than build SDK")
    old_abi_src = json.loads(json.dumps(good_src))
    old_abi_src["min_sdk_version"] = "0.3.0.0"
    if not verify_source_dict(old_abi_src, expected_core_ver="0.4.4.0", expected_abi_gen=4):
        sys.exit("[FAIL] audit_masterlist self-test: missed Patron min_sdk_version ABI generation mismatch")

    good_sdk = {
        "schema": "blacksmith.source.v1",
        "kind": "sdk",
        "id": "blacksmith-sdk",
        "name": "Blacksmith SDK",
        "owner": "frumplethrall",
        "repo": "frumplethrall/Blacksmith.sdk",
        "version": "0.4.0.0",
        "abi_gen": 4,
        "min_sdk_version": "0.4.0.0",
        "assets": [
            {
                "role": "sdk",
                "filename": "Blacksmith-SDK-0.4.0.0.tar.gz",
                "url": "https://github.com/frumplethrall/Blacksmith.sdk/releases/latest/download/Blacksmith-SDK-0.4.0.0.tar.gz",
                "sha256": "",
                "bytes": 0,
            }
        ],
    }
    if verify_source_dict(good_sdk, expected_core_ver="0.4.0.0", expected_abi_gen=4):
        sys.exit("[FAIL] audit_masterlist self-test: false positive on valid sdk source")
    if not verify_source_dict(good_sdk, expected_core_ver="0.5.0.0", expected_abi_gen=5):
        sys.exit("[FAIL] audit_masterlist self-test: missed sdk version/abi mismatch")

    bad_ml = {
        "schema": "blacksmith.masterlist.v1",
        "owner": "frumplethrall",
        "masterlist_url": "https://raw.githubusercontent.com/frumplethrall/Blacksmith/main/masterlist.json",
        "core": {
            "id": "blacksmith", "repo": "frumplethrall/Blacksmith", "version": "0.3.0.0", "abi_gen": 3,
            "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json",
        },
        "app": {
            "id": "app", "repo": "frumplethrall/BlacksmithApp", "version": "0.1.6.0",
            "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json",
        },
        "patrons": [
            {"id": "vk", "repo": "frumplethrall/Blacksmith.vk.patron", "version": "0.2.0.0", "min_sdk_version": "0.4.0.0",
             "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json"},
            {"id": "vk", "repo": "frumplethrall/Blacksmith.vk.patron", "version": "0.2.0.0", "min_sdk_version": "0.4.0.0",
             "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json"},
        ],
        "shelves": [
            {"id": "shelf_mono", "shelf_kind": "runtime", "repo": "frumplethrall/Blacksmith.shelves", "version": "11.3.0",
             "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json"},
        ],
        "casts": [
            {"id": "vol", "repo": "frumplethrall/Blacksmith", "version": "0.4.0.0",
             "source_url": "https://example.com/s.json", "release_manifest_url": "https://example.com/r.json"},
        ],
    }
    ml_errs = verify_masterlist_dict(bad_ml, expected_core_ver="0.4.0.0", expected_abi_gen=4)
    if len(ml_errs) < 3:
        sys.exit(f"[FAIL] audit_masterlist self-test: expected version/abi/dup-id failures, got {ml_errs}")

    with tempfile.TemporaryDirectory(prefix="bs-ml-test-") as td:
        root = Path(td)
        src_p = root / "blacksmith-source.json"
        out_p = root / "out.json"
        zip_p = root / "vk.patron.zip"
        src_p.write_text(json.dumps(good_src), encoding="utf-8")
        zip_p.write_bytes(b"PK\x03\x04MOCK_PATRON_ZIP")
        stamp_release_manifest(src_p, out_p, "v0.2.0.0", [f"patron={zip_p}"])
        stamped = json.loads(out_p.read_text(encoding="utf-8"))
        assert stamped["assets"][0]["sha256"] == file_sha256(zip_p)
        assert stamped["assets"][0]["bytes"] == zip_p.stat().st_size
    print("[PASS] Gate A28 self-test verified (0 false positives)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--masterlist", type=Path, default=None)
    ap.add_argument("--source", type=Path, default=None)
    ap.add_argument("--version-header", type=Path, default=None)
    ap.add_argument("--expected-app-ver", default=None)
    ap.add_argument("--check-source", type=Path, default=None)
    ap.add_argument("--patron-manifest", type=Path, default=None)
    ap.add_argument("--require-sha256", action="store_true")
    ap.add_argument("--stamp-release", action="store_true")
    ap.add_argument("--out", type=Path, default=None)
    ap.add_argument("--tag", default="")
    ap.add_argument("--version", default=None)
    ap.add_argument("--asset", action="append", default=[])
    args = ap.parse_args()

    if args.self_test:
        run_self_test()
        return 0

    if args.stamp_release:
        if not args.source or not args.out or not args.tag:
            sys.exit("[FAIL] --stamp-release requires --source, --out, --tag, and --asset KEY=PATH")
        stamp_release_manifest(args.source, args.out, args.tag, args.asset, args.version)
        print(f"[PASS] Stamped verified release manifest -> {args.out}")
        return 0

    exp_ver: str | None = None
    exp_abi: int | None = None
    if args.version_header:
        exp_ver, exp_abi = parse_version_header(args.version_header)

    errs: list[str] = []
    if args.check_source:
        pm = parse_manifest_conf(args.patron_manifest) if args.patron_manifest else None
        data = json.loads(args.check_source.read_text(encoding="utf-8"))
        errs.extend(
            verify_source_dict(
                data,
                label=str(args.check_source),
                require_sha256=args.require_sha256,
                expected_core_ver=exp_ver,
                expected_abi_gen=exp_abi,
                patron_manifest=pm,
            )
        )
    else:
        ml_path = args.masterlist or Path("masterlist.json")
        src_path = args.source or Path("blacksmith-source.json")
        if not args.version_header and Path("abi/bs_abi_version.h").is_file():
            exp_ver, exp_abi = parse_version_header(Path("abi/bs_abi_version.h"))
        ml_data = json.loads(ml_path.read_text(encoding="utf-8"))
        src_data = json.loads(src_path.read_text(encoding="utf-8"))
        errs.extend(verify_masterlist_dict(ml_data, str(ml_path), exp_ver, exp_abi, args.expected_app_ver))
        errs.extend(
            verify_source_dict(
                src_data,
                label=str(src_path),
                require_sha256=args.require_sha256,
                expected_core_ver=exp_ver,
                expected_abi_gen=exp_abi,
            )
        )
        if args.expected_app_ver and src_data.get("kind") == "app" and src_data.get("version") != args.expected_app_ver:
            errs.append(f"{src_path}: version {src_data.get('version')!r} != expected app version {args.expected_app_ver!r}")
        if not errs:
            pc = len(ml_data.get("patrons", []))
            sc = len(ml_data.get("shelves", []))
            cc = len(ml_data.get("casts", []))
            print(
                f"[PASS] Gate A28: Masterlist & Source Manifest valid "
                f"(core={exp_ver} ABI={exp_abi}, {pc} Patrons, {sc} Shelves, {cc} Casts, 0 /Users/ leaks)"
            )
            return 0

    if errs:
        sys.exit("[FAIL] Gate A28 Masterlist/Source validation failed:\n  " + "\n  ".join(errs))
    print(f"[PASS] Verified Blacksmith source manifest: {args.check_source}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
