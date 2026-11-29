#!/usr/bin/env python3
"""
Zero-token local soak-test watchdog for WoW Guild Adventure (P1.3).

Polls the local-only DebugHttpServer (127.0.0.1:<port>, enabled via
GuildAdventure.DebugHttp.Port in mod_guild_adventure.conf) and watches all
online bots for deaths, oscillation breaks, server-recorded incidents,
level-ups, and long standstills. Whenever an anomaly happens, fetches the
bot's full Black Box JSON (/debug/bot/<guid>/blackbox) and saves it to
--out-dir for post-mortem inspection.

Example:
    python tools/analysis/watch_bots.py --port 8089 --interval 10 --out-dir _work/blackboxes
"""

from __future__ import annotations

import argparse
import json
import math
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime
from pathlib import Path
from typing import Any


def http_get_json(base_url: str, path: str, timeout: float = 5.0) -> Any:
    url = f"{base_url.rstrip('/')}{path}"
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8", errors="replace"))


def save_blackbox(base_url: str, out_dir: Path, guid: int, bot_name: str, reason: str) -> Path | None:
    try:
        data = http_get_json(base_url, f"/debug/bot/{guid}/blackbox", timeout=10.0)
    except Exception as exc:
        print(f"  [!] failed to fetch blackbox for {bot_name} ({guid}): {exc}", file=sys.stderr)
        return None
    out_dir.mkdir(parents=True, exist_ok=True)
    ts = datetime.now().strftime("%Y%m%d_%H%M%S")
    safe_name = "".join(c if c.isalnum() or c in "-_" else "_" for c in bot_name)
    safe_reason = "".join(c if c.isalnum() or c in "-_" else "_" for c in reason)
    target = out_dir / f"{ts}_{safe_name}_{safe_reason}.json"
    target.write_text(json.dumps(data, indent=2), encoding="utf-8")
    return target


