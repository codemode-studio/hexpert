import json
import sys


def send(**message):
    print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)


def update(text, session="local"):
    send(
        method="session/update",
        params={
            "sessionId": session,
            "update": {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": text}},
        },
    )


mode = sys.argv[1]
state = {
    "model": "default" if mode == "claude-desktop" else "sonnet",
    "thinking": "high",
    "turbo": "off",
    "effort": "high",
    "fast": "standard",
}
set_calls = []
new_calls = []
servers = []
turns = 0
original_turn = None


def grouped(items):
    return [{"group": "main", "name": "Main", "options": [{"value": v, "name": n} for v, n in items]}]


def config_options():
    if mode == "claude-desktop":
        model_groups = [
            {
                "group": "recommended",
                "name": "Recommended",
                "options": [
                    {"value": "default", "name": "Default (recommended)"},
                    {"value": "sonnet", "name": "Sonnet"},
                ],
            },
            {
                "group": "other",
                "name": "Other",
                "options": [
                    {"value": "opus", "name": "Opus"},
                    {"value": "haiku", "name": "Haiku"},
                    {"value": "sonnet", "name": "Sonnet Duplicate"},
                ],
            },
        ]
        # Descending effort choices; sonnet omits "minimal" and omits speed ("turbo").
        effort_choices = (
            [("high", "High"), ("medium", "Medium"), ("low", "Low")]
            if state["model"] == "sonnet"
            else [("high", "High"), ("medium", "Medium"), ("low", "Low"), ("minimal", "Minimal")]
        )
        items = [
            {
                "id": "thinking",
                "name": "Thinking",
                "category": "thought_level",
                "type": "select",
                "currentValue": state["thinking"],
                "options": grouped(effort_choices),
            },
            {
                "id": "mode",
                "name": "Permission Mode",
                "category": "mode",
                "type": "select",
                "currentValue": "ask",
                "options": [{"value": "ask", "name": "Ask"}],
            },
            {
                "id": "model",
                "name": "Model",
                "category": "model",
                "type": "select",
                "currentValue": state["model"],
                "options": model_groups,
            },
        ]
        if state["model"] != "sonnet":
            items.append(
                {
                    "id": "turbo",
                    "name": "Fast Mode",
                    "category": "speed",
                    "type": "select",
                    "currentValue": state["turbo"],
                    "options": [{"value": "off", "name": "Standard"}, {"value": "on", "name": "Fast"}],
                }
            )
        return items

    if mode == "no-model":
        return [
            {
                "id": "depth",
                "name": "Depth",
                "category": "effort",
                "type": "select",
                "currentValue": state["effort"],
                "options": [{"value": "high", "name": "High"}, {"value": "low", "name": "Low"}],
            },
            {
                "id": "fast",
                "name": "Speed",
                "type": "select",
                "currentValue": state["fast"],
                "options": [{"value": "standard", "name": "Standard"}, {"value": "fast", "name": "Fast"}],
            },
        ]

    if mode == "unsupported-method":
        return [
            {
                "id": "model",
                "name": "Model",
                "category": "model",
                "type": "select",
                "currentValue": "opus",
                "options": [{"value": "opus", "name": "Opus"}, {"value": "haiku", "name": "Haiku"}],
            },
            {
                "id": "effort",
                "name": "Effort",
                "category": "reasoning_effort",
                "type": "select",
                "currentValue": "high",
                "options": [{"value": "high", "name": "High"}, {"value": "low", "name": "Low"}],
            },
        ]

    if mode == "reject-and-ignore":
        return [
            {
                "id": "model",
                "name": "Model",
                "category": "model",
                "type": "select",
                "currentValue": state["model"],
                "options": [
                    {"value": "sonnet", "name": "Sonnet"},
                    {"value": "opus", "name": "Opus"},
                    {"value": "broken", "name": "Broken"},
                ],
            },
            {
                "id": "effort",
                "name": "Effort",
                "category": "thought_level",
                "type": "select",
                "currentValue": state["effort"],
                "options": [{"value": "high", "name": "High"}, {"value": "low", "name": "Low"}],
            },
            {
                "id": "turbo",
                "name": "Fast",
                "category": "speed",
                "type": "select",
                "currentValue": state["turbo"],
                "options": [{"value": "off", "name": "Off"}, {"value": "on", "name": "On"}],
            },
        ]

    if mode == "oscillate":
        return [
            {
                "id": "model",
                "name": "Model",
                "category": "model",
                "type": "select",
                "currentValue": state["model"],
                "options": [{"value": "sonnet", "name": "Sonnet"}, {"value": "haiku", "name": "Haiku"}],
            },
            {
                "id": "effort",
                "name": "Effort",
                "category": "thought_level",
                "type": "select",
                "currentValue": state["effort"],
                "options": [{"value": "high", "name": "High"}, {"value": "low", "name": "Low"}],
            },
            {
                "id": "turbo",
                "name": "Fast",
                "category": "speed",
                "type": "select",
                "currentValue": state["turbo"],
                "options": [{"value": "off", "name": "Off"}, {"value": "on", "name": "On"}],
            },
        ]

    if mode in ("empty-reply", "steering", "crash-on-set"):
        return [
            {
                "id": "model",
                "name": "Model",
                "category": "model",
                "type": "select",
                "currentValue": state["model"],
                "options": [{"value": "sonnet", "name": "Sonnet"}, {"value": "haiku", "name": "Haiku"}],
            },
            {
                "id": "effort",
                "name": "Effort",
                "category": "thought_level",
                "type": "select",
                "currentValue": state["effort"],
                "options": [{"value": "high", "name": "High"}, {"value": "low", "name": "Low"}],
            },
            {
                "id": "turbo",
                "name": "Fast",
                "category": "speed",
                "type": "select",
                "currentValue": state["turbo"],
                "options": [{"value": "off", "name": "Off"}, {"value": "on", "name": "On"}],
            },
        ]

    return []


for line in sys.stdin:
    req = json.loads(line)
    method = req["method"]
    params = req.get("params", {})
    if method == "session/cancel":
        break
    seq = req["id"]

    if method == "initialize":
        result = {"protocolVersion": 1, "_meta": {"steering": {"supported": mode == "steering"}}}
        if mode == "mcp-cap-disabled":
            result["agentCapabilities"] = {"mcpCapabilities": {"stdio": False}}
        elif mode == "mcp-bool-disabled":
            result["agentCapabilities"] = {"mcp": False}
        send(id=seq, result=result)
    elif method == "session/new":
        mcp_servers = params.get("mcpServers", [])
        new_calls.append(mcp_servers)
        if mode == "mcp-unsupported" and mcp_servers:
            send(id=seq, error={"code": -32602, "message": "MCP servers are not supported"})
            continue
        servers = mcp_servers
        send(id=seq, result={"sessionId": "local", "configOptions": config_options()})
    elif method == "session/set_config_option":
        cid = params["configId"]
        val = params["value"]
        set_calls.append(f"{cid}={val}")
        if mode == "crash-on-set":
            sys.exit(2)
        if mode == "unsupported-method":
            send(id=seq, error={"code": -32601, "message": "Method not found"})
            continue
        if mode == "claude-desktop":
            if cid == "turbo" and state["model"] == "sonnet":
                send(id=seq, error={"code": -32602, "message": "Unknown config option: turbo"})
                continue
            if cid == "thinking" and val == "minimal" and state["model"] == "sonnet":
                send(id=seq, error={"code": -32602, "message": "Invalid effort for sonnet"})
                continue
            state[cid] = val
            # Simulate provider clamping effort if sonnet doesn't support minimal
            if cid == "model" and val == "sonnet" and state["thinking"] == "minimal":
                state["thinking"] = "low"
            send(id=seq, result={"configOptions": config_options()})
            continue
        if mode == "no-model":
            if cid == "depth":
                state["effort"] = val
            elif cid == "fast":
                state["fast"] = val
            send(id=seq, result={"configOptions": config_options()})
            continue
        if mode == "reject-and-ignore":
            if cid == "model" and val == "broken":
                # Silently ignore model change (keep currentValue unchanged)
                send(id=seq, result={"configOptions": config_options()})
                continue
            if cid == "turbo" and val == "on" and state["model"] == "sonnet":
                send(id=seq, error={"code": -32602, "message": "Fast mode unavailable on sonnet"})
                continue
            state[cid] = val
            send(id=seq, result={"configOptions": config_options()})
            continue
        if mode == "oscillate":
            state[cid] = val
            if cid == "turbo" and val == "on":
                state["effort"] = "high"
            send(id=seq, result={"configOptions": config_options()})
            continue
        if mode in ("empty-reply", "steering"):
            state[cid] = val
            send(id=seq, result={})
            continue
        send(id=seq, result={})
    elif method == "_session/steering":
        send(id=seq, result={"outcome": "injected"})
        update("steered:" + params["prompt"][0]["text"])
        send(id=original_turn, result={"stopReason": "end_turn"})
    elif method == "session/prompt":
        turns += 1
        if mode in ("mcp-probe", "mcp-unsupported", "mcp-cap-disabled", "mcp-bool-disabled"):
            text = params["prompt"][0]["text"]
            spec = json.loads(text) if text.startswith("{") else {}
            outcomes = []
            for idx, check in enumerate(spec.get("checks", []), start=1):
                if "announce" in check:
                    send(
                        method="session/update",
                        params={"sessionId": check.get("announceSession", "local"), "update": check["announce"]},
                    )
                for extra_update in check.get("updates", []):
                    send(
                        method="session/update",
                        params={"sessionId": check.get("announceSession", "local"), "update": extra_update},
                    )
                perm = dict(check["permission"])
                perm.setdefault("sessionId", "local")
                perm.setdefault(
                    "options",
                    [
                        {"kind": "allow_once", "optionId": "allow"},
                        {"kind": "reject_once", "optionId": "deny"},
                    ],
                )
                send(id=f"perm-{idx}", method="session/request_permission", params=perm)
                reply = json.loads(next(sys.stdin))
                outcomes.append(reply["result"]["outcome"])
            payload = {"mcpServers": servers, "newCalls": new_calls, "outcomes": outcomes}
            update(json.dumps(payload))
            send(id=seq, result={"stopReason": "end_turn"})
            continue
        if mode == "steering" and turns == 1:
            original_turn = seq
            update("initial")
            continue
        payload = {"state": state, "calls": list(set_calls)}
        update(json.dumps(payload))
        send(id=seq, result={"stopReason": "end_turn"})
    else:
        send(id=seq, error={"code": -32601, "message": f"Unknown method {method}"})
