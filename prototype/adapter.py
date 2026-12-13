import fcntl
import hashlib
import json
import os
import re
import signal
import struct
import sys
import tempfile
import time
import tomllib
import urllib.request
from pathlib import Path
from urllib.error import HTTPError

import createrepo_c as cr

from providers import discover, http, https, metadata

LIMIT = 16 << 20


def validate(source, checksum):
    release = {"repository", "tag", "asset"}
    web = {"url", "template"}
    fields = {
        "github": release,
        "forgejo": release | {"host"},
        "gitlab": release | {"host"},
        "json": web | {"items", "link", "digest", "size_path"},
        "html": web | {"selector", "attribute", "asset"},
        "regex": web | {"regex", "asset"},
        "direct": {"url"},
    }
    checks = {
        "config": {"sha256"},
        "file": {"checksum_url", "regex"},
        "header": {"header"},
        "api": set(),
    }
    for name, obj, allowed in (
        ("source", source, fields),
        ("checksum", checksum, checks),
    ):
        provider = obj.get("provider", "api")
        if not isinstance(provider, str) or provider not in allowed:
            raise ValueError(f"{name}.provider must be one of {list(allowed)}")
        for key, value in obj.items():
            if (
                name == "checksum"
                and key == "length"
                and type(value) == int
                and value > 0
            ):
                continue
            if (
                key not in allowed[provider] | {"provider"}
                or not isinstance(value, str)
                or not value
            ):
                raise ValueError(f"Unknown or invalid {name}.{key} for {provider}")
        required = {
            "config": ["sha256"],
            "file": ["checksum_url"],
            "html": ["selector"],
            "json": ["items", "link"],
            "regex": ["regex"],
            "forgejo": ["host"],
        }.get(provider, [])
        if name == "source":
            required.append(
                "repository" if "repository" in allowed[provider] else "url"
            )
        for key in required:
            if key not in obj:
                raise ValueError(f"Set {name}.{key} for {provider}")


def package(root, url, size, digest, allow_full):
    https(url)
    if size is not None and (type(size) != int or size < 112):
        raise ValueError("Invalid RPM size")
    if digest is not None and not re.fullmatch("[a-f0-9]{64}", digest):
        raise ValueError("Invalid SHA-256")
    prefix = root / (digest + ".rpm") if digest else None
    if not size or not prefix or not prefix.exists():
        if not (size and digest) and not allow_full:
            raise ValueError(
                "Provide checksum and size via [checksum], SHA-256 required"
            )
        data = None
        if size and digest:
            try:
                data = header(url, size)
            except (ValueError, HTTPError) as exc:
                if not allow_full or isinstance(exc, HTTPError) and exc.code != 416:
                    raise
        if data is None:
            with (
                http.open(url, timeout=30) as response,
                tempfile.NamedTemporaryFile(dir=root) as rpm,
            ):
                if response.status != 200:
                    raise ValueError("Expected HTTP 200")
                while chunk := response.read(1 << 20):
                    if rpm.tell() + len(chunk) > min(size or 2**31, 2**31):
                        raise ValueError("RPM exceeds size limit")
                    rpm.write(chunk)
                if size and size != rpm.tell():
                    raise ValueError("RPM size mismatch")
                size = rpm.tell()
                rpm.seek(0)
                actual = hashlib.file_digest(rpm, "sha256").hexdigest()
                if digest and digest != actual:
                    raise ValueError("RPM SHA-256 mismatch")
                digest = actual
                prefix = root / (digest + ".rpm")
                end = cr.package_from_rpm(rpm.name).rpm_header_end
                if not 112 < end <= LIMIT:
                    raise ValueError("Invalid RPM header size")
                rpm.seek(0)
                data = rpm.read(end)
        with tempfile.NamedTemporaryFile(dir=root, delete=False) as tmp:
            tmp.write(data)
        try:
            cr.package_from_rpm(tmp.name)
            os.replace(tmp.name, prefix)
        finally:
            Path(tmp.name).unlink(missing_ok=True)
    p = cr.package_from_rpm(str(prefix))
    p.pkgId = digest
    p.checksum_type = "sha256"
    p.size_package = size
    p.location_href = url
    return p


