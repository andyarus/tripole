"""Black-box checks of the localhost HTTP service without a simulator."""
from contextlib import contextmanager
from http.client import HTTPConnection, HTTPResponse
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading


ROOT = Path(__file__).resolve().parents[2]
HOST = "127.0.0.1"
BASE = "/api/v1"


def check(value, context):
    if not value:
        raise AssertionError(context)


@contextmanager
def service(binary):
    with tempfile.TemporaryDirectory() as directory:
        command = [str(Path(binary).resolve()), "--port", "0", "--device-port", "0",
                   "--db", str(Path(directory) / "lab.sqlite"), "--seed",
                   "--vectors", str(ROOT / "vectors")]
        with subprocess.Popen(command, stdout=subprocess.PIPE) as process:
            timer = threading.Timer(15, process.kill)
            timer.start()
            try:
                info = process.stdout.readline().split()
                timer.cancel()
                check(len(info) == 2 and info[0] == b"READY", info)
                yield int(info[1])
                check(process.poll() is None, "service exited early")
            finally:
                timer.cancel()
                process.kill()


def exercise(port):
    def request(route, expected=200, body=None, mime="application/json"):
        conn = HTTPConnection(HOST, port, timeout=10)
        try:
            headers = {}
            if body is not None:
                headers["Content-Type"] = mime
                if not isinstance(body, bytes):
                    body = json.dumps(body, ensure_ascii=False).encode()
            conn.request("GET" if body is None else "POST", BASE + route, body, headers)
            reply = conn.getresponse()
            data = reply.read()
            check(reply.status == expected, (route, expected, reply.status, data[:300]))
            check(int(reply.getheader("Content-Length")) == len(data), "byte length")
            check(reply.getheader("Connection") == "close", "one reply per connection")
            check(reply.getheader("Access-Control-Allow-Origin") is None, "unexpected CORS")
            content_type = reply.getheader("Content-Type")
            if route == "/export?format=csv" and expected == 200:
                check(content_type.startswith("text/csv"), content_type)
                return data.decode("utf-8-sig")
            check(content_type.startswith("application/json"), content_type)
            result = json.loads(data.decode("utf-8"))
            if expected >= 400:
                check(set(result) == {"error"} and result["error"], result)
            return result
        finally:
            conn.close()

    check(request("/health") == {"status": "ok", "version": "0.4.0"}, "health")
    assets = request("/assets")["items"]
    plans = request("/plans")["items"]
    check(assets[0]["serial"] == "ВВ-110-027" and plans[0]["operation"] == "open", "seed")
    page = request("/runs?asset_id=1&limit=2")
    latest, previous = page["items"]
    check(page["total"] >= 4 and latest["exceeded"] and not previous["exceeded"], page)
    check(request("/runs?asset_id=1&limit=1&offset=1")["items"] == [previous], "offset")
    check(request("/runs?offset=2147483647")["items"] == [], "empty page")
    path = "/runs/" + str(latest["id"])
    check(request(path) == latest, "run by id")
    check(latest["report"]["result"]["spread_us"] == 6400, latest)

    wave = request(path + "/wave")
    check(wave["scenario"] == latest["scenario"], "wrong waveform")
    check(wave["count"] == 1_000_000 and wave["unit"] == "A", wave["unit"])
    check(len(wave["min"]) == len(wave["max"]) == wave["bins"] == 1000, "bins")
    check(all(0 <= a <= b < 16 for a, b in zip(wave["min"], wave["max"])), "range")
    point = request(path + "/wave?start=999999&end=1000000&bins=1")
    check(point["min"] == point["max"] and len(point["min"]) == 1, "last sample")
    for query in ("bins=0", "bins=4097", "end=1000001", "start=1&end=1&bins=1",
                  "start=999999", "start=2&end=3&bins=2", "start=-1"):
        request(path + "/wave?" + query, 400)
    for query in ("limit=0", "limit=201", "offset=-1", "limit=3&limit=4", "offset=3.2",
                  "id=1", "limit=%31", "limit=+2", "asset_id=0", "asset_id=2147483648"):
        request("/runs?" + query, 400)
    request("/runs/0", 400)
    request("/runs/2147483647", 404)
    request("/runs/1/unknown", 404)
    request("/health?debug=true", 400)
    request("/unknown", 404)

    total = request("/runs")["total"]
    run = {"asset_id": 1, "plan_id": 1, "scenario": "O02"}
    request("/runs", 503, run)
    for update in ({"asset_id": 1.5}, {"asset_id": "1"}, {"plan_id": True},
                   {"scenario": "O03"}, {"scenario": "G01"}, {"source": "demo"}):
        request("/runs", 400, {**run, **update})
    request("/runs", 404, {**run, "asset_id": 2147483647})
    check(request("/runs")["total"] == total, "failed requests must leave no runs")

    asset = {"name": 'Объект "А": № 8', "serial": "А-008", "site": "Стенд № 1"}
    plan = {"name": "Проверка", "operation": "close", "spread_us": 1, "bounce_us": 1000000}
    request("/assets", 400, asset, "text/plain")
    request("/assets?mode=add", 400, asset)
    request("/assets", 400, {**asset, "id": 42})
    request("/plans", 400, {**plan, "bounce_us": 1000001})
    request("/plans", 400, {**plan, "spread_us": 0})
    for body in (b"[]", b"{", b'{"name":"Y","name":"X","serial":"100","site":"Z"}',
                 b'{"name":"\\q","serial":"101","site":"Y"}', b'{"name":"\xff"}'):
        request("/assets", 400, body)
    created = request("/assets", 201, asset, "application/json; charset=UTF-8")
    request("/assets", 409, asset)
    saved = request("/plans", 201, plan)
    check(request("/assets")["items"] == assets + [created], "asset writes")
    check(request("/plans")["items"] == plans + [saved], "plan writes")
    request("/export", 400)
    request("/export?format=xml", 400)
    archive = request("/export?format=json")
    check(archive["assets"][-1] == created and len(archive["runs"]) == total, "export")
    csv = request("/export?format=csv")
    check("А-008" in csv, "UTF-8 export")
    request("/import", 400, {"format": "csv", "data": "not a CSV archive"})
    # Duplicate keys at either level must not silently override earlier values.
    empty = '{"schema":"tripole-lab/1","assets":[],"plans":[],"runs":[]}'
    repeated = '{"assets":[{}],' + empty[1:]
    request("/import", 400, {"format": "json", "data": repeated})
    request("/import", 409, {"format": "csv", "data": csv})
    check(request("/export?format=json") == archive, "failed import modified the database")
    # An envelope larger than the socket read buffer is received in parts.
    split = request("/import", 201, {"format": "json", "data": " " * 70000 + empty})
    check(split == {"imported": 0}, split)


