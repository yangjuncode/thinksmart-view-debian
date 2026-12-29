# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Tests of image/rootfs/usr/local/sbin/thinksmart-app-install without a network: the apps.d files, the choice of the
release's files, the checksum, the unpacking, a whole install against a made-up release, the download from a server on
127.0.0.1 and the run of the service."""

import contextlib
import hashlib
import http.server
import importlib.machinery
import importlib.util
import io
import json
import os
import shutil
import socket
import ssl
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest
import urllib.parse
import urllib.request
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "image/rootfs/usr/local/sbin/thinksmart-app-install")
REAL = os.path.join(ROOT, "image/rootfs/etc/thinksmart-setup/apps.d/home-companion.json")

sys.dont_write_bytecode = True
_loader = importlib.machinery.SourceFileLoader("thinksmart_app_install", SCRIPT)
_spec = importlib.util.spec_from_loader("thinksmart_app_install", _loader)
ai = importlib.util.module_from_spec(_spec)
_loader.exec_module(ai)
REQUEST, STATUS, WORK = ai.REQUEST, ai.STATUS, ai.WORK        # the real ones: every test has its own

APP = {"name": "Example", "description": "An example", "url": "https://example.org/", "repo": "someone/example",
       "asset": "example-*-arm64.tar.gz", "sums": "SHA256SUMS", "run": ["./install.sh", "--yes"],
       "installed": "/nonexistent/example"}


def bundle(files, top="example-1.0-arm64"):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as t:
        for name, body in files.items():
            info = tarfile.TarInfo(f"{top}/{name}" if top else name)
            info.size, info.mode = len(body), 0o755
            t.addfile(info, io.BytesIO(body))
    return out.getvalue()


def made_up_release(script, base="https://example.org", sums=None):
    """{path: body} of a release of someone/example: GitHub's answer, the bundle and its checksum file."""
    data = bundle({"install.sh": script, "data": os.urandom(ai.MAX_SUMS)})      # more than fetch takes unless told
    name = "example-1.0-arm64.tar.gz"
    good = f"{hashlib.sha256(data).hexdigest()}  {name}\n".encode()
    release = {"tag_name": "v1.0", "assets": [
        {"name": name, "browser_download_url": f"{base}/dl/{name}", "size": len(data)},
        {"name": "SHA256SUMS", "browser_download_url": f"{base}/dl/SHA256SUMS"}]}
    return {"/repos/someone/example/releases/latest": json.dumps(release).encode(), "/dl/" + name: data,
            "/dl/SHA256SUMS": good if sums is None else sums}


LATEST = "/repos/someone/example/releases/latest"
LIST = "/repos/someone/example/releases?per_page=30"


def a_release(tag, day, prerelease=False, draft=False, size=1000, assets=None):
    """One release of someone/example as GitHub's API tells it, published on that day of December."""
    name = f"example-{tag.lstrip('v')}-arm64.tar.gz"
    return {"tag_name": tag, "prerelease": prerelease, "draft": draft,
            "published_at": None if draft else f"2026-12-{day:02}T10:00:00Z", "assets": [
                {"name": n, "browser_download_url": f"https://example.org/dl/{tag}/{n}", "size": size}
                for n in (assets if assets is not None else [name, "SHA256SUMS"])]}


STABLE = a_release("v1.0", 10)
RC = a_release("v1.1-rc2", 20, prerelease=True, size=2000)
OLDER_RCS = [a_release("v1.1-rc1", 15, prerelease=True), a_release("v1.0-rc1", 5, prerelease=True)]


def github(latest, releases, asked=None):
    """get(url) of a GitHub with these answers; an exception among them is raised."""
    def get(url, dest=None, **kw):
        path = url.removeprefix("https://api.github.com")
        if asked is not None:
            asked.append(path)
        answer = {LATEST: latest, LIST: releases}[path]
        if isinstance(answer, Exception):
            raise answer
        return json.dumps(answer).encode()
    return get