def build(root, offline, config, refresh=False):
    key = hashlib.sha256(config.encode()).hexdigest()
    current = root / (key + ".current")
    if current.exists() and (
        offline or not refresh and time.time() - current.lstat().st_mtime < 3600
    ):
        return current.resolve(strict=True)
    if offline:
        raise ValueError("Missing header cache, run dnf makecache")
    cfg = tomllib.loads(config)
    source = cfg.pop("source", {})
    options = cfg.pop("metadata", {})
    checksum = cfg.pop("checksum", {})
    for name, section in (
        ("source", source),
        ("checksum", checksum),
        ("metadata", options),
    ):
        if not isinstance(section, dict):
            raise TypeError(f"Expected [{name}] table")
    full = options.pop("allow_full_download", False)
    if cfg or options or type(full) != bool:
        raise ValueError("Unknown TOML options or invalid metadata.allow_full_download")
    validate(source, checksum)
    packages = []
    for item in discover(**source):
        if len(packages) >= 100:
            raise ValueError("Narrow asset pattern to at most 100 packages")
        packages.append(package(root, *metadata(*item, **checksum), full))
    if not packages:
        raise ValueError("No matching RPM, check source.tag and source.asset")
    if len({p.nevra() for p in packages}) != len(packages):
        raise ValueError("Duplicate NEVRA, narrow source.asset")
    identity = [(p.pkgId, p.location_href, p.size_package) for p in packages]
    dest = root / ("repo-" + hashlib.sha256(json.dumps(identity).encode()).hexdigest())
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        if not dest.exists():
            repo = Path(tmp) / "repo"
            repo.mkdir()
            with cr.RepositoryWriter(str(repo), num_packages=len(packages)) as writer:
                for p in packages:
                    writer.add_pkg(p)
            repo.rename(dest)
        link = Path(tmp) / "current"
        link.symlink_to(dest)
        link.replace(current)
    return dest


def header(url, size):
    data = bytearray()

    def extend(end):
        start = len(data)
        if not start < end < size or end > LIMIT:
            raise ValueError("Invalid RPM header size or exceeded 16 MiB")
        req = urllib.request.Request(url, headers={"Range": f"bytes={start}-{end - 1}"})
        with http.open(req, timeout=8) as r:
            if (
                r.status != 206
                or r.headers.get("Content-Range") != f"bytes {start}-{end - 1}/{size}"
            ):
                raise ValueError(
                    "Expected HTTP 206 and exact Content-Range, check URL and size"
                )
            data.extend(r.read(end - start + 1))
            if len(data) != end:
                raise ValueError("Invalid Range response length")

    def boundary(offset):
        extend(offset + 16)
        magic, count, length = struct.unpack_from(">4s4xII", data, offset)
        if magic != bytes.fromhex("8eade801"):
            raise ValueError("Invalid RPM header")
        return offset + 16 + 16 * count + length

    main = (boundary(96) + 7) & ~7
    extend(boundary(main))
    return data


def conf(key, value=None):
    args = {"key": key}
    if value is not None:
        args["value"] = value
    print(
        json.dumps(
            {"op": "get" if value is None else "set", "domain": "conf", "args": args}
        ),
        flush=True,
    )
    reply = json.loads(input())
    if reply["status"] != "OK":
        raise RuntimeError(reply)
    return reply["return"]["keys_val"][0]["value"]


def main():
    def timeout(*_):
        raise TimeoutError("Source preparation exceeded 180 seconds")

    signal.signal(signal.SIGALRM, timeout)
    signal.alarm(180)
    offline = conf("cacheonly") != "none"
    root = (
        Path("/var/cache/external-rpm")
        if not os.getuid()
        else Path.home() / ".cache/external-rpm"
    )
    args = Path(f"/proc/{os.getppid()}/cmdline").read_bytes().split(b"\0")
    legacy = Path("/etc/external.toml")
    configs = {"external": legacy} if legacy.exists() else {}
    for path in sorted(Path("/etc/dnf/external-rpm.d").glob("*.toml")):
        if not re.fullmatch("[a-zA-Z0-9_-]+", path.stem):
            raise ValueError(f"{path}: use letters, digits, - or _ in filename")
        configs["external-" + path.stem] = path
    for repo, path in configs.items():
        try:
            if conf(repo + ".enabled") in ("0", "false"):
                continue
            cache = root if repo == "external" else root / repo
            cache.mkdir(parents=True, exist_ok=True, mode=0o700)
            with (cache / "lock").open("a") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                dest = build(cache, offline, path.read_text(), b"--refresh" in args)
            conf(repo + ".baseurl", dest.as_uri())
        except IndexError as exc:
            raise ValueError(
                f"{path}: check [{repo}] registration and selectors"
            ) from exc
        except Exception as exc:
            raise RuntimeError(f"{path}: {exc}") from exc


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:  # noqa: BLE001 - report failures through Actions
        print(
            json.dumps({"op": "stop", "args": {"message": str(exc)}}),
            flush=True,
        )
        sys.exit(str(exc))
