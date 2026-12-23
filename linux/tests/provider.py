import json
import os
from pathlib import Path
import re
import subprocess
import sys


def send(**message):
    print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)


def update(text, session="local"):
    block = {"type": "text", "text": text}
    change = {"sessionUpdate": "agent_message_chunk", "content": block}
    send(method="session/update", params={"sessionId": session, "update": change})

def check_actions(prompt):
    spec, = servers
    env = {entry["name"]: entry["value"] for entry in spec["env"]}
    assert spec["name"] == "hexpert-actions" and spec["args"] == ["assistant-tools"]
    with subprocess.Popen([spec["command"], *spec["args"]], env={**os.environ, **env}, text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as actions:
        def rpc(method, **params):
            actions.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 9, "method": method, "params": params}) + "\n")
            actions.stdin.flush()
            return json.loads(actions.stdout.readline())["result"]

        assert rpc("initialize", protocolVersion="2025-06-18")["serverInfo"]["name"] == spec["name"]
        available = {item["name"]: item["inputSchema"] for item in rpc("tools/list")["tools"]}
        assert "update_settings" not in available and "computer_read" not in available
        assert "request" in available["ask_user"]["required"]
        assert "plan_setup" in available
        ticket = re.search(r"Request ID: ([0-9a-f-]{36})", prompt).group(1)
        if mode == "habits":
            habit = "Keep reviews concise."
            if prompt.endswith("Always keep reviews short."):
                response = rpc("tools/call", name="learn_habit", arguments={"request": ticket, "habit": habit})
                assert not response["isError"]
            elif prompt.endswith("Review privately."):
                assert habit in prompt and "learn_habit" not in available
                assert rpc("tools/call", name="learn_habit", arguments={"request": ticket, "habit": "New."})["isError"]
                update("Remembered privately.")
            elif prompt.endswith("Review without memory."):
                assert habit not in prompt and "learn_habit" not in available
                update("No memory.")
            else:
                assert habit in prompt
                response = rpc("tools/call", name="forget_habit", arguments={"request": ticket, "id": "h1"})
                assert not response["isError"]
                update("Forgotten.")
            actions.stdin.close()
            return
        assert rpc("tools/call", name="ask_user", arguments={"request": "stale", "question": "Unexpected"})["isError"]
        for kind, title, expected in (("execute", "mcp__hexpert-actions__ask_user", "deny"),
                                      ("other", "mcp__hexpert-actions__ask_user more", "deny"),
                                      ("other", "mcp__hexpert-actions__ask_user", "allow")):
            options = [{"kind": "reject_once", "optionId": "deny"}, {"kind": "allow_once", "optionId": "allow"}]
            send(id=0, method="session/request_permission", params={"sessionId": "local", "options": options,
                 "toolCall": {"title": title, "kind": kind}})
            assert json.loads(next(sys.stdin))["result"]["outcome"]["optionId"] == expected
        args = {"request": ticket, "goals": ["dictation"]}
        result = rpc("tools/call", name="plan_setup", arguments=args)
        assert "dictation" in result["content"][0]["text"]
        if mode == "actions":
            res = rpc("tools/call", name="ask_user", arguments={"request": ticket, "question": "Which day?",
                      "choices": ["Friday", "Monday"]})
            assert "End this turn" in res["content"][0]["text"] and not res["isError"]
            assert rpc("tools/call", name="plan_setup", arguments=args)["isError"]
        actions.stdin.close()
        return ticket


mode = sys.argv[1]
model = "slow"
speed = "normal"
effort = "high"
turns = 0


def choices():
    def select(key, category, current, values):
        group = {"group": "options", "name": "Options", "options": [{"value": v, "name": v.title()} for v in values]}
        return {"id": key, "category": category, "name": key.title(), "type": "select", "currentValue": current, "options": [group]}
    return [select("effort", "thought_level", effort, ["high", "low"]),
            select("speed", "speed", speed, ["normal", "quick"] if model == "fast" else ["normal"]),
            select("model", "model", model, ["fast", "slow"])]