class Web(http.server.BaseHTTPRequestHandler):
    """The other end of a real download. server.answers: {path: [(status, body, how), ...]}, one for each request, the
    last one from then on. how: "whole", "cut" (closed half way) or "pieces" (the same, without a length before)."""
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        self.server.asked.append(self.path)
        left = self.server.answers.get(self.path, [(404, b"no", "whole")])
        status, body, how = left.pop(0) if len(left) > 1 else left[0]
        part = body if how == "whole" else body[:len(body) // 2]
        self.send_response(status)
        if how == "pieces":
            self.send_header("Transfer-Encoding", "chunked")
            part = b"%x\r\n" % len(body) + part
        else:
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(part)

    def log_message(self, *args):
        pass


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.tmp.name
        self.apps_dir = os.path.join(d, "apps.d")
        os.mkdir(self.apps_dir)
        ai.WORK, ai.LOG_DIR, ai.STATUS = os.path.join(d, "work"), d, os.path.join(d, "run/status")
        ai.INFO = os.path.join(d, "run/info.json")

    def write(self, app_id, app):
        path = os.path.join(self.apps_dir, app_id + ".json")
        with open(path, "w") as f:
            f.write(app if isinstance(app, str) else json.dumps(app))
        return path

    def patch(self, patcher):
        patcher.start()
        self.addCleanup(patcher.stop)

    def serve(self, answers, certificate=None):
        """A server on 127.0.0.1 that gives these answers: (server, its address); server.asked has what was asked."""
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Web)
        server.answers, server.asked = answers, []
        if certificate:
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(*certificate)
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server, f"http{'s' if certificate else ''}://127.0.0.1:{server.server_port}"

    def certificate(self):
        """(certificate, key) for 127.0.0.1 that nobody has signed. Made here: no key belongs in the repository."""
        if not shutil.which("openssl"):
            self.skipTest("no openssl")
        cert, key = os.path.join(self.tmp.name, "cert.pem"), os.path.join(self.tmp.name, "key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert,
                        "-days", "2", "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-addext", "keyUsage=critical,digitalSignature,keyCertSign"], check=True, capture_output=True)
        return cert, key

    def trust(self, cert):
        self.patch(mock.patch.dict(os.environ, SSL_CERT_FILE=cert))
        urllib.request.install_opener(None)             # the one in use has already read which certificates are good
        self.addCleanup(urllib.request.install_opener, None)


class AppsDir(Base):
    def test_the_one_in_the_image(self):
        app = ai.load_app(REAL)
        self.assertEqual((app["id"], app["repo"], app["run"]),
                         ("home-companion", "m0s4ik/home-companion", ["./install.sh", "--yes"]))

    def test_bad_files_are_left_out(self):
        self.write("example", APP)
        bad = {"no-run": dict(APP, run=[]), "abs-run": dict(APP, run=["/bin/sh", "-c", "x"]),
               "up-run": dict(APP, run=["./../x"]), "repo": dict(APP, repo="https://example.org/x"),
               "asset": dict(APP, asset="../x.tar.gz"), "http": dict(APP, url="http://example.org/"),
               "noname": dict(APP, name=""), "icon": dict(APP, icon="../x.png"), "broken": "{", "Upper": APP}
        for k, v in bad.items():
            self.write(k, v)
        self.assertEqual([a["id"] for a in ai.load_apps(self.apps_dir)], ["example"])
        for k in bad:
            with self.assertRaises(ai.Failed):
                ai.load_app(os.path.join(self.apps_dir, k + ".json"))

    def test_installed_is_a_file_that_is_not_empty(self):
        app = ai.load_app(self.write("example", dict(APP, installed=os.path.join(self.tmp.name, "VERSION"))))
        self.assertFalse(ai.is_installed(app))
        for text, want in ("", False), ("version=1.0\n", True):
            with open(app["installed"], "w") as f:
                f.write(text)
            self.assertIs(ai.is_installed(app), want)
        self.assertFalse(ai.is_installed(dict(app, installed="")))


