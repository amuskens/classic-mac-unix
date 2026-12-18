"""Install Git in a disposable 20 MiB guest and exercise local and HTTPS remotes."""
from functools import partial
from http.server import BaseHTTPRequestHandler, SimpleHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shlex
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk


class GitServer(BaseHTTPRequestHandler):
    def do_GET(self):
        target = urlsplit(self.path)
        if target.path not in ("/project/info/refs", "/project/git-upload-pack"):
            self.send_error(404)
            return
        size = int(self.headers.get("Content-Length", 0))
        env = dict(host_env, GIT_PROJECT_ROOT=str(work), GIT_HTTP_EXPORT_ALL="1",
                   REQUEST_METHOD=self.command, PATH_INFO=target.path, QUERY_STRING=target.query,
                   CONTENT_TYPE=self.headers.get("Content-Type", ""), CONTENT_LENGTH=str(size),
                   HTTP_GIT_PROTOCOL=self.headers.get("Git-Protocol", ""))
        data = subprocess.run(["git", "http-backend"], env=env, input=self.rfile.read(size),
                              stdout=subprocess.PIPE, check=True).stdout
        headers, body = data.split(b"\r\n\r\n", 1)
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        for header in headers.decode().splitlines():
            self.send_header(*header.split(": ", 1))
        self.end_headers()
        self.wfile.write(body)

    do_POST = do_GET


def commit(message):
    (work / "project/readme").write_text(message + "\n")
    for args in (["add", "readme"], ["commit", "-qm", message]):
        subprocess.run(["git", *args], cwd=work / "project", env=host_env, check=True)


def guest(command, expected):
    cmd = "cd || exit 1; export PATH=$PATH:$HOME/.local/bin GIT_PAGER=cat; " + command
    result = desk.sh("su mac -c " + shlex.quote(cmd), timeout=180)
    desk.note(result[-600:])
    assert expected in result, (command, result[-600:])


out = Path("out/iicx/git")
out.mkdir(parents=True, exist_ok=True)
root = str(out / "root.img")
subprocess.run(["scripts/snow/make-rootfs-disk.sh", root, "96"], check=True)
with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    host_env = dict(PATH=os.environ["PATH"], HOME=tmp, GIT_CONFIG_NOSYSTEM="1",
                    GIT_AUTHOR_NAME="Fixture", GIT_COMMITTER_NAME="Fixture",
                    GIT_AUTHOR_EMAIL="test@example.invalid", GIT_COMMITTER_EMAIL="test@example.invalid")
    subprocess.run(["git", "init", "-qb", "main", "project"], cwd=work, env=host_env, check=True)
    commit("first")
    public = work / "public"
    public.mkdir()
    for name in ("git", "git-remote-https"):
        shutil.copyfile(Path("out/apps") / name, public / name)
    cert, key = public / "test.pem", work / "key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
                    "-subj", "/CN=10.0.2.2", "-addext", "subjectAltName=IP:10.0.2.2",
                    "-keyout", key, "-out", cert], check=True, stderr=subprocess.DEVNULL)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(cert, key)
    apps = ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=public))
    remote = ThreadingHTTPServer(("127.0.0.1", 0), GitServer)
    remote.socket = tls.wrap_socket(remote.socket, server_side=True)
    for server in (apps, remote):
        threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://10.0.2.2:{apps.server_port}"
    origin = f"https://10.0.2.2:{remote.server_port}/project"
    desk = Desk(str(out), [root], ram=20, geometry="640x480x8", initrd=None,
                append="root=/dev/sda rootfstype=ext2 ro rootwait init=/init desktop rootshell")
    try:
        assert desk.wait_for(lambda: "rcS: done" in desk.log_text(), 90, 1)
        desk.serial().sendall(b"\n")
        time.sleep(2)
        for name in ("git", "git-remote-https"):
            guest(f"COPLAND_REPO={url} copland-app install {name} 2>&1 | tail -4", f"Installed /home/mac/.local/bin/{name}")
        guest("git --version; git --exec-path; date", "2.56.1")
        guest("git init -b main demo && cd demo && echo hello >hello && git add hello && "
              "git -c user.name=Tester -c user.email=test@example.invalid commit -m initial", "initial")
        guest("git clone demo copy && git -C copy fsck && cat copy/hello", "hello")
        guest("git init --bare backup.git && git -C demo push ../backup.git main && "
              "git --git-dir=backup.git show main:hello", "hello")
        guest(f"git ls-remote {origin} 2>&1", "not correctly signed")
        guest(f"wget -q {url}/test.pem && GIT_SSL_CAINFO=$HOME/test.pem git clone {origin} web && cat web/readme", "first")
        commit("second")
        guest("GIT_SSL_CAINFO=$HOME/test.pem git -C web fetch && git -C web show origin/main:readme", "second")
        desk.key("meta_l-shift-h")
        desk.key("meta_l-shift-t", 2)
        for command in ("cd demo", "git --version", "git status", "git --no-pager log --oneline -1"):
            desk.type(command)
            desk.key("ret", 1)
        desk.screen("git")
    finally:
        desk.finish()
        for server in (remote, apps):
            server.shutdown()
            server.server_close()
