#!/usr/bin/env python3
"""
ws_debug.py — IoT-node websocket debugger / smoke tester.

What this is for
----------------
The ESP32 firmware in this project exposes a JSON-RPC websocket on
ws://<ip>:81/. This script is the bench tool for poking it from a
laptop while you watch the serial monitor — i.e. when you suspect the
websocket is misbehaving and want to know:

  - Is the device reachable at all? (TCP + WS handshake)
  - Does it answer JSON-RPC correctly? (getStatus / scanNetworks / setWifi)
  - Does it stay up under load and idle?
  - When it disconnects, who closed it and with what code?

Designed by an embedded dev who has been burned by AsyncTCP enough times
to want timestamps, close codes, and per-frame logging on every run.

Usage
-----
    pip install websockets

    # Quick liveness probe
    python tools/ws_debug.py --host 192.168.4.1 status

    # Run the full smoke suite (recommended for CI / bring-up)
    python tools/ws_debug.py --host 192.168.4.1 smoke

    # Idle-hold for N seconds, watching for unsolicited disconnects
    python tools/ws_debug.py --host 192.168.4.1 hold --seconds 120

    # Hammer with N parallel getStatus calls
    python tools/ws_debug.py --host 192.168.4.1 stress --count 200

    # Provision (CAREFUL — this reboots the device)
    python tools/ws_debug.py --host 192.168.4.1 set-wifi --ssid HomeNet --password hunter2

    # Interactive REPL — type 'help' once connected
    python tools/ws_debug.py --host 192.168.4.1 repl

The script never prints raw bytes silently; every frame, ping/pong and
close gets a timestamped log line.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import signal
import sys
import time
from contextlib import asynccontextmanager
from dataclasses import dataclass, field
from typing import Any

# The 'websockets' import is deferred into _import_websockets() so that
# `--help` works in environments where the package isn't installed yet.
websockets = None  # type: ignore[assignment]
WebSocketClientProtocol = Any  # type: ignore[assignment,misc]
ConnectionClosed = Exception  # type: ignore[assignment,misc]
ConnectionClosedError = Exception  # type: ignore[assignment,misc]
ConnectionClosedOK = Exception  # type: ignore[assignment,misc]


def _import_websockets() -> None:
    global websockets, WebSocketClientProtocol
    global ConnectionClosed, ConnectionClosedError, ConnectionClosedOK
    try:
        import websockets as _ws
        from websockets.client import WebSocketClientProtocol as _WSCP
        from websockets.exceptions import (
            ConnectionClosed as _CC,
            ConnectionClosedError as _CCE,
            ConnectionClosedOK as _CCO,
        )
    except ImportError:
        sys.stderr.write(
            "ERROR: the 'websockets' package is required.\n"
            "       pip install websockets\n"
        )
        sys.exit(2)
    websockets = _ws
    WebSocketClientProtocol = _WSCP  # type: ignore[misc]
    ConnectionClosed = _CC  # type: ignore[misc]
    ConnectionClosedError = _CCE  # type: ignore[misc]
    ConnectionClosedOK = _CCO  # type: ignore[misc]


# --------------------------------------------------------------------------- #
# Logging                                                                     #
# --------------------------------------------------------------------------- #

LOG_FORMAT = "%(asctime)s.%(msecs)03d %(levelname)-5s %(message)s"
DATE_FORMAT = "%H:%M:%S"

log = logging.getLogger("ws_debug")


def configure_logging(verbose: bool) -> None:
    logging.basicConfig(
        level=logging.DEBUG if verbose else logging.INFO,
        format=LOG_FORMAT,
        datefmt=DATE_FORMAT,
    )
    # Mute the websockets library's own DEBUG noise unless very verbose.
    logging.getLogger("websockets").setLevel(logging.INFO if verbose else logging.WARNING)


# --------------------------------------------------------------------------- #
# RPC client                                                                  #
# --------------------------------------------------------------------------- #

@dataclass
class Stats:
    sent: int = 0
    received: int = 0
    errors: int = 0
    rtt_ms: list[float] = field(default_factory=list)
    closes: list[tuple[int, str]] = field(default_factory=list)

    def summary(self) -> str:
        if self.rtt_ms:
            avg = sum(self.rtt_ms) / len(self.rtt_ms)
            mn, mx = min(self.rtt_ms), max(self.rtt_ms)
            srt = sorted(self.rtt_ms)
            p50 = srt[len(srt) // 2]
            p95 = srt[int(len(srt) * 0.95)]
            rtt = f"avg={avg:.1f}ms p50={p50:.1f}ms p95={p95:.1f}ms min={mn:.1f}ms max={mx:.1f}ms"
        else:
            rtt = "no RTT samples"
        return (
            f"sent={self.sent} recv={self.received} err={self.errors} "
            f"closes={len(self.closes)} {rtt}"
        )


class RpcClient:
    """Tiny JSON-RPC 2.0 client over a websockets connection."""

    def __init__(self, ws: WebSocketClientProtocol, stats: Stats) -> None:
        self.ws = ws
        self.stats = stats
        self._next_id = 1
        self._pending: dict[int, asyncio.Future[Any]] = {}
        self._reader_task: asyncio.Task[None] | None = None

    async def start(self) -> None:
        self._reader_task = asyncio.create_task(self._read_loop(), name="ws-reader")

    async def stop(self) -> None:
        if self._reader_task and not self._reader_task.done():
            self._reader_task.cancel()
            try:
                await self._reader_task
            except (asyncio.CancelledError, ConnectionClosed):
                pass

    async def _read_loop(self) -> None:
        try:
            async for raw in self.ws:
                self.stats.received += 1
                if isinstance(raw, bytes):
                    log.warning("Unexpected binary frame (%d bytes): %r", len(raw), raw[:64])
                    continue
                log.debug("<-- %s", raw)
                try:
                    msg = json.loads(raw)
                except json.JSONDecodeError as e:
                    log.error("Bad JSON from device: %s — raw=%r", e, raw)
                    self.stats.errors += 1
                    continue
                rpc_id = msg.get("id")
                fut = self._pending.pop(rpc_id, None) if rpc_id is not None else None
                if fut and not fut.done():
                    fut.set_result(msg)
                else:
                    # Unsolicited push (none defined yet, but log it).
                    log.info("Unsolicited message: %s", msg)
        except ConnectionClosedOK as e:
            log.info("Connection closed cleanly: code=%s reason=%r", e.code, e.reason)
            self.stats.closes.append((e.code, e.reason or ""))
        except ConnectionClosedError as e:
            log.error("Connection closed with error: code=%s reason=%r", e.code, e.reason)
            self.stats.closes.append((e.code, e.reason or ""))
            self.stats.errors += 1
        except asyncio.CancelledError:
            raise
        except Exception as e:
            log.exception("Reader crashed: %s", e)
            self.stats.errors += 1
        finally:
            # Wake any pending callers so they don't hang forever.
            for fut in self._pending.values():
                if not fut.done():
                    fut.set_exception(ConnectionClosed(rcvd=None, sent=None))
            self._pending.clear()

    async def call(self, method: str, params: dict[str, Any] | None = None,
                   timeout: float = 10.0) -> dict[str, Any]:
        rpc_id = self._next_id
        self._next_id += 1
        request = {"jsonrpc": "2.0", "method": method, "id": rpc_id}
        if params is not None:
            request["params"] = params
        body = json.dumps(request, separators=(",", ":"))

        loop = asyncio.get_running_loop()
        fut: asyncio.Future[Any] = loop.create_future()
        self._pending[rpc_id] = fut

        t0 = time.perf_counter()
        log.debug("--> %s", body)
        try:
            await self.ws.send(body)
            self.stats.sent += 1
        except ConnectionClosed:
            self._pending.pop(rpc_id, None)
            raise

        try:
            response = await asyncio.wait_for(fut, timeout=timeout)
        except asyncio.TimeoutError:
            self._pending.pop(rpc_id, None)
            self.stats.errors += 1
            raise RuntimeError(f"timeout waiting for {method} (id={rpc_id})")

        rtt = (time.perf_counter() - t0) * 1000.0
        self.stats.rtt_ms.append(rtt)
        log.info("RPC %s id=%d in %.1fms", method, rpc_id, rtt)
        if "error" in response:
            self.stats.errors += 1
            err = response["error"]
            raise RuntimeError(f"{method} returned error: {err}")
        return response.get("result", {})


# --------------------------------------------------------------------------- #
# Connection helper                                                           #
# --------------------------------------------------------------------------- #

@asynccontextmanager
async def connect(host: str, port: int, path: str, stats: Stats):
    url = f"ws://{host}:{port}{path}"
    log.info("Connecting to %s ...", url)
    t0 = time.perf_counter()
    try:
        ws = await websockets.connect(
            url,
            # Browser-style ping is the *client* sending pings to *us*. The
            # firmware now sends server-side pings too via keepAlivePeriod —
            # we still ping from here so we exercise both directions.
            ping_interval=10,
            ping_timeout=15,
            close_timeout=5,
            max_size=2 ** 20,
            open_timeout=10,
        )
    except OSError as e:
        log.error("Could not reach %s: %s", url, e)
        raise
    log.info("Handshake OK in %.1fms (subprotocol=%s)",
             (time.perf_counter() - t0) * 1000.0, ws.subprotocol)

    client = RpcClient(ws, stats)
    await client.start()
    try:
        yield client
    finally:
        await client.stop()
        try:
            await ws.close()
        except Exception:
            pass


# --------------------------------------------------------------------------- #
# Commands                                                                    #
# --------------------------------------------------------------------------- #

async def cmd_status(args: argparse.Namespace) -> int:
    stats = Stats()
    async with connect(args.host, args.port, args.path, stats) as rpc:
        result = await rpc.call("getStatus")
        print(json.dumps(result, indent=2))
    log.info("Stats: %s", stats.summary())
    return 0


async def cmd_scan(args: argparse.Namespace) -> int:
    stats = Stats()
    async with connect(args.host, args.port, args.path, stats) as rpc:
        # Scan can take ~3s on ESP32 — give it room.
        result = await rpc.call("scanNetworks", timeout=15.0)
        nets = result.get("networks", [])
        nets.sort(key=lambda n: n.get("rssi", -999), reverse=True)
        print(f"Found {len(nets)} networks:")
        for n in nets:
            print(f"  {n.get('rssi'):>4} dBm  {n.get('encryption','?'):>7}  {n.get('ssid','')!r}")
    log.info("Stats: %s", stats.summary())
    return 0


async def cmd_set_wifi(args: argparse.Namespace) -> int:
    if not args.yes:
        sys.stderr.write(
            "WARNING: setWifi will save credentials and reboot the device.\n"
            "         Re-run with --yes to confirm.\n"
        )
        return 2
    stats = Stats()
    async with connect(args.host, args.port, args.path, stats) as rpc:
        result = await rpc.call(
            "setWifi",
            {"ssid": args.ssid, "password": args.password or ""},
        )
        print(json.dumps(result, indent=2))
    log.info("Device should be rebooting now. Stats: %s", stats.summary())
    return 0


async def cmd_hold(args: argparse.Namespace) -> int:
    """Connect, sit idle, and report any disconnect events.

    This is the test for the 'mysterious disconnect' bug — if the link
    is healthy and keep-alive pings are working, this should run forever.
    """
    stats = Stats()
    deadline = time.monotonic() + args.seconds
    async with connect(args.host, args.port, args.path, stats) as rpc:
        log.info("Holding connection idle for %ds (Ctrl-C to abort) ...", args.seconds)
        next_poll = 0.0
        while time.monotonic() < deadline:
            now = time.monotonic()
            if args.poll_interval > 0 and now >= next_poll:
                try:
                    await rpc.call("getStatus", timeout=5.0)
                except Exception as e:
                    log.error("Poll failed: %s", e)
                    return 1
                next_poll = now + args.poll_interval
            await asyncio.sleep(0.5)
            if rpc.ws.closed:
                log.error("Connection closed during hold (after %.1fs)",
                          args.seconds - (deadline - time.monotonic()))
                log.info("Stats: %s", stats.summary())
                return 1
    log.info("Hold complete. Stats: %s", stats.summary())
    return 0


async def cmd_stress(args: argparse.Namespace) -> int:
    """Pipeline N getStatus calls and measure RTT distribution."""
    stats = Stats()
    async with connect(args.host, args.port, args.path, stats) as rpc:
        log.info("Firing %d getStatus calls (concurrency=%d) ...",
                 args.count, args.concurrency)
        sem = asyncio.Semaphore(args.concurrency)

        async def one(_i: int) -> None:
            async with sem:
                try:
                    await rpc.call("getStatus", timeout=10.0)
                except Exception as e:
                    log.warning("Call failed: %s", e)

        t0 = time.perf_counter()
        await asyncio.gather(*(one(i) for i in range(args.count)))
        elapsed = time.perf_counter() - t0
        rate = args.count / elapsed if elapsed > 0 else float("inf")
        log.info("Done in %.2fs (%.1f req/s)", elapsed, rate)
    log.info("Stats: %s", stats.summary())
    return 0 if stats.errors == 0 else 1


async def cmd_smoke(args: argparse.Namespace) -> int:
    """End-to-end smoke test. Exit 0 means the firmware is healthy."""
    stats = Stats()
    failures: list[str] = []

    async with connect(args.host, args.port, args.path, stats) as rpc:
        # 1. getStatus
        log.info("[smoke 1/4] getStatus")
        try:
            status = await rpc.call("getStatus")
            for required in ("mode", "ip", "device"):
                if required not in status:
                    failures.append(f"getStatus missing field: {required}")
            log.info("    mode=%s ip=%s device=%s",
                     status.get("mode"), status.get("ip"), status.get("device"))
        except Exception as e:
            failures.append(f"getStatus raised: {e}")

        # 2. unknown method (should return -32601)
        log.info("[smoke 2/4] unknown method (expect -32601)")
        try:
            await rpc.call("definitelyNotAMethod")
            failures.append("unknown method did not return error")
        except RuntimeError as e:
            if "-32601" not in str(e):
                failures.append(f"unknown method wrong code: {e}")
            else:
                log.info("    OK — got expected -32601")

        # 3. scanNetworks (don't fail the suite if no networks visible)
        log.info("[smoke 3/4] scanNetworks")
        try:
            scan = await rpc.call("scanNetworks", timeout=15.0)
            log.info("    found %d networks", len(scan.get("networks", [])))
        except Exception as e:
            failures.append(f"scanNetworks raised: {e}")

        # 4. After the scan, the link must still be alive — this is the
        # regression check for the WiFi-mode-flip disconnect bug.
        log.info("[smoke 4/4] post-scan liveness")
        try:
            await rpc.call("getStatus", timeout=5.0)
            log.info("    OK — link survived scan")
        except Exception as e:
            failures.append(f"post-scan getStatus failed: {e}  "
                            f"(this is the WiFi-mode-flip regression!)")

    log.info("Stats: %s", stats.summary())
    if failures:
        log.error("SMOKE FAILED — %d issue(s):", len(failures))
        for f in failures:
            log.error("  - %s", f)
        return 1
    log.info("SMOKE PASSED")
    return 0


async def cmd_repl(args: argparse.Namespace) -> int:
    stats = Stats()
    async with connect(args.host, args.port, args.path, stats) as rpc:
        loop = asyncio.get_running_loop()
        print("Connected. Commands: status / scan / call <method> [json-params] / quit")
        while True:
            try:
                line = await loop.run_in_executor(None, sys.stdin.readline)
            except (KeyboardInterrupt, EOFError):
                break
            if not line:
                break
            line = line.strip()
            if not line:
                continue
            if line in ("quit", "exit", "q"):
                break
            try:
                if line == "status":
                    print(json.dumps(await rpc.call("getStatus"), indent=2))
                elif line == "scan":
                    print(json.dumps(await rpc.call("scanNetworks", timeout=15.0), indent=2))
                elif line.startswith("call "):
                    rest = line[5:].strip()
                    parts = rest.split(None, 1)
                    method = parts[0]
                    params = json.loads(parts[1]) if len(parts) > 1 else None
                    print(json.dumps(await rpc.call(method, params), indent=2))
                else:
                    print("Unknown. Try: status | scan | call <method> [json] | quit")
            except Exception as e:
                print(f"ERROR: {e}")
    log.info("Stats: %s", stats.summary())
    return 0


# --------------------------------------------------------------------------- #
# Argparse + entry point                                                      #
# --------------------------------------------------------------------------- #

def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="ws_debug",
        description="Debugger / smoke tester for the IoT-node JSON-RPC websocket.",
    )
    p.add_argument("--host", required=True, help="Device IP or mDNS name (e.g. 192.168.4.1 or iotnode_xxxx.local)")
    p.add_argument("--port", type=int, default=81, help="WebSocket port (default: 81)")
    p.add_argument("--path", default="/", help="WebSocket path (default: /)")
    p.add_argument("-v", "--verbose", action="store_true", help="Show every frame and library debug logs")

    sub = p.add_subparsers(dest="command", required=True)

    sub.add_parser("status", help="Single getStatus call")
    sub.add_parser("scan", help="Single scanNetworks call")

    sw = sub.add_parser("set-wifi", help="Save credentials and reboot device")
    sw.add_argument("--ssid", required=True)
    sw.add_argument("--password", default="")
    sw.add_argument("--yes", action="store_true", help="Required confirmation")

    h = sub.add_parser("hold", help="Hold connection idle and watch for disconnects")
    h.add_argument("--seconds", type=int, default=120)
    h.add_argument("--poll-interval", type=float, default=0.0,
                   help="If >0, send getStatus every N seconds during the hold")

    s = sub.add_parser("stress", help="Burst many calls and measure RTT")
    s.add_argument("--count", type=int, default=100)
    s.add_argument("--concurrency", type=int, default=4)

    sub.add_parser("smoke", help="End-to-end smoke test (run after every flash)")
    sub.add_parser("repl", help="Interactive prompt")

    return p


HANDLERS = {
    "status": cmd_status,
    "scan": cmd_scan,
    "set-wifi": cmd_set_wifi,
    "hold": cmd_hold,
    "stress": cmd_stress,
    "smoke": cmd_smoke,
    "repl": cmd_repl,
}


def main() -> int:
    args = build_parser().parse_args()
    configure_logging(args.verbose)
    _import_websockets()

    handler = HANDLERS[args.command]

    # Make Ctrl-C clean.
    loop = asyncio.new_event_loop()
    asyncio.set_event_loop(loop)
    main_task = loop.create_task(handler(args))

    def _cancel(*_a: Any) -> None:
        if not main_task.done():
            main_task.cancel()

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            loop.add_signal_handler(sig, _cancel)
        except NotImplementedError:
            # Windows
            signal.signal(sig, _cancel)

    try:
        return loop.run_until_complete(main_task)
    except asyncio.CancelledError:
        log.info("Interrupted.")
        return 130
    except Exception as e:
        log.error("%s", e)
        return 1
    finally:
        try:
            loop.run_until_complete(loop.shutdown_asyncgens())
        finally:
            loop.close()


if __name__ == "__main__":
    raise SystemExit(main())