class Release(Base):
    def release(self, names):
        return {"tag_name": "v1.0", "assets": [{"name": n, "browser_download_url": "https://example.org/dl/" + n}
                                               for n in names]}

    def test_pick(self):
        app = ai.load_app(self.write("example", APP))
        got = ai.pick_release(app, self.release(["example-1.0-arm64.tar.gz", "SHA256SUMS", "notes.txt"]))
        self.assertEqual(got, ("v1.0", "example-1.0-arm64.tar.gz", "https://example.org/dl/example-1.0-arm64.tar.gz",
                               "https://example.org/dl/SHA256SUMS"))
        for names in (["SHA256SUMS"], ["example-1.0-arm64.tar.gz"],
                      ["example-1.0-arm64.tar.gz", "example-1.1-arm64.tar.gz", "SHA256SUMS"]):
            with self.assertRaises(ai.Failed):
                ai.pick_release(app, self.release(names))
        with self.assertRaises(ai.Failed):
            ai.pick_release(app, {"message": "Not Found"})
        http = self.release(["example-1.0-arm64.tar.gz", "SHA256SUMS"])
        http["assets"][0]["browser_download_url"] = "http://example.org/x"
        with self.assertRaises(ai.Failed):
            ai.pick_release(app, http)

    def test_info_for_the_page_is_kept_for_an_hour(self):
        app = ai.load_app(self.write("example", APP))
        broken = dict(app, id="broken", repo="someone/broken")
        release = self.release(["example-1.0-arm64.tar.gz", "SHA256SUMS"])
        release["assets"][0]["size"] = 1234
        asked = []

        def get(url, timeout=0, limit=0):
            asked.append(url)
            if "broken" in url:
                raise ai.Failed("HTTP 503")
            return json.dumps(release if url.endswith("/latest") else [release]).encode()
        want = {"example": {"version": "v1.0", "size": 1234, "prerelease": None}}
        self.assertEqual(ai.release_info([app, broken], get, lambda: 1000), want)       # the broken one is left out
        self.assertEqual(ai.release_info([app], get, lambda: 1000 + ai.INFO_KEEP_S - 1), want)
        self.assertEqual(len(asked), 3)                                                 # answered from the file
        ai.release_info([app], get, lambda: 1000 + ai.INFO_KEEP_S)
        self.assertEqual(len(asked), 5)
        with open(ai.INFO, "w") as f:
            f.write("junk")
        self.assertEqual(ai.release_info([app], get, lambda: 1000), want)

    def test_info_says_what_the_wish_for_pre_releases_would_install(self):
        app = ai.load_app(self.write("example", APP))
        stable, rc = {"version": "v1.0", "size": 1000}, {"version": "v1.1-rc2", "size": 2000}
        for latest, releases, want in (
                (STABLE, [RC, *OLDER_RCS, STABLE], dict(stable, prerelease=rc)),
                (STABLE, [STABLE, *OLDER_RCS[1:]], dict(stable, prerelease=None)),
                (ai.Failed("HTTP 404"), [RC], {"version": "", "size": 0, "prerelease": rc}),
                (ai.Failed("HTTP 404"), [], None),                          # nothing to install at all
                (ai.Failed("HTTP 503"), [RC], None)):                       # as before: it is left out
            with self.subTest(want=want), contextlib.suppress(FileNotFoundError):
                self.assertEqual(ai.release_info([app], github(latest, releases)), {"example": want} if want else {})
                os.unlink(ai.INFO)

    def test_half_an_answer_is_told_but_not_kept(self):
        app = ai.load_app(self.write("example", APP))
        for broken in ai.Failed("HTTP 503"), {"message": "API rate limit exceeded"}:
            self.assertEqual(ai.release_info([app], github(STABLE, broken)), {"example": {"version": "v1.0", "size": 1000}})
            self.assertFalse(os.path.exists(ai.INFO))
        self.assertEqual(ai.release_info([app], github(STABLE, [RC]))["example"]["prerelease"]["version"], "v1.1-rc2")
        asked = []
        self.assertEqual(ai.release_info([app], github(STABLE, [], asked))["example"]["prerelease"]["version"], "v1.1-rc2")
        self.assertEqual(asked, [])                                                     # kept, the pre-release too

    def test_which_pre_release(self):
        """home-companion also publishes releases without a bundle (pictures), neither latest nor pre-release."""
        app = ai.load_app(self.write("example", APP))
        draft = a_release("v2.0-rc1", 25, prerelease=True, draft=True)
        promised = dict(draft, published_at="2026-12-25T10:00:00Z")             # a draft, whatever its date says
        no_bundle = a_release("v2.0-rc1", 25, prerelease=True, assets=["SHA256SUMS"])
        two = a_release("v2.0-rc1", 25, prerelease=True, assets=["example-a-arm64.tar.gz", "example-b-arm64.tar.gz",
                                                                 "SHA256SUMS"])
        for name, stable, releases, want in (
                ("newer", STABLE, [RC, *OLDER_RCS, STABLE], "v1.1-rc2"),
                ("in any order", STABLE, [*OLDER_RCS, STABLE, RC], "v1.1-rc2"),
                ("its stable release came out", a_release("v1.1", 21), [a_release("v1.1", 21), RC, STABLE], None),
                ("older than the stable one, but out after it", a_release("v2.0", 21),
                 [a_release("v1.2-rc1", 25, prerelease=True), a_release("v2.0", 21)], None),
                ("the stable one was mended after it", a_release("v1.0.1", 25), [a_release("v1.0.1", 25), RC], "v1.1-rc2"),
                ("rc10 after rc9", STABLE, [a_release(f"v1.1-rc{n}", day, prerelease=True) for n, day in
                                            ((9, 20), (10, 20), (8, 21))], "v1.1-rc10"),
                ("not versions", a_release("spring", 10), [a_release(tag, day, prerelease=True) for tag, day in
                                                           (("b", 12), ("c", 11), ("a", 9))], "b"),
                ("not versions, the same moment", a_release("spring", 10), [a_release("b", 10, prerelease=True)], None),
                ("one of them is no version", STABLE, [a_release("nightly", 28, prerelease=True), RC], "v1.1-rc2"),
                ("none", STABLE, [STABLE], None), ("empty", STABLE, [], None),
                ("drafts", STABLE, [draft, promised, STABLE], None),
                ("drafts and one that is out", STABLE, [draft, promised, RC, STABLE], "v1.1-rc2"),
                ("a stable one is not a pre-release", STABLE, [a_release("v0.9.1", 28), STABLE], None),
                ("no bundle yet", STABLE, [no_bundle, STABLE], None), ("two bundles", STABLE, [two, STABLE], None),
                ("no bundle yet, the one before has it", STABLE, [no_bundle, RC, *OLDER_RCS, STABLE], "v1.1-rc2"),
                ("no date", STABLE, [dict(RC, published_at=None), "junk", STABLE], None),
                ("never a stable one", None, [RC], "v1.1-rc2")):
            with self.subTest(name):
                got = ai.newer_prerelease(app, stable, github(None, releases))
                self.assertEqual(got and got["tag_name"], want)

    def test_versions_in_order(self):
        tags = ["v0.6.0-rc2", "v0.6.0-rc10", "0.6", "v0.6.1-rc1", "v0.6.1", "v0.10.0-beta.1", "v0.10.0-rc1", "v0.10.0", "v1"]
        keys = [ai.version_of({"tag_name": t}) for t in tags]
        self.assertEqual(sorted(keys), keys)
        self.assertEqual(len({str(k) for k in keys}), len(keys))
        self.assertEqual(ai.version_of({"tag_name": "v1.0"}), ai.version_of({"tag_name": "1.0.0"}))
        for tag in ("poses-v1", "nightly", "v", "", "1..2", "v" + "9" * 5000, None, 3.5j):
            self.assertIsNone(ai.version_of({"tag_name": tag}), tag)

    def test_sums(self):
        h = "a" * 64
        sums = f"{'b' * 64}  other.tar.gz\n{h.upper()} *x.tar.gz\n".encode()
        self.assertEqual(ai.expected_sha256(sums, "x.tar.gz"), h)
        with self.assertRaises(ai.Failed):
            ai.expected_sha256(sums, "y.tar.gz")

    def test_unpack_refuses_what_leaves_the_directory(self):
        d = self.tmp.name
        evil = io.BytesIO()
        with tarfile.open(fileobj=evil, mode="w:gz") as t:
            info = tarfile.TarInfo("../outside")
            info.size = 1
            t.addfile(info, io.BytesIO(b"x"))
        path = os.path.join(d, "evil.tar.gz")
        with open(path, "wb") as f:
            f.write(evil.getvalue())
        with self.assertRaises(ai.Failed):
            ai.unpack(path, os.path.join(d, "tree1"))
        self.assertFalse(os.path.exists(os.path.join(d, "outside")))
        flat = os.path.join(d, "flat.tar.gz")
        with open(flat, "wb") as f:
            f.write(bundle({"install.sh": b"#!/bin/sh\n"}, top=""))
        with self.assertRaises(ai.Failed):
            ai.unpack(flat, os.path.join(d, "tree2"))


