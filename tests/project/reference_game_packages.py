"""Exercise a portable two-role game through the actual export and player executables."""
import io
import json
import queue
import re
import subprocess
import sys
import tempfile
import threading
import uuid
import zipfile
from contextlib import contextmanager
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import ProxyHandler, Request, build_opener

ROOT = Path(__file__).resolve().parents[2]
HTTP = build_opener(ProxyHandler({}))
PROPOSAL = {
    "kind": "blueprint", "title": "双站校时", "summary": "两座观测站分别校准时钟。",
    "missing": [], "links": [], "fields": [{"name": "读数", "unit": "秒"}],
    "entities": [{"name": "东站", "values": [0]}, {"name": "西站", "values": [0]}],
    "laws": [{"name": "校时", "trigger": "action", "entity": 1, "selector": "actor",
              "field": 1, "op": "add", "amount": 1, "period": 0, "source": 0,
              "threshold": 0, "otherwise": 0}],
    "gameplay": {"objective": "两座钟都前进一秒。", "roles": [
        {"id": "east", "title": "东站", "actor_id": 1, "shared": False,
         "player_allowed": True, "agent_allowed": False, "rule_ids": [2]},
        {"id": "west", "title": "西站", "actor_id": 2, "shared": False,
         "player_allowed": False, "agent_allowed": True, "rule_ids": [2]},
    ]},
}


def call(origin, path, data=None, credential=None, expected=200):
    headers = {"Content-Type": "application/json"}
    if path == "/mcp":
        headers.update({"Mcp-Protocol-Version": data["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"],
                        "Accept": "application/json"})
    if credential:
        headers["Authorization"] = "Bearer " + credential
    payload = None if data is None else json.dumps(data).encode()
    try:
        reply = HTTP.open(Request(origin + path, data=payload, headers=headers), timeout=40)
    except HTTPError as error:
        reply = error
    with reply:
        if reply.status != expected:
            detail = json.load(reply) if reply.headers.get_content_type() == "application/json" else {}
            raise AssertionError((path, reply.status, detail.get("code"), detail.get("error")))
        return reply.read() if reply.headers.get_content_type() == "application/octet-stream" else json.load(reply)


def rpc(url, credential, name, expected=200, **arguments):
    protocol = "2026-07-28"
    meta = {"io.modelcontextprotocol/protocolVersion": protocol,
            "io.modelcontextprotocol/clientCapabilities": {}}
    params = {"name": "worldloom_" + name, "arguments": arguments, "_meta": meta}
    packet = {"jsonrpc": "2.0", "id": uuid.uuid4().hex, "method": "tools/call", "params": params}
    result = call(url, "/mcp", packet, credential)["result"]
    body = result["structuredContent"]
    status = body.get("status", 400) if result.get("isError") else 200
    if status != expected:
        raise AssertionError((name, status, body.get("code"), body.get("error")))
    return body


@contextmanager
def export_game(url, author, mode, inputs):
    ticket = rpc(url, author, "authoring_delivery", op="open", target=mode,
                 request_id=uuid.uuid4().hex, **inputs)
    transfer = ticket["transfer_id"]
    try:
        with io.BytesIO() as output:
            offset = 0
            while offset < int(ticket["size"]):
                chunk = call(url, "/api/v1/authoring/export-game",
                             {"op": "read", "transfer_id": transfer, "offset": offset}, author)
                if not chunk:
                    raise EOFError("Incomplete game download")
                output.write(chunk)
                offset += len(chunk)
            output.seek(0)
            yield output.getvalue()
    finally:
        rpc(url, author, "authoring_delivery", op="close", transfer_id=transfer)