def framing(port):
    def send(headers, status, method="GET", host=HOST, partial=False):
        with socket.create_connection((HOST, port), timeout=10) as conn:
            head = f"{method} {BASE}/health HTTP/1.1\r\nHost: {host}\r\n"
            conn.sendall((head + headers + ("" if partial else "\r\n")).encode("ascii"))
            with HTTPResponse(conn) as reply:
                reply.begin()
                data = json.loads(reply.read())
                check(reply.status == status, (reply.status, status, data))
                if status != 200:
                    check(data.get("error"), data)

    send("Origin: null\r\n", 200)
    send("Origin: https://example.invalid\r\n", 400)
    send("Sec-Fetch-Site: cross-site\r\n", 400)
    send("", 400, host="example.invalid")
    send("Host: 127.0.0.1\r\n", 400)
    send("Transfer-Encoding: chunked\r\n", 400)
    send("Content-Length: 0\r\ncontent-length: 0\r\n", 400)
    send("Content-Length: 1\r\n", 400)
    send("Content-Length: 8388609\r\nContent-Type: application/json\r\n", 413, "POST")
    send("X-Test: " + "x" * 16384 + "\r\n", 413)
    send("X-Incomplete:", 408, partial=True)


if __name__ == "__main__":
    with service(sys.argv[1]) as active_port:
        exercise(active_port)
        framing(active_port)
    print("HTTP API and framing checks passed")