class Download(Base):
    """fetch itself, in memory and into a file."""
    BODY = b"0123456789" * 10

    def setUp(self):
        super().setUp()
        self.file = os.path.join(self.tmp.name, "file")

    def content(self):
        with open(self.file, "rb") as f:
            return f.read()

    def test_whole(self):
        body = os.urandom(2 << 20) + b"the end"
        _, url = self.serve({"/x": [(200, body, "whole")]})
        self.assertEqual(ai.fetch(url + "/x", limit=len(body)), body)
        steps = []
        self.assertEqual(ai.fetch(url + "/x", self.file, limit=len(body), progress=steps.append), len(body))
        self.assertEqual(self.content(), body)
        self.assertEqual(steps, [1 << 20, 2 << 20, len(body)])

    def test_what_is_not_a_download(self):
        _, url = self.serve({"/cut": [(200, self.BODY, "cut")], "/pieces": [(200, self.BODY, "pieces")],
                             "/down": [(503, self.BODY, "whole")], "/big": [(200, self.BODY + b"x", "whole")]})
        for path, why in (("/cut", "cut short, 50 bytes missing"), ("/pieces", "IncompleteRead"), ("/down", "HTTP 503"),
                          ("/gone", "HTTP 404"), ("/big", "larger than expected")):
            for dest in None, self.file:
                with self.subTest(path, dest=dest), self.assertRaisesRegex(ai.Failed, why):
                    ai.fetch(url + path, dest, limit=len(self.BODY))
        with socket.create_server(("127.0.0.1", 0)) as s:
            port = s.getsockname()[1]
        with self.assertRaisesRegex(ai.Failed, "refused"):
            ai.fetch(f"http://127.0.0.1:{port}/x")

    def test_tried_again_until_it_is_whole(self):
        server, url = self.serve({"/x": [(200, self.BODY, "cut"), (503, b"", "whole"), (200, self.BODY, "pieces"),
                                         (200, self.BODY, "whole")]})
        waits = []
        ai.retrying(ai.fetch, url + "/x", self.file, sleep=waits.append)
        self.assertEqual((self.content(), waits, len(server.asked)), (self.BODY, [5, 10, 15], 4))

    def test_what_waiting_does_not_mend(self):
        server, url = self.serve({"/x": [(200, self.BODY, "whole")]})
        with self.assertRaisesRegex(ai.Failed, "HTTP 404"):
            ai.retrying(ai.fetch, url + "/gone", sleep=self.fail)
        if os.path.exists("/dev/full"):
            with self.assertRaisesRegex(ai.Failed, "No space left"):
                ai.retrying(ai.fetch, url + "/x", "/dev/full", sleep=self.fail)

    def test_only_from_who_can_prove_its_name(self):
        cert = self.certificate()
        server, url = self.serve({"/x": [(200, self.BODY, "whole")]}, cert)
        for dest in None, self.file:
            with self.assertRaisesRegex(ai.Failed, "CERTIFICATE_VERIFY_FAILED"):
                ai.fetch(url + "/x", dest)
        self.assertEqual(server.asked, [])
        self.trust(cert[0])
        self.assertEqual(ai.fetch(url + "/x"), self.BODY)         # it was the certificate, and nothing else