@contextmanager
def launch(exe, cwd, args, studio=False):
    private = tempfile.TemporaryDirectory() if studio else None
    if private:
        access = Path(private.name) / "author.json"
        args = [*args, "--bootstrap-token-file", str(access)]
    process = subprocess.Popen([str(exe), "--port", "0", *args], cwd=cwd, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    lines = queue.Queue()

    def drain():
        for line in process.stdout:
            lines.put(line.decode("utf8", "replace"))
        lines.put(None)

    reader = threading.Thread(target=drain, daemon=True)
    reader.start()
    try:
        origin = author = None
        while not origin or (studio and not author):
            line = lines.get(timeout=45)
            assert line is not None, "Application exited during startup"
            if match := re.search(r"listening on (http://127\.0\.0\.1:\d+)", line):
                origin = match[1]
            if studio and origin:
                author = json.loads(access.read_text(encoding="utf-8"))["author_token"]
        yield origin, author, process
    finally:
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=25)
        reader.join(timeout=5)
        process.stdout.close()
        if private:
            private.cleanup()


def play(exe, folder, mode, resume):
    with launch(exe, folder, ["--no-browser", "--data-dir", str(folder / "progress")]) as (url, _, process):
        game = call(url, "/api/v1/game")
        assert game["mode"] == mode and game["title"] == PROPOSAL["title"]
        call(url, "/api/v1/authoring/projects", expected=404)
        call(url, "/api/v1/auth/session", {"role": "author", "username": "Studio"}, expected=403)
        player = call(url, "/api/v1/auth/session", {"role": "player", "username": "报时员"})["token"]

        def command(op, agent=False, **params):
            action = dict(world_key=game["world_key"], op=op, **params)
            if not agent:
                return call(url, "/api/v1/play/blueprint", action, player)
            return rpc(url, player, "play_agent", **action)

        if not resume:
            assert command("status")["player"] is None
            joined = command("join", role_id="east")
            command("join", agent=True, role_id="west")
            east = command("act", rule_id="2", expected_revision=joined["revision"])
            assert [e["fields"]["读数"] for e in east["entities"]] == [1, 0]
            command("act", agent=True, rule_id="2", expected_revision=east["revision"])
        view = command("status")
        assert view["player"]["role_id"] == "east" and view["companion"]["role_id"] == "west"
        assert not view["takeover"] and [e["fields"]["读数"] for e in view["entities"]] == [1, 1]
        assert call(url, "/api/v1/game/save", {}, player)["saved"]
        if mode == "desktop":
            assert call(url, "/api/v1/game/quit", {}, player)["saved"]
            assert process.wait(timeout=25) == 0
        else:
            call(url, "/api/v1/game/quit", {}, player, 404)


def check(host):
    with launch(host, ROOT, ["--manual-world-clock"], studio=True) as (url, author, _):
        preview = rpc(url, author, "authoring_compose", op="preview", proposal=PROPOSAL)
        source = {key: preview[key] for key in ("proposal", "preview_id", "steps")}
        record = rpc(url, author, "authoring_compose", op="save", intent="private-author-intent",
                     request_id=uuid.uuid4().hex, **source)
        ref = record["draft"]["draft"]
        saved = {"draft_id": ref["resource"]["id"], "expected_revision": str(ref["revision"])}
        for mode, inputs in (("desktop", source), ("web", saved)):
            with export_game(url, author, mode, inputs) as blob:
                assert author.encode() not in blob and b"private-author-intent" not in blob
                with tempfile.TemporaryDirectory() as tmp, zipfile.ZipFile(io.BytesIO(blob)) as archive:
                    assert archive.testzip() is None
                    names = archive.namelist()
                    assert "client/engine_generic.js" in names and "opening.wlc1" in names
                    assert not any(n.startswith(("studio/", "worlds/", "client/spatial", "client/movement",
                                                 "client/engine2", "client/engine3", "client/wlst")) for n in names)
                    folder = Path(tmp)
                    archive.extractall(folder / "游戏")
                    name = "开始游戏" if mode == "desktop" else "worldloom_server"
                    exe = folder / "游戏" / (name + (".exe" if sys.platform == "win32" else ""))
                    if sys.platform != "win32":
                        exe.chmod(archive.getinfo(name).external_attr >> 16 & 0o777)
                    play(exe, folder, mode, False)
                    play(exe, folder, mode, True)


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
