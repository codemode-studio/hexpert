import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
from uuid import uuid4


app = sys.argv[1]


def rpc_on(proc, method, params=None):
    request = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}
    proc.stdin.write(json.dumps(request) + "\n")
    proc.stdin.flush()
    reply = json.loads(proc.stdout.readline())
    assert reply["id"] == request["id"], reply
    return reply


def call_on(proc, tool, error=False, **args):
    result = rpc_on(proc, "tools/call", {"name": tool, "arguments": args})["result"]
    assert result.get("isError", False) == error, result
    return result["content"][0]["text"]


def rpc(method, params=None):
    return rpc_on(server, method, params)


def call(tool, error=False, **args):
    return call_on(server, tool, error=error, **args)


def meetings(*args, error=False):
    response = subprocess.run([app, "meetings", *args], env=env, capture_output=True, timeout=5)
    assert response.returncode == int(error), response
    return json.loads(response.stderr if error else response.stdout)


def tool_names(proc):
    return {tool["name"] for tool in rpc_on(proc, "tools/list")["result"]["tools"]}


def update_config(path, **changes):
    data = json.loads(path.read_text())
    data.update(changes)
    path.write_text(json.dumps(data))


class ControlStub:
    def __init__(self, sock_path, handler):
        self.sock_path = Path(sock_path)
        self.handler = handler
        self.requests = []
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(str(self.sock_path))
        self.sock.listen(4)
        self.sock.settimeout(0.05)
        self.thread = threading.Thread(target=self._serve, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.stop.set()
        self.thread.join(timeout=2)
        self.sock.close()
        if self.sock_path.exists():
            self.sock_path.unlink()

    def _serve(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                data = b""
                while not data.endswith(b"\n"):
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    data += chunk
                if not data:
                    continue
                req = json.loads(data.decode())
                self.requests.append(req)
                reply = self.handler(req)
                conn.sendall((json.dumps(reply) + "\n").encode())


with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as root:
    env = {"PATH": "/usr/bin", "HOME": root, "TMPDIR": root, "XDG_RUNTIME_DIR": root}
    env["QT_FORCE_STDERR_LOGGING"] = "1"
    config = Path(root, ".config", "hexpert", "config.json")
    config.parent.mkdir(parents=True)
    agent = {"id": "work", "name": "Work", "command": "hidden-command", "enabled": True, "disabledModels": ["slow-model"]}
    config.write_text(json.dumps({"agents": [agent], "untouched": 42}))
    identifier = str(uuid4())
    folder = Path(root, ".local/share/hexpert/meetings", identifier)
    folder.mkdir(parents=True)
    manifest = {"id": identifier, "title": "Kickoff", "startedAt": 90000, "endedAt": 210000}
    folder.joinpath("meeting.json").write_text(json.dumps(manifest))
    line = {"text": "Test the calendar", "source": "system", "start_ms": 61000}
    folder.joinpath("transcript.rolling.ndjson").write_text(json.dumps(line) + "\n")
    with subprocess.Popen([app, "mcp"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as server:
        assert rpc("initialize", {"protocolVersion": "2025-06-18"})["result"]["protocolVersion"] == "2025-06-18"
        assert "hidden-command" not in call("get_settings")
        defaults = json.loads(call("get_settings"))
        work = next(item for item in defaults["agents"] if item["id"] == "work")
        assert work["disabledModels"] == ["slow-model"] and "command" not in work and "installed" in work
        assert defaults["presets"] == defaults["presetDetails"] and defaults["presets"][0]["id"] == "team-meeting" and defaults["presets"][0]["instructions"]
        call("update_settings", error=True, hiddenProviders=["work"])
        call("update_settings", hiddenProviders=["codex"])
        assert all(item["id"] != "codex" for item in json.loads(call("get_settings"))["agents"])
        call("update_settings", hiddenProviders=[])
        assert defaults["notes"] == [] and not (config.parent / "notes").exists()
        assert not defaults["computerUse"]["enabled"]
        assert defaults["computerUse"]["autonomy"] == "supervised"
        assert not defaults["calendarReminders"]
        call("update_settings", computerUse={"enabled": True, "allowedApps": ["org.gnome.TextEditor.desktop"]},
             macIntegrations={"contacts": False}, calendarPath=str(Path(root, "personal.ics")))
        call("update_settings", computerUse={"allowInteraction": False}, macIntegrations={"mail": False})
        saved = json.loads(call("get_settings"))
        assert saved["computerUse"]["enabled"] and not saved["computerUse"]["allowInteraction"]
        assert saved["computerUse"]["allowedApps"] == ["org.gnome.TextEditor.desktop"]
        assert not saved["macIntegrations"]["contacts"] and not saved["macIntegrations"]["mail"]
        assert saved["macIntegrations"]["finder"]
        for app_id in ("org.keepassxc.KeePassXC.desktop", "../browser.desktop", "hexpert.desktop", "*"):
            call("update_settings", error=True, computerUse={"allowedApps": [app_id], "autonomy": "autonomous"})
        call("update_settings", error=True, computerUse={"autonomy": "all"})
        call("update_settings", error=True, macIntegrations={"contacts": "yes"})
        call("update_settings", error=True, calendarPath="https://example.invalid/private")
        assert json.loads(call("get_settings")) == saved
        call("update_settings", error=True, name="Partial", meetingsEnabled="yes")
        assert "name" not in json.loads(config.read_text())
        call("update_settings", error=True, llamaServerPath="/bin/true")
        impostor = Path(root, "llama-server")
        impostor.write_text("#!/bin/sh\nexit 1\n")
        impostor.chmod(0o700)
        call("update_settings", error=True, llamaServerPath=str(impostor))
        call("update_settings", error=True, talkKey={"key": "V", "modifiers": ["option", "control"]})
        solo = {"key": "Right Ctrl", "modifiers": []}
        chord = {"key": "Left", "modifiers": ["option", "control"]}
        call("update_settings", talkKey=solo, dictationKey=chord)
        call("update_settings", error=True, dictationKey=solo)
        call("update_settings", error=True, talkKey={"key": "Left", "modifiers": []})
        call("update_settings", error=True, talkKey={"key": "Right Ctrl", "modifiers": ["shift"]})
        shortcuts = json.loads(call("get_settings"))
        assert shortcuts["talkKey"] == solo and shortcuts["dictationKey"] == chord
        call("update_settings", dictationStyle="casual")
        for bad in ("song", None):
            call("update_settings", error=True, dictationStyle=bad)
        assert defaults["dictationStyle"] == "polished" and json.loads(call("get_settings"))["dictationStyle"] == "casual"
        call("update_settings", talkKey=defaults["talkKey"], dictationKey=defaults["dictationKey"])
        call("update_settings", assistant="work", meetingsEnabled=True)
        assert json.loads(config.read_text())["untouched"] == 42
        assert "error" in meetings("list", error=True)
        assert "get_transcript" not in {tool["name"] for tool in rpc("tools/list")["result"]["tools"]}
        call("update_settings", searchMeetings=True, assistant=None)
        assert "assistant" not in json.loads(config.read_text())
        assert meetings("list")[0]["id"] == identifier
        assert call("get_transcript", id=identifier) == "[01:01] Them: Test the calendar"
        assert meetings("search", "CALENDAR")[0]["id"] == identifier
        call("get_transcript", id="../" + identifier, error=True)
        call("update_settings", privateMode=True)
        assert "error" in meetings("transcript", identifier, error=True)
        assert "error" in rpc("tools/call", {"name": "get_transcript", "arguments": {"id": identifier}})
        call("write_note", title="../bad", text="No", error=True)
        call("write_note", title="Dates", text="Friday")
        summary = json.loads(call("write_note", title="Dates", text="Monday"))
        assert len(summary["knowledge"]) == 1
        note_source = summary["knowledge"][0]
        assert note_source["files"] == 1 and note_source["tokens"] > 0
        assert note_source["path"] == "~/.config/hexpert/notes"
        notes = config.parent / "notes"
        assert (notes / "Dates.md").read_text() == "Monday"
        (notes / "Leak.md").symlink_to(config)
        before_note = config.read_text()
        call("write_note", title="Leak", text="No", error=True)
        assert config.read_text() == before_note
        (notes / "dir.md").mkdir()
        for bad in (".hidden.md", "skip.txt"): (notes / bad).write_text("secret")
        raw = call("get_settings")
        assert "Monday" not in raw and "secret" not in raw and json.loads(raw)["notes"] == ["Dates"]
        link_notes = config.parent / "notes-real"
        notes.rename(link_notes)
        notes.symlink_to(link_notes)
        assert json.loads(call("get_settings"))["notes"] == []
        call("write_note", title="Dates", text="Wrong folder", error=True)
        assert (link_notes / "Dates.md").read_text() == "Monday"
        notes.unlink()
        link_notes.rename(notes)
        assert not json.loads(call("remove_knowledge", paths=[str(notes)]))["knowledge"]
        assert (notes / "Dates.md").read_text() == "Monday"
        model = Path(root, "custom.gguf")
        model.write_bytes(b"GGUF")
        paths = json.loads(call("update_settings", decisionModelPath=str(model)))
        assert paths["decisionModelPath"] == str(model) and paths["llamaServerPath"] is None
        assert json.loads(call("update_settings", decisionModelPath=None))["decisionModelPath"] is None
        before_plan = config.read_text()
        for bad_goals in ([], ["unknown"], ["office", "office"]): call("plan_setup", goals=bad_goals, error=True)
        dict_plan = json.loads(call("plan_setup", goals=["dictation"]))
        assert {"dictationShortcut", "shortcutsEnabled"} <= dict_plan.keys() and not ({"enabledProviders", "providerCheck", "enabledIntegrations", "computerUse", "interactionEnabled"} & dict_plan.keys())
        office_plan = json.loads(call("plan_setup", goals=["software", "creative", "office"]))
        assert office_plan["enabledProviders"] == ["Work"] and "Work" in office_plan["providerCheck"] and office_plan["enabledIntegrations"] == ["Files", "File Search", "Messages", "Shortcuts"]
        assert office_plan["computerUse"] == "supervised" and not office_plan["interactionEnabled"] and config.read_text() == before_plan
        call("update_settings", setupComplete=True, computerUse={"enabled": True, "autonomy": "autonomous", "allowInteraction": True})
        auto_plan = json.loads(call("plan_setup", goals=["software"]))
        assert auto_plan["computerUse"] == "autonomous" and auto_plan["interactionEnabled"] and "enabledIntegrations" not in auto_plan
        res_plan = json.loads(call("plan_setup", goals=["research", "meetings"]))
        assert not ({"computerUse", "enabledIntegrations"} & res_plan.keys()) and "Work" in res_plan["providerCheck"]
        update_config(config, agents=[{**agent, "enabled": False}])
        no_provider = json.loads(call("plan_setup", goals=["office"]))
        assert no_provider["enabledProviders"] == [] and "No provider is enabled" in no_provider["providerCheck"]
        server.stdin.close()
        assert server.wait(timeout=5) == 0

    # Isolated read-only transcripts MCP mode ("hexpert transcripts").
    assert subprocess.run([app, "transcripts", "extra"], env=env, capture_output=True, timeout=5).returncode == 1
    update_config(config, meetingsEnabled=True, searchMeetings=True, privateMode=False)
    with subprocess.Popen([app, "transcripts"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        init = rpc_on(proc, "initialize", {"protocolVersion": "2025-06-18"})["result"]
        assert init["protocolVersion"] == "2025-06-18"
        assert init["serverInfo"]["name"] == "hex"
        assert tool_names(proc) == {"list_meetings", "get_transcript", "search_transcripts"}
        assert json.loads(call_on(proc, "list_meetings"))[0]["id"] == identifier
        assert call_on(proc, "get_transcript", id=identifier) == "[01:01] Them: Test the calendar"
        assert json.loads(call_on(proc, "search_transcripts", query="calendar"))[0]["id"] == identifier
        call_on(proc, "get_transcript", id="../" + identifier, error=True)
        call_on(proc, "list_meetings", unexpected="x", error=True)
        for forbidden in ("meeting_status", "record_meeting", "stop_meeting", "get_settings",
                          "update_settings", "write_note", "add_knowledge", "remove_knowledge",
                          "plan_setup", "ask_user"):
            reply = rpc_on(proc, "tools/call", {"name": forbidden, "arguments": {}})
            assert reply["error"]["code"] == -32602, (forbidden, reply)
        # Settings are re-read on every call.
        update_config(config, searchMeetings=False)
        assert tool_names(proc) == set()
        assert rpc_on(proc, "tools/call", {"name": "list_meetings", "arguments": {}})["error"]["code"] == -32602
        update_config(config, searchMeetings=True, meetingsEnabled=False)
        assert tool_names(proc) == set()
        assert rpc_on(proc, "tools/call", {"name": "get_transcript", "arguments": {"id": identifier}})["error"]["code"] == -32602
        update_config(config, meetingsEnabled=True, privateMode=True)
        assert tool_names(proc) == set()
        assert rpc_on(proc, "tools/call", {"name": "search_transcripts", "arguments": {"query": "calendar"}})["error"]["code"] == -32602
        update_config(config, privateMode=False)
        assert tool_names(proc) == {"list_meetings", "get_transcript", "search_transcripts"}
        assert json.loads(call_on(proc, "list_meetings"))[0]["id"] == identifier
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0

    # Isolated meeting controls MCP mode ("hexpert meeting-tools") preserving Control::call consent.
    assert subprocess.run([app, "meeting-tools", "extra"], env=env, capture_output=True, timeout=5).returncode == 1
    update_config(config, meetingsEnabled=True, searchMeetings=True, privateMode=False)
    with subprocess.Popen([app, "meeting-tools"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        init = rpc_on(proc, "initialize", {"protocolVersion": "2025-06-18"})["result"]
        assert init["serverInfo"]["name"] == "hexpert-meetings"
        assert tool_names(proc) == {"meeting_status", "record_meeting", "stop_meeting"}
        for forbidden in ("list_meetings", "get_transcript", "search_transcripts", "get_settings",
                          "update_settings", "write_note", "add_knowledge", "remove_knowledge", "plan_setup"):
            reply = rpc_on(proc, "tools/call", {"name": forbidden, "arguments": {}})
            assert reply["error"]["code"] == -32602, (forbidden, reply)
        call_on(proc, "stop_meeting", id="../" + identifier, error=True)
        call_on(proc, "record_meeting", title="x" * 201, error=True)
        call_on(proc, "meeting_status", extra=1, error=True)
        # Without the desktop app running, no fake success is returned.
        assert "Open Hexpert first." in call_on(proc, "meeting_status", error=True)

        def handle_control(req):
            if req["method"] == "meeting_status":
                return {"state": "idle", "id": None, "title": None, "issue": None}
            if req["method"] == "record_meeting":
                return {"error": "Recording request declined."}
            if req["method"] == "stop_meeting":
                return {"id": req["arguments"].get("id"), "title": "Kickoff"}
            return {"error": "Unexpected method"}

        with ControlStub(Path(root, "hexpert.sock"), handle_control) as stub:
            assert json.loads(call_on(proc, "meeting_status"))["state"] == "idle"
            assert "declined" in call_on(proc, "record_meeting", title="Standup", error=True)
            assert json.loads(call_on(proc, "stop_meeting", id=identifier))["id"] == identifier
            assert stub.requests == [
                {"method": "meeting_status", "arguments": {}},
                {"method": "record_meeting", "arguments": {"title": "Standup"}},
                {"method": "stop_meeting", "arguments": {"id": identifier}},
            ]
            # Controls remain available when searchMeetings is off, but immediately lock out when meetings are off or private.
            update_config(config, searchMeetings=False)
            assert tool_names(proc) == {"meeting_status", "record_meeting", "stop_meeting"}
            update_config(config, meetingsEnabled=False)
            assert tool_names(proc) == set()
            assert rpc_on(proc, "tools/call", {"name": "record_meeting", "arguments": {}})["error"]["code"] == -32602
            update_config(config, meetingsEnabled=True, privateMode=True)
            assert tool_names(proc) == set()
            assert rpc_on(proc, "tools/call", {"name": "meeting_status", "arguments": {}})["error"]["code"] == -32602
            assert len(stub.requests) == 3
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0
