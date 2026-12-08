#!/usr/bin/env python3
"""Cliente de linha de comando para testar o Remote Control sem o celular.

Exemplos:
  python rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... status
  python rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... cmd "abre o claude"
  python rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... action lock
  python rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... screen tela.jpg
"""
import argparse
import hashlib
import hmac
import json
import secrets
import sys
import time
import urllib.error
import urllib.request


def normalize_key(key: str) -> str:
    return "".join(c for c in key if c not in "- \t").upper()


class Client:
    def __init__(self, host: str, port: int, key: str):
        self.base = f"http://{host}:{port}"
        self.key = normalize_key(key).encode()
        self.offset = 0

    def sync_clock(self):
        with urllib.request.urlopen(self.base + "/api/ping", timeout=5) as r:
            server_time = json.load(r)["server_time"]
        self.offset = server_time - int(time.time())

    def request(self, method: str, path: str, body=None, query: str = "", raw: bool = False):
        data = b"" if body is None else json.dumps(body).encode()
        ts = str(int(time.time()) + self.offset)
        nonce = secrets.token_hex(16)
        canonical = "\n".join([method, path, ts, nonce, hashlib.sha256(data).hexdigest()])
        sig = hmac.new(self.key, canonical.encode(), hashlib.sha256).hexdigest()
        # A assinatura cobre só o caminho; a query (?max=...) vai fora dela.
        req = urllib.request.Request(self.base + path + query, data=data if method == "POST" else None, method=method)
        req.add_header("X-RC-Time", ts)
        req.add_header("X-RC-Nonce", nonce)
        req.add_header("X-RC-Signature", sig)
        if method == "POST":
            req.add_header("Content-Type", "application/json")
        try:
            with urllib.request.urlopen(req, timeout=40) as r:
                return r.status, (r.read() if raw else json.load(r))
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read() or b"{}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", required=True)
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--key", required=True)
    sub = p.add_subparsers(dest="what", required=True)
    sub.add_parser("status")
    sub.add_parser("processes")
    sub.add_parser("events")
    c = sub.add_parser("cmd")
    c.add_argument("text")
    a = sub.add_parser("action")
    a.add_argument("action")
    a.add_argument("target", nargs="?", default="")
    a.add_argument("--force", action="store_true")
    sc = sub.add_parser("screen", help="salva uma foto da tela do PC")
    sc.add_argument("out", nargs="?", default="tela.jpg")
    sc.add_argument("--max", type=int, default=1600, help="largura máxima")
    args = p.parse_args()

    cl = Client(args.host, args.port, args.key)
    cl.sync_clock()
    if args.what in ("status", "processes", "events"):
        code, body = cl.request("GET", "/api/" + args.what)
    elif args.what == "screen":
        code, body = cl.request("GET", "/api/screen", query=f"?max={args.max}", raw=True)
        if code == 200:
            with open(args.out, "wb") as f:
                f.write(body)
            print(f"{args.out}: {len(body)} bytes")
            sys.exit(0)
    elif args.what == "cmd":
        code, body = cl.request("POST", "/api/command", {"text": args.text})
    else:
        code, body = cl.request("POST", "/api/action",
                                {"action": args.action, "target": args.target, "force": args.force})
    print(json.dumps(body, indent=2, ensure_ascii=False))
    sys.exit(0 if code == 200 else 1)


if __name__ == "__main__":
    main()