for line in sys.stdin:
    request = json.loads(line)
    method = request["method"]
    params = request["params"]
    if method == "session/cancel":
        if mode != "patient":
            break
        send(id=original, result={"stopReason": "cancelled"})
        continue
    seq = request["id"]
    if method == "initialize":
        assert not any(key in os.environ for key in ("ANTHROPIC_API_KEY", "OPENAI_API_KEY", "XAI_API_KEY", "GEMINI_API_KEY", "GOOGLE_API_KEY"))
        assert not params["clientCapabilities"]["terminal"]
        assert not any(params["clientCapabilities"]["fs"].values())
        send(id=seq, result={"protocolVersion": 1, "_meta": {"steering": {"supported": mode == "steering"}}})
    elif method == "session/new":
        assert params["cwd"] == os.getcwd()
        servers = params["mcpServers"]
        names = sorted(s["name"] for s in servers)
        assert names in ([], ["hex"], ["hexpert-actions"], ["hexpert-actions", "hexpert-meetings"])
        models = [{"value": "slow", "name": "Reasoning"}, {"value": "fast", "name": "Fast"}]
        option = {"id": "model", "type": "select", "category": "model", "name": "Model", "currentValue": model, "options": models}
        send(id=seq, result={"sessionId": "local", "configOptions": choices() if mode == "choices" else [option]})
    elif method == "session/set_config_option":
        if mode == "choices":
            if params["configId"] == "model":
                model = params["value"]
            elif params["configId"] == "speed" and model == "fast":
                speed = params["value"]
            elif params["configId"] == "effort" and model == "fast":
                effort = params["value"]
            else:
                send(id=seq, error={"code": -32602, "message": "Choose the model first."})
                continue
            send(id=seq, result={"configOptions": choices()})
            continue
        assert params["configId"] == "model"
        model = params["value"]
        send(id=seq, result={})
    elif method == "_session/steering":
        assert mode == "steering" and params["sessionId"] == "local"
        assert params["_meta"]["steering"]["idleBehavior"] == "promptRequired"
        assert "Use green instead" in params["prompt"][0]["text"]
        send(id=seq, result={"outcome": "injected"})
        update("Green draft")
        send(id=original, result={"stopReason": "end_turn"})
    elif method == "session/prompt":
        turns += 1
        text = params["prompt"][0]["text"]
        if mode == "connector":
            call = {"toolCallId": f"calendar-{turns}", "name": "mcp__calendar__list", "rawInput": {"day": "Friday"}}
            options = [{"kind": choice + "_once", "optionId": choice} for choice in ("allow", "reject")]
            send(id=turns + 50, method="session/request_permission",
                 params={"sessionId": "local", "toolCall": call, "options": options})
            decision = json.loads(next(sys.stdin))["result"]["outcome"]
            update(decision.get("optionId", "cancelled"))
            send(id=seq, result={"stopReason": "end_turn"})
            continue
        if mode == "check-servers":
            update(" ".join(sorted(spec["args"][0] for spec in servers)) or "none")
            send(id=seq, result={"stopReason": "end_turn"})
            continue
        if mode in ("actions", "tool-error", "habits"):
            if mode == "actions" and turns == 2:
                assert previous_ticket not in text and "Friday" in text
                update("Friday selected")
                send(id=seq, result={"stopReason": "end_turn"})
                continue
            previous_ticket = check_actions(text)
            if mode == "tool-error":
                send(id=seq, error={"code": -32000, "message": "Disconnected after the tool."})
            else:
                send(id=seq, result={"stopReason": "end_turn"})
            continue
        if "Meeting transcript:" in text:
            assert not servers
        if mode == "steering":
            if turns == 1:
                original = seq
                update("Blue draft\n" + "A short paragraph about the blue design. " * 8)
            else:
                update("Queued " + text)
                send(id=seq, result={"stopReason": "end_turn"})
            continue
        if mode in ("fail", "blank-error"):
            send(id=seq, error={"code": -32000, "message": "Provider quota exceeded." if mode == "fail" else ""})
            continue
        if mode == "own-tool":
            change = {"sessionUpdate": "tool_call", "toolCallId": "shell", "title": "Make folder", "kind": "execute", "status": "in_progress"}
            send(method="session/update", params={"sessionId": "local", "update": change})
            send(id=seq, error={"code": -32000, "message": "Provider quota exceeded."})
            continue
        if mode == "patient":
            original = seq
            update(f"Turn {turns}\n" + "A few more lines from the unfinished response. " * 7)
            if turns > 1:
                send(id=seq, result={"stopReason": "end_turn"})
            continue
        if mode == "wait":
            update("Partial reply\n" + "A few more lines from the unfinished response. " * 7)
            continue
        send(id=0, method="session/request_permission", params={"sessionId": "local", "options": []})
        assert json.loads(next(sys.stdin))["result"]["outcome"]["outcome"] == "cancelled"
        send(id="tool", method="fs/read_text_file", params={"path": "ignored"})
        assert json.loads(next(sys.stdin))["error"]["code"] == -32601
        update("Wrong session", "unexpected")
        if mode == "partial-limit":
            update("Keep these words")
            send(id=seq, error={"code": -32000, "message": "Request failed", "data": {"status": 429, "message": "Try later."}})
            continue
        if mode == "partial":
            update("First words")
            send(id=seq, error={"code": -32000, "message": "Provider interrupted."})
            continue
        if mode == "nothing-new":
            update("...")
        elif mode == "choices":
            update(f"{model} {speed} {effort}")
        elif mode == "details":
            update(f"{model} {turns} ")
            update(text)
        else:
            update("The launch review is on Friday. ")
            update("Alex will send the updated schedule.")
        send(id=seq, result={"stopReason": "end_turn"})
    else:
        raise ValueError(method)