class Install(Base):
    def world(self, script=b"#!/bin/sh\necho installed \"$@\" > \"$MARK\"\n", sums=None, fail_first=0):
        answers = made_up_release(script, sums=sums)
        left = [fail_first]

        def get(url, dest=None, limit=0, timeout=0, progress=None):
            if left[0]:
                left[0] -= 1
                raise ai.Failed(f"{url}: temporary failure in name resolution")
            body = answers[urllib.parse.urlsplit(url).path]
            if dest is None:
                return body
            with open(dest, "wb") as f:
                f.write(body)
            progress(len(body) // 2)
            progress(len(body))
            return len(body)
        return get

    def app(self):
        return ai.load_app(self.write("example", APP))

    def test_whole_install(self):
        mark = os.path.join(self.tmp.name, "mark")
        os.environ["MARK"] = mark
        self.addCleanup(os.environ.pop, "MARK")
        steps, waits = [], []
        version = ai.install(self.app(), lambda step, percent=None, seconds=None: steps.append((step, percent)),
                             get=self.world(fail_first=2), sleep=waits.append)
        self.assertEqual(version, "v1.0")
        with open(mark) as f:
            self.assertEqual(f.read(), "installed --yes\n")
        half = steps[2][1]
        self.assertIn(half, (49, 50))                                 # a bundle of so many bytes, even or odd
        self.assertEqual(steps, [("looking for the latest release", None), ("downloading v1.0", 0),
                                 ("downloading v1.0", half), ("downloading v1.0", 100), ("checking sha256", None),
                                 ("unpacking v1.0", None), ("installing v1.0, a few minutes", None)])
        self.assertEqual(waits, [5, 10])
        self.assertFalse(os.path.exists(ai.WORK + "/example"))

    def chosen(self, latest, releases, prerelease, asked=None):
        """The version that install() takes from such a GitHub, stopped where the download would begin."""
        said = []

        def get(url, dest=None, **kw):
            if dest is not None:
                raise ai.Failed("HTTP 404, " + url)
            return github(latest, releases, asked)(url)
        with self.assertRaises(ai.Failed) as e:
            ai.install(dict(self.app(), prerelease=prerelease), lambda step, *_: said.append(step), get=get,
                       sleep=lambda s: None)
        return said[1].removeprefix("downloading ") if len(said) > 1 else str(e.exception)

    def test_pre_releases_only_when_asked_for(self):
        asked = []
        self.assertEqual(self.chosen(STABLE, [RC, STABLE], False, asked), "v1.0")
        self.assertEqual(asked, [LATEST])                                       # the list is not even looked at
        self.assertEqual(self.chosen(STABLE, [RC, STABLE], True), "v1.1-rc2")
        self.assertEqual(self.chosen(STABLE, [STABLE, *OLDER_RCS[1:]], True), "v1.0")
        self.assertEqual(self.chosen(ai.Failed("HTTP 404"), [RC], True), "v1.1-rc2")
        self.assertIn("HTTP 404", self.chosen(ai.Failed("HTTP 404"), [RC], False))
        self.assertIn("no release", self.chosen(ai.Failed("HTTP 404"), [], True))

    def test_github_that_does_not_answer_is_a_failure_with_the_wish_too(self):
        """Not the stable release in silence: the person asked for something else, and can retry."""
        asked = []
        self.assertIn("HTTP 503", self.chosen(ai.Failed("HTTP 503"), [RC], True, asked))
        self.assertEqual(asked, [LATEST] * ai.TRIES)
        asked.clear()
        self.assertIn("HTTP 503", self.chosen(STABLE, ai.Failed("HTTP 503"), True, asked))
        self.assertEqual(asked, [LATEST] + [LIST] * ai.TRIES)
        self.assertIn("no list of releases", self.chosen(STABLE, {"message": "?"}, True))

    def test_the_wish_in_the_request(self):
        got = []
        failures = ai.install_all(["example prerelease", "example", "example latest", "gone prerelease"], [self.app()],
                                  lambda app, status: got.append(app.get("prerelease", False)))
        self.assertEqual(got, [True, False])
        self.assertEqual(failures, [("example", "unknown request: latest"), ("gone", "not an application of this image")])

    def test_wrong_checksum_runs_nothing(self):
        ran = []
        with self.assertRaises(ai.Failed) as e:
            ai.install(self.app(), get=self.world(sums=f"{'0' * 64}  example-1.0-arm64.tar.gz\n".encode()),
                       run=lambda *a, **k: ran.append(a))
        self.assertIn("SHA-256", str(e.exception))
        self.assertEqual(ran, [])
        self.assertFalse(os.path.exists(ai.WORK + "/example"))

    def test_failing_installer(self):
        with self.assertRaises(ai.Failed) as e:
            ai.install(self.app(), get=self.world(script=b"#!/bin/sh\necho no luck\nexit 3\n"))
        self.assertIn("ended with 3", str(e.exception))
        with open(os.path.join(self.tmp.name, "thinksmart-app-install-example.log")) as f:
            self.assertEqual(f.read(), "no luck\n")
        self.assertFalse(os.path.exists(ai.WORK + "/example"))

    def test_the_reason_is_the_installer_s_own(self):
        """It was only in the log: on the page there was its name."""
        script = b"#!/bin/sh\necho '==> checks'\necho 'ERROR: it needs a GPU' >&2\nexit 1\n"
        with self.assertRaises(ai.Failed) as e:
            ai.install(self.app(), get=self.world(script=script))
        self.assertEqual(str(e.exception), "its installer ended with 1: it needs a GPU - see "
                         + os.path.join(self.tmp.name, "thinksmart-app-install-example.log"))

    def test_a_download_that_begins_again(self):
        """Its bar begins again too. And there is none when GitHub does not tell the size."""
        steps = []
        quiet = b"#!/bin/sh\n"
        world, broken = self.world(script=quiet), [True]

        def get(url, dest=None, progress=None, **kw):
            if dest and broken.pop():
                broken.append(False)
                progress(1)
                progress(10 ** 9)
                raise ai.Failed("cut short")
            return world(url, dest, progress=progress, **kw)
        ai.install(self.app(), lambda *a: steps.append(a), get=get, sleep=lambda s: None)
        self.assertEqual([s[1] // 60 for s in steps if s[0] == "downloading v1.0"], [0, 1, 0, 1])
        steps.clear()
        with mock.patch.object(ai, "bundle_size", lambda *a: 0):
            ai.install(self.app(), lambda *a: steps.append(a), get=self.world(script=quiet))
        self.assertEqual([s[1] for s in steps if s[0] == "downloading v1.0"], [None])

    def test_what_the_installer_is_doing_and_for_how_long(self):
        """The bar went from 87 to 93% in two minutes and a half, and looked like one that had stopped."""
        shown, lines = [], []
        script = (b"#!/bin/sh\nsleep 0.4\necho '==> packages'\necho noise\nsleep 1.2\n"
                  b"printf '==> voice \\033[1m models\\n'\necho '    it: a file'\nsleep 0.6\n")
        with mock.patch.object(ai.Follow.__init__, "__defaults__", (0.1,)), \
                mock.patch.object(ai, "write_status", lambda **kw: shown.append((kw["step"], kw["percent"]))), \
                mock.patch.object(ai, "log", lines.append):
            ai.install_all(["example"], [self.app()], lambda *a: ai.install(*a, get=self.world(script=script)))
        shown = [x for x in shown if x[0].startswith("installing")]
        self.assertEqual({p for _, p in shown}, {None})
        said = [s.removeprefix("installing v1.0, a few minutes") for s, _ in shown]
        self.assertEqual(said[:2], ["", " (0:00)"])
        self.assertIn(" (0:00): packages", said)
        self.assertIn(" (0:01): packages", said)                      # it moves, while the installer says nothing new
        self.assertRegex(said[-1], r"^ \(0:0[12]\): voice \S* ?models$")
        lines = [x for x in lines if "installing" in x]
        self.assertEqual(len(lines), 3)                               # in the journal each thing once, without the time
        self.assertTrue(lines[1].endswith(": packages"), lines)
        self.assertEqual(threading.active_count(), 1)

    def test_on_the_disk_before_it_says_installed(self):
        """Who reads "installed" unplugs the device and takes it to its place."""
        order = []

        def installer(*args, **kw):
            order.append("installer")
            return subprocess.CompletedProcess(args, 0)
        with mock.patch.object(os, "sync", lambda: order.append("sync")), mock.patch.object(ai, "log", order.append):
            ai.install(self.app(), get=self.world(), run=installer)
        self.assertEqual(order[-3:], ["installer", "sync", "thinksmart-app-install: Example v1.0 installed"])

    def test_a_disk_that_does_not_take_it_is_a_reason_too(self):
        ai.WORK = "/dev/null/work"
        failures = ai.install_all(["example"], [self.app()], lambda *a: ai.install(*a, get=self.world()))
        self.assertIn("Not a directory", failures[0][1])
        with open(ai.STATUS) as f:
            self.assertTrue(json.load(f)["done"])

    def test_install_all_writes_the_status(self):
        app = self.app()
        done = []

        def do(a, status):
            status("downloading", 7)
            with open(ai.STATUS) as f:
                done.append(json.load(f))
            if a["id"] == "bad":
                raise ai.Failed("HTTP 503")
            return "v1.0"
        failures = ai.install_all(["example", "bad", "unknown"], [app, dict(app, id="bad", name="Bad")], do)
        self.assertEqual(done[0], {"done": False, "app": "Example", "step": "downloading", "percent": 7, "failures": [],
                                   "installed": []})
        self.assertEqual(failures, [("Bad", "HTTP 503"), ("unknown", "not an application of this image")])
        with open(ai.STATUS) as f:
            self.assertEqual(json.load(f), {"done": True, "app": "", "step": "", "percent": None,
                                            "installed": [["Example", "v1.0"]],
                                            "failures": [["Bad", "HTTP 503"], ["unknown", "not an application of this image"]]})

    def test_usage(self):
        r = subprocess.run([sys.executable, "-B", SCRIPT], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        self.assertIn("apps.d", r.stderr)


class Run(Base):
    """The program as the service and a person start it."""

    def setUp(self):
        super().setUp()
        d = self.tmp.name
        self.patch(mock.patch.multiple(ai, REQUEST=os.path.join(d, "request"), LOCK=os.path.join(d, "lock"),
                                       APPS_DIR=self.apps_dir))
        self.patch(mock.patch.object(os, "geteuid", lambda: 0))

    def ask(self, *ids):
        with open(ai.REQUEST, "w") as f:
            f.writelines(i + "\n" for i in ids)

    def test_the_same_files_everywhere(self):
        """What the setup writes and reads, what the unit waits for, what a start after a power cut removes."""
        for path, line in (("usr/local/sbin/thinksmart-setup", f'APPS_REQUEST = "{REQUEST}"'),
                           ("usr/local/sbin/thinksmart-setup", f'APPS_STATUS = "{STATUS}"'),
                           ("etc/systemd/system/thinksmart-app-install.service", f"ConditionPathExists={REQUEST}"),
                           ("etc/tmpfiles.d/thinksmart-app-install.conf", f"R! {WORK}")):
            with open(os.path.join(ROOT, "image/rootfs", path)) as f:
                self.assertIn(line, f.read().splitlines())

    def test_what_was_asked_and_only_once(self):
        asked, failures = [], []
        with mock.patch.object(ai, "install_all", lambda ids: asked.append(ids) or failures):
            self.ask("example", "other")
            self.assertEqual(ai.main(["", "run"]), 0)
            self.assertFalse(os.path.exists(ai.REQUEST))
            failures.append(("Example", "HTTP 503"))
            self.ask("example")
            self.assertEqual(ai.main(["", "run"]), 1)
            self.assertFalse(os.path.exists(ai.REQUEST))          # a failure does not come back at every start
            self.assertEqual(ai.main(["", "install", "by-hand"]), 1)
            self.ask("example prerelease")
            ai.main(["", "run"])
            ai.main(["", "install", "by-hand", "--prerelease"])
            ai.main(["", "install", "--prerelease", "by-hand"])
            self.assertEqual(asked[3:], [["example prerelease"]] + [["by-hand prerelease"]] * 2)
            with contextlib.redirect_stderr(io.StringIO()):
                for wrong in (["install"], ["install", "--prerelease"], ["install", "a", "b"], ["install", "a", "--x"],
                              ["install", "a prerelease"]):
                    self.assertEqual(ai.main(["", *wrong]), 2, wrong)
        self.assertEqual(asked[:3], [["example", "other"], ["example"], ["by-hand"]])
        self.assertEqual(len(asked), 6)

    def test_whole_run_over_https(self):
        mark = os.path.join(self.tmp.name, "mark")
        self.write("example", dict(APP, installed=mark))
        cert, answers = self.certificate(), {}
        server, url = self.serve(answers, cert)
        self.trust(cert[0])
        self.patch(mock.patch.object(ai, "API", url + "/repos/{repo}/releases/latest"))
        script = f"#!/bin/sh\necho \"$@\" >> '{mark}'\n".encode()
        for path, body in made_up_release(script, url).items():
            answers[path] = [(200, body, "whole")]
        self.ask("example")
        self.assertEqual(ai.main(["", "run"]), 0)
        with open(mark) as f:
            self.assertEqual(f.read(), "--yes\n")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ai.main(["", "list"])
        self.assertEqual(out.getvalue(), "example\tinstalled\tExample: An example\n")
        self.assertEqual(len(server.asked), 3)
        # the same bundle as a pre-release, newer than a stable release that has none
        rc = dict(json.loads(answers[LATEST][0][1]), tag_name="v1.1-rc1", prerelease=True, draft=False,
                  published_at=RC["published_at"])
        answers[LATEST] = [(200, json.dumps(STABLE).encode(), "whole")]
        answers[LIST] = [(200, json.dumps([rc, STABLE]).encode(), "whole")]
        self.patch(mock.patch.object(ai, "API_LIST", url + "/repos/{repo}/releases?per_page=30"))
        server.asked.clear()
        self.ask("example prerelease")
        self.assertEqual(ai.main(["", "run"]), 0)
        self.assertEqual(server.asked[:2], [LATEST, LIST])
        with open(mark) as f:
            self.assertEqual(f.read(), "--yes\n--yes\n")
        answers.clear()                                           # and when GitHub has no such release
        self.ask("example")
        self.assertEqual(ai.main(["", "run"]), 1)
        with open(ai.STATUS) as f:
            status = json.load(f)
        self.assertEqual((status["done"], status["installed"]), (True, []))
        self.assertIn("HTTP 404", status["failures"][0][1])

    def test_one_at_a_time(self):
        """By hand while the setup installs: the second one stops there and leaves the first one's files alone."""
        started, end, asked = threading.Event(), threading.Event(), []

        def install_all(ids):
            asked.append(ids)
            if ids == ["first"]:
                started.set()
                end.wait(30)
            return []
        self.patch(mock.patch.object(ai, "install_all", install_all))
        first = threading.Thread(target=ai.main, args=(["", "install", "first"],))
        self.addCleanup(first.join)
        self.addCleanup(end.set)
        first.start()
        self.assertTrue(started.wait(30))
        self.ask("second")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(ai.main(["", "run"]), 1)
        self.assertEqual(err.getvalue(), "another installation is running\n")
        self.assertEqual(asked, [["first"]])
        self.assertEqual(stat.S_IMODE(os.stat(ai.LOCK).st_mode), 0o600)       # nobody else can hold it
        end.set()
        first.join()
        self.assertEqual(ai.main(["", "run"]), 0)
        self.assertEqual(asked, [["first"], ["second"]])


if __name__ == "__main__":
    unittest.main()
