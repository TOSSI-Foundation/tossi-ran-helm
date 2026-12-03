# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""The deploy agent's chat: an LLM with the agent's tools, the operator approving every change.

Ported from the TOSSI testbed dashboard's agents (father_of_all_telco_automations dashboard/backend/app/agents.py):
the same llm.json ({provider: anthropic|openai, base_url, model, api_key}), the same item shapes and the same
approval loop. Tools are given by the caller: {name: (fn(args) -> str|obj, description, json schema, needs_approval)}.
"""
from __future__ import annotations

import base64
import json
import os
import subprocess
import threading
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path

DEFAULT_MODEL = {"anthropic": "claude-opus-5-5", "openai": ""}
MAX_STEPS = 40
MAX_RESULT = 16000
LLM_WAIT = 900  # a shared model server queues requests while its slots are busy


class LLMError(Exception):
    pass


_AI = {"t": 0.0, "v": None}


def ai_model() -> dict | None:
    """The NMS AI model page's main model, as every TOSSI agent gets it: the Secret it saves (TOSSI_AI_MODELS =
    <context>/<namespace>/<secret>, A2AT_LLM_*, an OpenAI-compatible server). None when unset or unreadable."""
    ref = os.environ.get("TOSSI_AI_MODELS", "")
    if not ref:
        return None
    if time.time() - _AI["t"] < 30:  # the chat panel polls this
        return _AI["v"]
    ctx, ns, name = ref.split("/")
    v = None
    try:
        out = subprocess.run(["kubectl", "--context", ctx, "-n", ns, "get", "secret", name, "-o", "jsonpath={.data}"],
                             capture_output=True, text=True, timeout=10).stdout
        d = {k: base64.b64decode(x).decode() for k, x in json.loads(out or "{}").items()}
        url = d.get("A2AT_LLM_BASE_URL", "").strip()
        if url:
            key = d.get("A2AT_LLM_API_KEY", "")
            model = d.get("A2AT_LLM_MODEL", "").strip()
            if not model:  # empty on the page: the server's first model, as the agents do
                with urllib.request.urlopen(url.rstrip("/") + "/models", timeout=10) as r:
                    model = json.load(r)["data"][0]["id"]
            v = {"provider": "openai", "base_url": url, "model": model, "api_key": "" if key == "none" else key,
                 "source": "AI model page"}
    except (OSError, ValueError, KeyError, IndexError, subprocess.SubprocessError):
        v = None
    _AI.update(t=time.time(), v=v)
    return v


def load_cfg(path: Path) -> dict:
    ai = ai_model()  # the NMS's AI model wins: one model for all the agents
    if ai:
        return dict(ai)
    try:
        cfg = json.loads(path.read_text())
    except (OSError, ValueError):
        cfg = {}
    cfg.setdefault("provider", "anthropic")
    cfg.setdefault("base_url", "")
    if not cfg.get("model"):
        cfg["model"] = DEFAULT_MODEL.get(cfg["provider"], "")
    return cfg


def public_cfg(cfg: dict) -> dict:
    key = cfg.get("api_key") or ""
    env = cfg["provider"] == "anthropic" and bool(os.environ.get("ANTHROPIC_API_KEY"))
    return {"provider": cfg["provider"], "base_url": cfg.get("base_url", ""), "model": cfg.get("model", ""),
            "key_set": bool(key) or env, "key_hint": f"…{key[-4:]}" if len(key) > 8 else ("env" if env else ""),
            "source": cfg.get("source", "llm.json")}


def _anthropic_base(url: str) -> str | None:
    # the testbed's llm.json may say https://anthropic.com: that is the public API
    url = (url or "").rstrip("/")
    return None if not url or url in ("https://anthropic.com", "https://api.anthropic.com") else url


def complete(cfg: dict, system: str, items: list[dict], tools: list[dict]) -> dict:
    if not cfg.get("model"):
        raise LLMError("no model set: PUT /api/deploy/agent/llm")
    return (_anthropic if cfg["provider"] == "anthropic" else _openai)(cfg, system, items, tools)


def _anthropic(cfg: dict, system: str, items: list[dict], tools: list[dict]) -> dict:
    try:
        import anthropic
    except ImportError as e:
        raise LLMError("the anthropic package is not installed: pip install -r agent/requirements.txt") from e
    client = anthropic.Anthropic(api_key=cfg.get("api_key") or None, base_url=_anthropic_base(cfg.get("base_url", "")))
    messages: list[dict] = []
    for it in items:
        if it["role"] == "user":
            messages.append({"role": "user", "content": it["text"]})
        elif it["role"] == "assistant":
            # the model's own blocks (thinking included) go back unchanged; another model gets text and calls only
            content = it["raw"] if it.get("raw") and it.get("model") == cfg["model"] else (
                ([{"type": "text", "text": it["text"]}] if it["text"] else [])
                + [{"type": "tool_use", "id": c["id"], "name": c["name"], "input": c["input"]} for c in it["calls"]])
            messages.append({"role": "assistant", "content": content})
        else:
            block = {"type": "tool_result", "tool_use_id": it["id"], "content": it["result"], "is_error": it.get("error", False)}
            if messages and messages[-1]["role"] == "user" and isinstance(messages[-1]["content"], list):
                messages[-1]["content"].append(block)
            else:
                messages.append({"role": "user", "content": [block]})
    if messages:  # cache the conversation so far
        last = dict(messages[-1])
        blocks = [{"type": "text", "text": last["content"]}] if isinstance(last["content"], str) else [dict(b) for b in last["content"]]
        blocks[-1]["cache_control"] = {"type": "ephemeral"}
        messages[-1] = {**last, "content": blocks}
    try:
        r = client.beta.messages.create(
            model=cfg["model"], max_tokens=16000, messages=messages,
            system=[{"type": "text", "text": system, "cache_control": {"type": "ephemeral"}}],
            tools=[{"name": t["name"], "description": t["description"], "input_schema": t["params"]} for t in tools],
            output_config={"effort": "high"},
            betas=["server-side-fallback-2026-07-01"], fallbacks="default",
        )
    except TypeError as e:
        raise LLMError("no Anthropic API key: PUT /api/deploy/agent/llm or set ANTHROPIC_API_KEY") from e
    except anthropic.AuthenticationError as e:
        raise LLMError("Anthropic rejected the API key") from e
    except anthropic.NotFoundError as e:
        raise LLMError(f"model '{cfg['model']}' not found") from e
    except anthropic.RateLimitError as e:
        raise LLMError("rate limited by Anthropic; try again shortly") from e
    except anthropic.APIStatusError as e:
        raise LLMError(f"Anthropic API error {e.status_code}: {e.message}") from e
    except anthropic.APIConnectionError as e:
        raise LLMError(f"cannot reach Anthropic: {e}") from e
    text = "".join(b.text for b in r.content if b.type == "text")
    if r.stop_reason == "refusal":
        text = text or "The model declined this request."
    calls = [{"id": b.id, "name": b.name, "input": b.input} for b in r.content if b.type == "tool_use"]
    u = r.usage
    return {"role": "assistant", "text": text, "calls": calls, "model": cfg["model"],
            "raw": [b.model_dump(exclude_none=True) for b in r.content],
            "usage": {"in": u.input_tokens or 0, "out": u.output_tokens or 0, "cached": getattr(u, "cache_read_input_tokens", 0) or 0}}


def _openai(cfg: dict, system: str, items: list[dict], tools: list[dict]) -> dict:
    """Any OpenAI-compatible chat completions server (vLLM, Ollama, ...), as the testbed supports."""
    messages: list[dict] = [{"role": "system", "content": system}]
    for it in items:
        if it["role"] == "user":
            messages.append({"role": "user", "content": it["text"]})
        elif it["role"] == "assistant":
            m: dict = {"role": "assistant", "content": it["text"] or None}
            if it["calls"]:
                m["tool_calls"] = [{"id": c["id"], "type": "function",
                                    "function": {"name": c["name"], "arguments": json.dumps(c["input"])}} for c in it["calls"]]
            messages.append(m)
        else:
            messages.append({"role": "tool", "tool_call_id": it["id"], "content": it["result"]})
    body = {"model": cfg["model"], "messages": messages, "max_tokens": 8000,
            "tools": [{"type": "function", "function": {"name": t["name"], "description": t["description"], "parameters": t["params"]}} for t in tools]}
    url = (cfg.get("base_url") or "https://api.openai.com/v1").rstrip("/") + "/chat/completions"
    req = urllib.request.Request(url, data=json.dumps(body).encode(), method="POST", headers={
        "Content-Type": "application/json", **({"Authorization": f"Bearer {cfg['api_key']}"} if cfg.get("api_key") else {})})
    try:
        with urllib.request.urlopen(req, timeout=LLM_WAIT) as resp:
            data = json.loads(resp.read())
    except urllib.error.HTTPError as e:
        raise LLMError(f"{url}: HTTP {e.code} {e.read()[:300].decode(errors='replace')}") from e
    except TimeoutError as e:
        raise LLMError(f"the model server at {url} gave no answer in {LLM_WAIT // 60} min: busy with other users' requests, or down; send the message again") from e
    except (urllib.error.URLError, ValueError) as e:
        raise LLMError(f"{url}: {e}") from e
    msg = ((data.get("choices") or [{}])[0]).get("message") or {}
    calls = []
    for i, c in enumerate(msg.get("tool_calls") or []):
        try:
            args = json.loads(c["function"].get("arguments") or "{}")
        except ValueError:
            args = {"_unparsed": c["function"].get("arguments")}
        calls.append({"id": c.get("id") or f"call_{i}", "name": c["function"]["name"], "input": args})
    u = data.get("usage") or {}
    return {"role": "assistant", "text": msg.get("content") or "", "calls": calls, "model": cfg["model"],
            "usage": {"in": u.get("prompt_tokens") or 0, "out": u.get("completion_tokens") or 0, "cached": 0}}


class Chat:
    """One conversation, kept on disk. A change tool stops the loop until the operator decides (decide())."""

    def __init__(self, file: Path, cfg_file: Path, system: str, tools: dict, audit: Path):
        self.file, self.cfg_file, self.system, self.tools, self.audit = file, cfg_file, system, tools, audit
        self.lock = threading.Lock()
        self.running = False
        self.token: object | None = None
        try:
            d = json.loads(file.read_text())
        except (OSError, ValueError):
            d = {}
        self.items: list[dict] = d.get("items", [])
        self.queue: list[dict] = d.get("queue", [])  # calls of the last answer not run yet; queue[0] may wait for approval
        self.pending: dict | None = d.get("pending")
        self.error: str | None = None

    def _save(self):
        self.file.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.file.with_suffix(".tmp")
        tmp.write_text(json.dumps({"items": self.items[-400:], "queue": self.queue, "pending": self.pending}))
        tmp.replace(self.file)

    def _audit(self, user: str, name: str, inp: dict, outcome: str):
        self.audit.parent.mkdir(parents=True, exist_ok=True)
        with self.audit.open("a") as f:
            f.write(json.dumps({"t": time.time(), "user": user, "tool": name, "input": inp, "outcome": outcome}) + "\n")

    def view(self) -> dict:
        out = []
        for it in self.items:
            if it["role"] == "tool":
                out.append({"role": "tool", "name": it["name"], "result": it["result"][:4000], "error": it.get("error", False)})
            elif it["role"] == "assistant":
                out.append({"role": "assistant", "text": it["text"], "calls": [{"name": c["name"], "input": c["input"]} for c in it["calls"]]})
            else:
                out.append({"role": "user", "text": it["text"], "t": it.get("t")})
        return {"items": out, "running": self.running, "pending": self.pending, "error": self.error,
                "llm": public_cfg(load_cfg(self.cfg_file))}

    def say(self, text: str, user: str) -> str | None:
        with self.lock:
            if self.running:
                return "the agent is still working: stop it first"
            if self.pending:
                return "a change waits for your decision: approve or reject it first"
            self.items.append({"role": "user", "text": text, "t": time.time(), "user": user})
            self._start(user)
        return None

    def decide(self, approve: bool, user: str) -> str | None:
        with self.lock:
            if not self.pending or self.running:
                return "nothing waits for a decision"
            c = self.queue.pop(0)
            self.pending = None
            if approve:
                self._audit(user, c["name"], c["input"], "approved")
                self._run(c)
            else:
                self._audit(user, c["name"], c["input"], "rejected")
                self.items.append({"role": "tool", "id": c["id"], "name": c["name"], "error": True,
                                   "result": "the operator rejected this; ask what they want instead"})
            self._start(user)
        return None

    def stop(self):
        with self.lock:
            self.token = None
            self.running = False
            for c in self.queue:
                self.items.append({"role": "tool", "id": c["id"], "name": c["name"], "error": True, "result": "stopped by the operator"})
            self.queue, self.pending = [], None
            self._save()

    def reset(self):
        self.stop()
        with self.lock:
            self.items, self.error = [], None
            self._save()

    def _run(self, c: dict):
        fn = self.tools[c["name"]][0]
        try:
            r = fn(c["input"] or {})
            res, err = (r if isinstance(r, str) else json.dumps(r, default=str)), False
        except Exception as e:  # a tool's failure is the model's to read, not the server's
            res, err = f"error: {e}", True
        if len(res) > MAX_RESULT:
            res = res[:MAX_RESULT] + f"\n[cut at {MAX_RESULT} characters]"
        self.items.append({"role": "tool", "id": c["id"], "name": c["name"], "result": res, "error": err, "t": time.time()})

    def _start(self, user: str):
        self.running, self.error = True, None
        self.token = token = object()
        self._save()
        threading.Thread(target=self._loop, args=(token, user), daemon=True).start()

    def _loop(self, token: object, user: str):
        cfg = load_cfg(self.cfg_file)
        tools = [{"name": n, "description": t[1], "params": t[2]} for n, t in self.tools.items()]
        try:
            for _ in range(MAX_STEPS):
                # the calls left of the last answer first: one that needs approval stops the loop
                while self.queue:
                    if self.token is not token:
                        return
                    c = self.queue[0]
                    if c["name"] not in self.tools:
                        self.queue.pop(0)
                        self.items.append({"role": "tool", "id": c["id"], "name": c["name"], "error": True, "result": "error: no such tool"})
                        continue
                    if self.tools[c["name"]][3](c["input"] or {}):
                        with self.lock:
                            self.pending = {"id": str(uuid.uuid4()), "tool": c["name"], "input": c["input"], "t": time.time()}
                            self.running = False
                            self._save()
                        return
                    self.queue.pop(0)
                    self._run(c)
                    self._save()
                if self.items and self.items[-1]["role"] == "assistant" and not self.items[-1]["calls"]:
                    break
                item = complete(cfg, self.system, self.items, tools)
                if self.token is not token:
                    return
                item["t"] = time.time()
                self.items.append(item)
                self.queue = list(item["calls"])
                self._save()
                if not item["calls"]:
                    break
        except LLMError as e:
            self.error = str(e)
        except Exception as e:  # noqa: BLE001 — keep the server up, show the operator what broke
            self.error = f"{type(e).__name__}: {e}"
        finally:
            if self.token is token:
                with self.lock:
                    self.running = False
                    self._save()