def main() -> int:
    parser = argparse.ArgumentParser(description="Zero-token local soak-test watchdog for WoW Guild Adventure.")
    parser.add_argument("--host", default="127.0.0.1", help="Debug HTTP host (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8089, help="GuildAdventure.DebugHttp.Port (default: 8089)")
    parser.add_argument("--interval", type=float, default=10.0, help="Poll interval in seconds (default: 10)")
    parser.add_argument("--stuck-secs", type=float, default=180.0, help="Alert if a bot moves <8 yd for this long (default: 180)")
    parser.add_argument("--duration", type=float, default=0.0, help="Stop cleanly after N seconds (0 = run until Ctrl+C)")
    parser.add_argument("--out-dir", type=Path, default=Path("_work/blackboxes"), help="Directory for saved blackbox JSON dumps")
    parser.add_argument("--stop-on-alert", action="store_true", help="Exit with status 2 on the first death/oscillation/stuck alert")
    args = parser.parse_args()

    base_url = f"http://{args.host}:{args.port}"
    print(f"[watch] connecting to {base_url} (interval={args.interval}s, stuck={args.stuck_secs}s, out={args.out_dir})")

    try:
        health = http_get_json(base_url, "/debug/health")
        print(f"[watch] healthy: guilds={health.get('guilds', 0)} online_bots={health.get('online_bots', 0)}")
    except Exception as exc:
        print(f"[watch] cannot reach {base_url}/debug/health: {exc}", file=sys.stderr)
        print("        Ensure GuildAdventure.DebugHttp.Port is set in mod_guild_adventure.conf.", file=sys.stderr)
        return 1

    last_seq = 0
    try:
        initial = http_get_json(base_url, "/debug/incidents?limit=100")
        for inc in initial.get("incidents", []):
            last_seq = max(last_seq, int(inc.get("seq", 0)))
    except Exception:
        pass

    bot_state: dict[int, dict[str, Any]] = {}
    started_at = time.monotonic()
    alerts = 0

    try:
        while True:
            now = time.monotonic()
            ts_str = datetime.now().strftime("%H:%M:%S")
            try:
                bots_payload = http_get_json(base_url, "/debug/bots")
                incidents_payload = http_get_json(base_url, "/debug/incidents?limit=50")
            except urllib.error.URLError as exc:
                print(f"[{ts_str}] [!] server unreachable: {exc}", file=sys.stderr)
                time.sleep(args.interval)
                continue

            # 1. Server-recorded incidents (deaths, oscillation breaks, stuck timeouts)
            for inc in incidents_payload.get("incidents", []):
                seq = int(inc.get("seq", 0))
                if seq <= last_seq:
                    continue
                last_seq = seq
                kind = inc.get("kind", "unknown")
                tag = inc.get("autoTag", "")
                name = inc.get("botName", "?")
                guid = int(inc.get("guid", 0))
                print(f"[{ts_str}] [INCIDENT #{seq}] {name} lv{inc.get('level')} {kind}/{tag} in {inc.get('zoneName')}: {inc.get('summary')}")
                if guid:
                    saved = save_blackbox(base_url, args.out_dir, guid, name, f"{kind}_{tag}")
                    if saved:
                        print(f"           blackbox -> {saved}")
                alerts += 1
                if args.stop_on_alert:
                    return 2

            # 2. Per-bot progress, level-up, and standstill detection
            for bot in bots_payload.get("bots", []):
                guid = int(bot["guid"])
                name = bot["name"]
                level = int(bot["level"])
                deaths = int(bot["deaths"])
                osc = int(bot["oscBreaks"])
                x, y = float(bot["x"]), float(bot["y"])
                map_id = int(bot["map"])
                task = bot.get("task", "none")
                order = bot.get("order", "NONE")
                alive = bool(bot.get("alive", True))
                resting = bool(bot.get("resting", False))

                prev = bot_state.get(guid)
                if prev is None:
                    bot_state[guid] = {
                        "level": level,
                        "deaths": deaths,
                        "osc": osc,
                        "map": map_id,
                        "anchor_x": x,
                        "anchor_y": y,
                        "anchor_t": now,
                        "stuck_alerted": False,
                    }
                    continue

                if level > prev["level"]:
                    print(f"[{ts_str}] [LEVEL] {name} reached level {level} in {bot.get('zoneName')} (deaths={deaths})")
                    prev["level"] = level

                if deaths > prev["deaths"]:
                    prev["deaths"] = deaths

                if osc > prev["osc"]:
                    prev["osc"] = osc

                moved = (map_id != prev["map"]) or (math.hypot(x - prev["anchor_x"], y - prev["anchor_y"]) >= 8.0)
                exempt = (not alive) or resting or order in ("IDLE", "HOLD", "FOLLOW") or task in ("hold", "none", "fish")
                if moved or exempt:
                    prev["map"] = map_id
                    prev["anchor_x"] = x
                    prev["anchor_y"] = y
                    prev["anchor_t"] = now
                    prev["stuck_alerted"] = False
                elif not prev["stuck_alerted"] and (now - prev["anchor_t"]) >= args.stuck_secs:
                    prev["stuck_alerted"] = True
                    stalled_s = int(now - prev["anchor_t"])
                    print(
                        f"[{ts_str}] [STUCK] {name} lv{level} immobile for {stalled_s}s at ({x:.0f},{y:.0f}) "
                        f"map {map_id} ({bot.get('zoneName')}) task={task} why='{bot.get('why', '')}'"
                    )
                    saved = save_blackbox(base_url, args.out_dir, guid, name, f"watchdog_stuck_{stalled_s}s")
                    if saved:
                        print(f"           blackbox -> {saved}")
                    alerts += 1
                    if args.stop_on_alert:
                        return 2

            if args.duration > 0 and (now - started_at) >= args.duration:
                print(f"[watch] duration {args.duration:.0f}s reached cleanly (alerts={alerts}).")
                return 0

            time.sleep(args.interval)
    except KeyboardInterrupt:
        print(f"\n[watch] stopped by user (alerts={alerts}).")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
