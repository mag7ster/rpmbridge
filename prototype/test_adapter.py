import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import adapter
import providers

URL = "https://example.org/a.rpm"
SHA = "a" * 64


class Tests(unittest.TestCase):
    @patch("providers.read")
    def test_second_page(self, read):
        read.side_effect = [
            '[{"tag_name":"old"}]',
            json.dumps([{"tag_name": "v2", "assets": [{"name": "a.rpm", "url": URL}]}]),
        ]
        self.assertEqual(
            next(providers.discover("github", repository="a/b", tag="v2"))[0], URL
        )
        self.assertIn("&page=2", read.call_args.args[0])

    @patch("providers.http.open")
    def test_no_head(self, get):
        response = io.BytesIO()
        response.status = 206
        response.headers = {"Content-Range": "bytes 0-0/1234"}
        get.side_effect = [providers.HTTPError(URL, 405, "", {}, None), response]
        self.assertEqual(providers.metadata(URL, None, SHA), (URL, 1234, SHA))
        self.assertEqual(get.call_args.args[0].get_header("Range"), "bytes=0-0")
        with self.assertRaisesRegex(ValueError, "ETag"):
            providers.metadata(URL, 1234, None, provider="header", header="ETag")

    def test_atomic_refresh(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = '[source]\nprovider="direct"\nurl="' + URL + '"'
            current = root / (
                adapter.hashlib.sha256(config.encode()).hexdigest() + ".current"
            )
            previous = root / "previous"
            previous.mkdir()
            current.symlink_to(previous)
            with (
                patch("adapter.metadata", side_effect=TimeoutError),
                self.assertRaises(TimeoutError),
            ):
                adapter.build(root, False, config, refresh=True)
            self.assertEqual(adapter.build(root, True, config), previous)

    @patch("providers.read")
    def test_discovery(self, read):
        asset = {"name": "a.rpm", "url": URL}
        for provider in ("github", "forgejo", "gitlab"):
            assets = {"links": [asset]} if provider == "gitlab" else [asset]
            read.return_value = json.dumps([{"tag_name": "v1", "assets": assets}])
            result = providers.discover(
                provider, repository="a/b", host="https://example.org"
            )
            self.assertEqual(list(result), [(URL, None, None)])
        read.return_value = '[{"link":"a.rpm"}]'
        self.assertEqual(
            next(providers.discover("json", url=URL, items="$[*]", link="$.link"))[0],
            URL,
        )
        read.return_value = '<a href="/a.rpm">Download</a>'
        self.assertEqual(
            next(providers.discover("html", url=URL, selector="a"))[0], URL
        )
        self.assertEqual(
            next(providers.discover("regex", url=URL, regex='href="([^"]+)"'))[0], URL
        )
        read.return_value = SHA + "  a.rpm"
        self.assertEqual(
            providers.metadata(
                URL, 123, None, provider="file", checksum_url=URL + ".sha256"
            )[2],
            SHA,
        )

    @patch("adapter.http.open")
    def test_refusal(self, get):
        for status in (200, 206):
            response = io.BytesIO(b"payload")
            response.status = status
            response.headers = {}
            response.read = lambda n: self.fail("body was read")
            get.return_value = response
            with self.assertRaises(ValueError):
                adapter.header(URL, 1000)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                adapter.package(Path(tmp), URL, 1000, None, False)
            with self.assertRaises(ValueError):
                adapter.build(Path(tmp), True, "")
        self.assertEqual(get.call_count, 2)

    @patch("adapter.http.open")
    def test_full_opt_in(self, get):
        import glob

        files = glob.glob("/var/cache/libdnf5/external*/packages/bit-*.rpm")
        if not files:
            self.skipTest("DNF Bitwarden fixture unavailable")
        with open(files[0], "rb") as response, tempfile.TemporaryDirectory() as tmp:
            response.status = 200
            get.return_value = response
            p = adapter.package(Path(tmp), URL, None, None, True)
            full = adapter.cr.package_from_rpm(files[0])
            for key in (
                "pkgId",
                "size_package",
                "requires",
                "provides",
                "files",
                "conflicts",
                "obsoletes",
                "rpm_header_end",
            ):
                self.assertEqual(getattr(full, key), getattr(p, key))


if __name__ == "__main__":
    unittest.main()
