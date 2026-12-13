import base64
import fnmatch
import json
import re
import urllib.request
from urllib.error import HTTPError
from urllib.parse import quote, unquote, urljoin, urlsplit


def https(url):
    if not isinstance(url, str) or not re.fullmatch(r"https://[^\s]+", url):
        raise ValueError("Expected HTTPS URL")
    if not urlsplit(url).hostname or urlsplit(url).username is not None:
        raise ValueError("Expected host without credentials")
    return url


class HTTPS(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, url):
        target = super().redirect_request(req, fp, code, msg, headers, https(url))
        target.method = req.get_method()
        return target


http = urllib.request.build_opener(HTTPS)


def read(url):
    with http.open(https(url), timeout=10) as response:
        data = response.read(8_388_609)
        if len(data) > 8_388_608:
            raise ValueError("Source response exceeds 8 MiB")
        return data.decode()


def select(obj, path):
    from jsonpath_ng.ext import parse

    return [match.value for match in parse(path).find(obj)]


def releases(url):
    separator = "&" if "?" in url else "?"
    previous = None
    for page in range(1, 11):
        rows = json.loads(read(f"{url}{separator}page={page}"))
        if not isinstance(rows, list):
            raise TypeError("Expected a release array, check repository and host")
        if not rows or rows == previous:
            return
        yield from rows
        previous = rows
    raise ValueError("No matching release on first 10 pages, check source.tag")


def discover(
    provider,
    *,
    url=None,
    repository=None,
    host=None,
    tag="*",
    asset="*.rpm",
    items=None,
    link=None,
    digest=None,
    size_path=None,
    selector=None,
    attribute="href",
    regex=None,
    template="{url}",
):
    if provider == "direct":
        yield https(url), None, None
        return
    if provider in ("github", "gitlab", "forgejo"):
        if not repository or not re.fullmatch(r"[\w.-]+(?:/[\w.-]+)+", repository):
            raise ValueError("Set source.repository to owner/project")
        if provider == "github":
            url = f"https://api.github.com/repos/{repository}/releases?per_page=30"
        elif provider == "gitlab":
            url = f"{host or 'https://gitlab.com'}/api/v4/projects/{quote(repository, safe='')}/releases"
        else:
            url = f"{https(host)}/api/v1/repos/{repository}/releases"
        for release in releases(url):
            if (
                release.get("draft")
                or release.get("prerelease")
                or not fnmatch.fnmatchcase(release["tag_name"], tag)
            ):
                continue
            assets = release["assets"]
            if provider == "gitlab":
                assets = assets["links"]
            matches = [a for a in assets if fnmatch.fnmatchcase(a["name"], asset)]
            if matches:
                for a in matches:
                    yield (
                        a.get("browser_download_url") or a["url"],
                        a.get("size"),
                        a.get("digest"),
                    )
                return
        return
    if provider == "json":
        for row in select(json.loads(read(url)), items):
            yield (
                urljoin(url, template.replace("{url}", select(row, link)[0])),
                select(row, size_path)[0] if size_path else None,
                select(row, digest)[0] if digest else None,
            )
        return
    if provider == "html":
        from bs4 import BeautifulSoup

        links = (
            el[attribute]
            for el in BeautifulSoup(read(url), "html.parser").select(selector)
        )
    elif provider == "regex":
        links = (m.group(1) for m in re.finditer(regex, read(url)))
    else:
        raise ValueError(f"Unknown source.provider {provider}")
    for value in links:
        target = urljoin(url, template.replace("{url}", value))
        if fnmatch.fnmatchcase(urlsplit(target).path.split("/")[-1], asset):
            yield target, None, None


def metadata(
    url,
    size,
    digest,
    *,
    provider="api",
    sha256=None,
    checksum_url=None,
    header="Content-Digest",
    regex=None,
    length=None,
):
    https(url)
    name = unquote(urlsplit(url).path.split("/")[-1])
    if length is not None:
        size = length
    if not size or provider == "header":
        if provider == "header" and header.lower() in ("etag", "if-none-match"):
            raise ValueError("ETag is not a checksum")
        try:
            with http.open(urllib.request.Request(url, method="HEAD"), timeout=10) as r:
                size = size or int(r.headers.get("Content-Length", 0)) or None
                if provider == "header":
                    digest = r.headers.get(header)
                    if digest and digest.startswith("sha-256="):
                        digest = base64.b64decode(
                            digest[8:].strip(":"), validate=True
                        ).hex()
        except HTTPError as exc:
            if exc.code not in (405, 501):
                raise
            if provider == "header":
                digest = None
        if not size:
            req = urllib.request.Request(url, headers={"Range": "bytes=0-0"})
            try:
                with http.open(req, timeout=10) as response:
                    match = re.fullmatch(
                        r"bytes 0-0/([0-9]+)", response.headers.get("Content-Range", "")
                    )
                    if response.status == 206 and match:
                        size = int(match[1])
            except HTTPError as exc:
                if exc.code != 416:
                    raise
    if provider == "file":
        target = checksum_url.replace("{name}", quote(name, safe="")).replace("{url}", url)
        text = read(urljoin(url, target))
        pattern = regex or rf"^([a-fA-F0-9]{{64}})[ \t]+\*?{re.escape(name)}$"
        matches = [m.group(1) for m in re.finditer(pattern, text, re.MULTILINE)]
        if len(matches) != 1:
            raise ValueError("Expected exactly one checksum for " + name)
        digest = matches[0]
    elif provider == "config":
        digest = sha256
    elif provider not in ("api", "header"):
        raise ValueError("Expected checksum.provider api, header, file or config")
    return url, size, digest.removeprefix("sha256:").lower() if digest else None
