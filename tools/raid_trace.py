"""Stream a local bt-trace, split pulls and export evidence for raid review."""

import argparse
import gzip
import json
import math
import sys
from collections import Counter, defaultdict, deque
from pathlib import Path

# A defender's Plague (26557) keeps ticking every three seconds after combat.
# Keep the tail in the same pull. Explicit wipes, resets and instance changes still split immediately.
GRACE_MS = 3500
WINDOW_MS = 15000
TRANSPORT = {"entry", "exit"}


def records(path):
    opener = gzip.open if str(path).lower().endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8-sig") as src:
        for i, line in enumerate(src, 1):
            try:
                row = json.loads(line)
            except json.JSONDecodeError:
                # A crash can leave a torn final line. Keep all earlier evidence.
                if not line.endswith("\n"):
                    yield {"k": "torn"}
                    return
                raise ValueError(f"invalid JSON on line {i}") from None
            # Legacy server events used "v" twice for the version and numeric payload.
            if isinstance(row, dict) and row.get("k") == "event" and line.count('"v":') == 2:
                row["value"], row["v"] = row["v"], 1
            if (not isinstance(row, dict) or row.get("v") != 1 or not isinstance(row.get("t"), int)
                    or not isinstance(row.get("k"), str) or row["t"] < 0):
                raise ValueError(f"invalid bt-trace v1 record on line {i}")
            yield row


def compact(row, keys):
    return {k: row[k] for k in keys.split() if k in row}


class Pull:
    def __init__(self, number, t, history, instance):
        self.number = number
        self.start = self.last = t
        self.history = history
        self.instance = instance
        self.bosses = set()
        self.kills = set()
        self.kill_times = {}
        self.aid_events = []
        self.credits = set()
        self.stats = defaultdict(Counter)
        self.spells = defaultdict(lambda: defaultdict(Counter))
        self.damage_by_target = defaultdict(Counter)
        self.frames = 0
        self.previous = {}
        self.deaths = []
        self.end_reason = ""
        self.aids = Counter()
        self.blizzard = {}
        self.blizzard_until = 0
        self.gaps = 0
        self.flags = set()
        self.markers = []
        self.targets = {}
        self.last_frame = None

    def sample_interval(self, now, interval):
        dt = 0 if self.last_frame is None else now - self.last_frame
        self.last_frame = now
        if dt > 2 * interval:
            self.gaps += 1
            self.flags.add("sampling_gap")
        return dt

    def frame(self, row, bosses, interval):
        dt = self.sample_interval(row["t"], interval)
        self.frames += 1
        if row.get("overflow"):
            self.flags.add("mob_overflow")
        for mob in row["mobs"]:
            if mob.get("cb") and mob["g"] in bosses:
                self.bosses.add(bosses[mob["g"]])
        for bot in row["bots"]:
            g = bot["g"]
            prev = self.previous.get(g)
            self.previous[g] = bot
            stat = self.stats[g]
            if bot.get("al") and bot.get("cb") and bot.get("pt") == 0 and bot.get("mpw") and "pw" in bot:
                stat["min_mana"] = min(stat.get("min_mana", bot["pw"]), bot["pw"])
                pct = round(100 * bot["pw"] / bot["mpw"], 2)
                stat["min_mana_pct"] = min(stat.get("min_mana_pct", pct), pct)
            if bot.get("tg") and bot.get("cb"):
                if self.targets.get(g, bot["tg"]) != bot["tg"]:
                    stat["target_changes"] += 1
                self.targets[g] = bot["tg"]
            if not prev or not 0 < dt <= 2 * interval or not prev.get("al") or not prev.get("cb"):
                continue
            stat["observed_ms"] += dt
            if (15727 in self.bosses and prev.get("map") == bot.get("map") == 531 and
                    bot.get("instance") == prev.get("instance") and bot.get("al")):
                # The stomach is below the room. A return is a position transition,
                # independent of whether the acid aura was actually removed.
                inside, was_inside = bot["z"] < 0, prev["z"] < 0
                if was_inside:
                    stat["stomach_ms"] += dt
                if inside != was_inside:
                    key = "stomach_enter" if inside else "stomach_return"
                    stat[key] += 1
                    self.markers.append(dict(t=row["t"], ev=key, a=g))
            if prev.get("fr"):
                stat["ground_exposure_ms"] += dt
            if prev.get("cs"):
                stat["casting_ms"] += dt
            if prev.get("mv"):
                stat["moving_ms"] += dt
            if prev.get("los") is False:
                stat["target_out_of_los_ms"] += dt
            if prev.get("pt") == 0 and prev.get("mpw") and "pw" in prev:
                stat["observed_mana_ms"] += dt
                if prev["pw"] * 10 < prev["mpw"]:
                    stat["low_mana_ms"] += dt
                if prev["pw"] == 0:
                    stat["zero_mana_ms"] += dt
            if bot.get("al") and bot.get("instance") == prev.get("instance"):
                stat["distance_yd"] += math.hypot(bot["x"] - prev["x"], bot["y"] - prev["y"])

    def event(self, row, party, owners, bosses):
        ev = row.get("ev")
        a, b = row.get("a"), row.get("b")
        n, extra = row.get("n", 0), row.get("extra", 0)
        if ev in ("boss_engaged", "reset", "history_credit", "wipe") and extra:
            self.history = extra
        if ev in ("boss_engaged", "engage", "reset", "evade", "unit_death", "history_credit",
                  "swap_request", "kick_request", "tranq_request", "readiness", "interrupt", "dispel",
                  "boss_kill", "swap_inferred", "wipe"):
            if ev != "engage" or a in bosses:
                self.markers.append(compact(row, "t ev a b n extra value why spell"))
        if ev == "boss_engaged":
            self.bosses.add(n)
        if ev == "engage" and a in bosses:
            self.bosses.add(bosses[a])
        if ev == "boss_kill" and a in bosses:
            self.kills.add(bosses[a])
            self.kill_times.setdefault(bosses[a], row["t"])
        if ev == "unit_death" and b in bosses:
            self.kills.add(bosses[b])
            self.kill_times.setdefault(bosses[b], row["t"])
        if ev == "history_credit":
            self.credits.add(n)
        if ev == "assistance":
            self.aids[row["why"]] += 1
            self.aid_events.append((row["t"], row["why"]))
        if ev in ("wipe", "reset") or (ev == "evade" and bosses.get(a) in self.bosses):
            self.end_reason = ev
        if row["k"] == "action":
            self.stats[row["g"]]["action_" + row["res"].lower()] += row.get("n", 1)
            return
        if ev == "mana_item" and a in party and row.get("flags") in (3, 4, 6, 7):
            result = "consumed" if row["flags"] in (3, 6) else "unchanged"
            self.stats[a][f"mana_item_{row.get('detail', 0)}_{result}"] += 1
        # Count landed Innervate auras separately from spell attempts. Count
        # successful item and totem completions once, never their triggered ticks.
        if ev == "aura" and row.get("spell") == 29166 and b in party:
            self.stats[b]["innervates_received"] += 1
            self.markers.append(dict(t=row["t"], ev="Innervate", a=a, b=b, spell=29166))
        # The Mana Tide script casts 39609 once on each eligible party
        # member. This shows pulse targets, not the net mana after caps.
        if ev == "cast" and row.get("spell") == 39609 and b in party:
            self.stats[b]["mana_tide_pulses"] += 1
        if ev == "finish" and n and a in party:
            item = {11903: "mana_potion", 17530: "mana_potion", 17531: "mana_potion",
                    16666: "demonic_rune", 27869: "dark_rune", 16190: "mana_tide"}.get(row.get("spell"))
            if item:
                self.stats[a][item] += 1
                self.markers.append(dict(t=row["t"], ev=item, a=a, spell=row["spell"]))
        # Twin Blizzard. The aura reports the remaining lifetime of its dynamic
        # object. Count another entry only after a removal and with the same expiry.
        if row.get("spell") == 26607 and a and b in party:
            key = a, b
            seen = self.blizzard.get(key)
            if ev == "aura" and extra > 0:
                expires = row["t"] + extra
                self.blizzard_until = max(self.blizzard_until, expires)
                same = seen and abs(expires - seen[0]) <= 100
                if not same:
                    self.stats[b]["blizzard_fields"] += 1
                elif seen[1] and row["t"] < seen[0]:
                    self.stats[b]["blizzard_reentries"] += 1
                self.blizzard[key] = (expires, False)
            elif ev == "aura_end" and seen:
                self.blizzard[key] = (seen[0], True)
            elif ev == "damage":
                self.stats[b]["blizzard_ticks"] += 1
                self.stats[b]["blizzard_damage"] += min(n, extra)
        if ev == "damage" and b in party:
            self.stats[b]["incoming"] += min(n, extra)
            mechanic = {26134: "eye_beam", 26029: "dark_glare", 26143: "eye_flay",
                        26476: "digestive_acid", 26478: "giant_rupture"}.get(row.get("spell"))
            if mechanic:
                self.stats[b][mechanic + "_hits"] += 1
                self.stats[b][mechanic + "_damage"] += min(n, extra)
            self.stats[b]["overkill"] += max(0, n - extra)
        source = owners.get(a, a)
        if source not in party:
            return
        stat = self.stats[source]
        spell = str(row.get("spell", 0))
        if ev == "damage" and b and b not in party and b not in owners:
            amount = min(n, extra)
            stat["damage"] += amount
            self.damage_by_target[source][b] += amount
            if b in bosses:
                stat["boss_damage"] += amount
            if source != a:
                stat["pet_damage"] += amount
            self.spells[source][spell]["damage"] += amount
        elif ev in ("heal", "hot"):
            stat["healing"] += extra
            stat["heal_absorb"] += row.get("detail", 0)
            stat["overheal"] += max(0, n - extra - row.get("detail", 0))
            self.spells[source][spell]["healing"] += extra
        elif ev == "shield":
            stat["absorbed"] += n
            self.spells[source][spell]["absorbed"] += n
        elif ev in ("interrupt", "dispel", "cancel", "cast_failed", "gcd", "cast"):
            stat[ev] += 1
            self.spells[source][spell][ev] += 1
        elif ev in ("claim", "move"):
            stat[ev + "_" + row["why"]] += 1

    def export(self, run, end):
        elapsed = max(0, self.last - self.start)
        for g, stat in self.stats.items():
            if "distance_yd" in stat:
                stat["distance_yd"] = round(stat["distance_yd"], 1)
            if elapsed > 0:
                for key, rate in (("damage", "dps"), ("healing", "hps")):
                    if key in stat:
                        stat[rate] = round(stat[key] * 1000 / elapsed, 1)
        if not self.frames:
            self.flags.add("no_combat_frames")
        if not self.instance:
            self.flags.add("missing_instance")
        if not self.history:
            self.flags.add("missing_history")
        # A confirmed kill and the last damage (adds or lingering poisons)
        # have different clocks. Keep the full pull, including requests after
        # the kill, in strict mode. Count same-timestamp requests as in combat.
        required = set(self.bosses)
        if required.intersection({15275, 15276}):
            required.update((15275, 15276))
        # The eye triggers phase two. Its death alone cannot certify C'Thun.
        if required.intersection({15589, 15727}):
            required.update((15589, 15727))
        confirmed = required and self.kills.issuperset(required)
        killed_at = max(self.kill_times[g] for g in required) if confirmed else None
        after = Counter(why for t, why in self.aid_events if killed_at is not None and t > killed_at)
        outcome = self.end_reason or end
        if not self.end_reason and end != "open" and self.bosses:
            if confirmed:
                outcome = "boss_death"
            else:
                outcome = "unconfirmed"
        return dict(id=f"{run}/{self.instance}/{self.history}/{self.number}", start_ms=self.start,
                    last_combat_ms=self.last, duration_ms=elapsed, instance=self.instance,
                    history=self.history, outcome=outcome, bosses=sorted(self.bosses),
                    observed_kills=sorted(self.kills), history_credits=sorted(self.credits),
                    deaths=self.deaths, assistance=self.aids, frames=self.frames,
                    boss_death_ms=killed_at,
                    boss_duration_ms=killed_at - self.start if killed_at is not None else None,
                    assistance_through_kill=self.aids - after if confirmed else None,
                    assistance_after_kill=after if confirmed else None,
                    sampling_gaps=self.gaps, issues=sorted(self.flags), players=dict(self.stats),
                    spells={g: dict(s) for g, s in self.spells.items()},
                    damage_by_target=dict(self.damage_by_target), markers=self.markers)


class Review:
    def __init__(self, header):
        self.header = header
        self.interval = header["interval_ms"]
        self.party, self.bosses, self.owners = {}, {}, {}
        self.mobs = {}
        self.recent = deque()
        self.dead = set()
        self.alive_since = {}
        self.latest = {}
        self.current = None
        self.pulls = []
        self.frame_count = self.seq = self.history = 0
        self.instance = header.get("instance", 0)
        self.last_frame = None
        self.end = None
        self.issues = set()
        self.assistance = Counter()
        self.outside = []
        self.pre_pull = None
        self.last_roster = set()
        self.cue_time = {}
        self.mechanics = []
        self.count = 1
        self.travel = Counter()
        self.stops = []
        self.stop = None

    def travel_frame(self, row, fighting):
        """Measure the scoped tank on the approach. A spread message alone is not a stop."""
        why = row.get("why", "")
        spread = "yd behind" in why and ("waiting for its group" in why or "regrouping raid" in why)
        if fighting or self.header.get("scope") != "bot" or not (spread or "on the way to " in why):
            self.stop = None
            return
        focus = self.header.get("scope_name")
        bot = next((b for b in row["bots"] if self.party.get(b["g"], {}).get("name") == focus), None)
        if not focus or not bot or not bot["al"] or "mv" not in bot:
            self.stop = None
            return
        self.travel["samples"] += 1
        if spread:
            self.travel["spread_samples"] += 1
        if bot["mv"]:
            self.stop = None
            return
        self.travel["stopped_samples"] += 1
        if spread:
            self.travel["stopped_spread_samples"] += 1
        t = row["t"]
        if (self.stop is None or t - self.stop["last_ms"] > 2 * self.interval or
                self.stop["history"] != self.history or self.stop["instance"] != self.instance):
            self.stop = dict(start_ms=t, history=self.history, instance=self.instance,
                             x=bot["x"], y=bot["y"], z=bot["z"], samples=0,
                             followers_moving=sum(bool(b.get("mv")) for b in row["bots"] if b["al"]),
                             reason=why)
            self.stops.append(self.stop)
        self.stop["last_ms"] = t
        self.stop["samples"] += 1

    def close(self, reason):
        if self.current:
            pull = self.current.export(self.header["run"], reason)
            pull["gap_before_ms"] = max(0, pull["start_ms"] - self.pulls[-1]["last_combat_ms"]) if self.pulls else None
            # Weight by valid in-combat samples, excluding quiet frames, gaps,
            # alternate power types and time after a healer dies.
            healers = [stats for g, stats in pull["players"].items() if self.party.get(g, {}).get("role") == "heal"]
            mana = {key: sum(stats.get(key, 0) for stats in healers)
                    for key in ("observed_mana_ms", "low_mana_ms", "zero_mana_ms", "mana_potion", "dark_rune",
                                "demonic_rune", "innervates_received", "mana_tide", "mana_tide_pulses")}
            mana["sampled_healers"] = sum(bool(stats.get("observed_mana_ms")) for stats in healers)
            mana["low_pct"] = (round(100 * mana["low_mana_ms"] / mana["observed_mana_ms"], 2)
                               if mana["observed_mana_ms"] else None)
            pull["healer_mana"] = mana
            pull["last_idle_frame"] = self.pre_pull
            pull["responses"] = self.mechanics
            self.mechanics = []
            self.cue_time.clear()
            self.pulls.append(pull)
            self.current = None

    def start(self, t):
        if not self.current:
            self.current = Pull(len(self.pulls) + 1, t, self.history, self.instance)
            if not self.pre_pull or self.last_frame is None or t - self.pre_pull["t"] > 2 * self.interval:
                self.current.flags.add("missing_pre_pull_frame")
        return self.current

    def death(self, guid, row):
        if guid in self.dead or guid not in self.party:
            return
        self.dead.add(guid)
        t = row["t"]
        hits = [e for e in self.recent if e.get("b") == guid and e.get("ev") == "damage"
                and e["t"] >= self.alive_since.get(guid, 0)]
        lethal = next((e for e in reversed(hits) if e["n"] >= e.get("extra", 0) > 0 and t - e["t"] <= 1000), None)
        last = self.latest.get(guid, {})
        hints = []
        if not lethal:
            hints.append("lethal_impact_unknown")
        if last.get("fr"):
            hints.append("ground_effect_at_last_sample")
        if last.get("los") is False:
            hints.append("own_target_out_of_los")
        events = [compact(e, "t ev k a b g name res why spell n extra detail flags")
                  for e in self.recent if guid in (e.get("a"), e.get("b"), e.get("g"))]
        pull = self.start(t)
        pull.last = max(pull.last, t)
        # More than one weapon or add can land alongside a boss ability before
        # the next planner pass. Anchor the window to damage, even for Spirit form.
        burst = None
        if lethal:
            impacts = [e for e in hits if 0 <= lethal["t"] - e["t"] <= 300]
            first = impacts[0]
            healing = sum(e.get("extra", 0) for e in self.recent
                          if e.get("ev") in ("heal", "hot") and e.get("b") == guid
                          and first["t"] <= e["t"] <= lethal["t"]
                          and first.get("seq", 0) <= e.get("seq", 0) <= lethal.get("seq", 0))
            burst = dict(window_ms=300, span_ms=lethal["t"] - first["t"],
                         hp_before=first.get("extra"), healing=healing,
                         damage=sum(e["n"] for e in impacts), overkill=lethal["n"] - lethal["extra"],
                         hits=[compact(e, "t a ae spell n extra") for e in impacts])
        pull.deaths.append(dict(t=t, g=guid, name=self.party[guid]["name"], burst=burst,
            verdict="unclassified", lethal=lethal, hints=hints, evidence=events,
            last_frame_ms=self.last_frame, last_sample=last,
            healers=[compact(p, "g hp pw mpw cs cast_target left_ms tg mv al x y z") for g, p in self.latest.items()
                     if self.party.get(g, {}).get("role") in ("healer", "heal")]))

    def feed(self, row):
        k = row["k"]
        if k == "torn":
            self.issues.add("torn_record")
            return
        if row.get("run") != self.header["run"] or self.end or k == "header":
            raise ValueError("mixed runs, repeated header or records after trailer")
        t = row["t"]
        if k == "end":
            self.end = row
            return
        self.count += 1
        if k == "party":
            self.party[row["g"]] = row
            return
        if k == "mobs":
            self.mobs[row["g"]] = compact(row, "name entry boss")
            # The plan may name only the body. Keep both phase GUIDs for the kill check.
            if row["boss"] or row["entry"] in (15589, 15727):
                self.bosses[row["g"]] = row["entry"]
            return
        if k == "raid":
            self.seq += 1
            if self.seq != row.get("seq"):
                self.issues.add("event_sequence_gap")
            if row.get("owner") in self.party:
                self.owners[row["a"]] = row["owner"]
        while self.recent and self.recent[0]["t"] < t - WINDOW_MS:
            self.recent.popleft()
        if k == "frame":
            self.frame_count += 1
            if self.last_frame is not None and t - self.last_frame > 2 * self.interval:
                self.issues.add("sampling_gap")
            if row.get("overflow"):
                self.issues.add("mob_overflow")
            instances = {b["instance"] for b in row["bots"] if b.get("instance")}
            if len(instances) > 1:
                self.issues.add("split_instance")
            instance = next(iter(instances)) if len(instances) == 1 else self.instance
            history = row.get("history", 0)
            if self.current and ((self.instance and instance != self.instance) or
                                 (history and self.history and history != self.history)):
                self.close("boundary")
            self.instance, self.history = instance, history or self.history
            roster = {b["g"] for b in row["bots"]}
            if self.current and self.last_roster and roster != self.last_roster:
                self.current.flags.add("roster_changed")
            self.last_roster = roster
            if any(b.get("cheats") for b in row["bots"]):
                self.issues.add("playerbot_cheat_mask")
            if "raid_events_v1" in self.header.get("caps", []) and any("cheats" not in b for b in row["bots"]):
                self.issues.add("missing_cheat_mask")
            fighting = any(b["cb"] and b["al"] for b in row["bots"])
            self.travel_frame(row, fighting)
            if fighting and self.current and t - self.current.last >= GRACE_MS and 15276 in self.current.kills:
                self.close("combat_end")
            for bot in row["bots"]:
                guid = bot["g"]
                if bot.get("pet"):
                    self.owners[bot["pet"]["g"]] = guid
                if bot["al"] and guid in self.dead:
                    self.alive_since[guid] = t
                    self.dead.discard(guid)
                elif not bot["al"] and self.latest.get(guid, {}).get("al"):
                    self.death(guid, row)
                self.latest[guid] = bot
            if fighting:
                pull = self.start(t)
                pull.last = t
                pull.instance, pull.history = instance or pull.instance, history or pull.history
                pull.frame(row, self.bosses, self.interval)
            elif self.current:
                # Quiet frames inside the grace period still prove continuity.
                # Never bill that interval to the previous combat state.
                self.current.sample_interval(t, self.interval)
                self.current.previous.clear()
                # The planner confirms a wipe ten seconds after the last death. Keep the attempt
                # open through that delay, only while the whole recorded raid remains dead.
                all_dead = roster == self.party.keys() and roster and not any(b["al"] for b in row["bots"])
                grace = 12000 if all_dead else GRACE_MS
                # Vek'lor's last ground field can still hit a regrouping player
                # after combat flags clear. Preserve the observed expiry even if
                # everyone stepped out. Do not extend the boss kill timestamp.
                field_active = (15276 in self.current.kills and self.current.blizzard_until and
                                t <= self.current.blizzard_until + self.interval)
                if t - self.current.last >= grace and not field_active:
                    self.close("combat_end")
            if not self.current:
                self.pre_pull = dict(t=t, bots=[compact(b, "g al hp mhp pw mpw pt x y z mv profile revision")
                                             for b in row["bots"]])
            self.last_frame = t
            return
        ev = row.get("ev")
        a, b = row.get("a"), row.get("b")
        if ev == "prepare" and self.current:
            self.cue_time[(a, row["spell"])] = t
        if ev == "interrupt" and self.current:
            cue = self.cue_time.pop((b, row["n"]), None)
            self.mechanics.append(dict(event=ev, t=t, actor=a, target=b, spell=row["n"],
                                       since_prepare_ms=t - cue if cue is not None else None))
        if ev in ("finish", "cancel", "cast_failed"):
            self.cue_time.pop((a, row["spell"]), None)
        if (ev in ("boss_engaged", "combat_on") and self.current and
                15276 in self.current.kills and t - self.current.last >= GRACE_MS):
            self.close("combat_end")
        if ev == "boss_engaged":
            self.bosses[a] = row["n"]
            self.history = row.get("extra", self.history)
        if ev in ("boss_engaged", "combat_on") or (ev == "engage" and b in self.party):
            self.start(t)
        if ev == "damage" and (a in self.party or b in self.party or a in self.owners):
            pull = self.start(t)
            pull.last = max(pull.last, t)
        if ev == "unit_death":
            self.death(b, row)
        elif ev == "death":
            self.death(a, row)
        if ev == "assistance":
            self.assistance[row["why"]] += 1
        if self.current:
            self.current.event(row, self.party, self.owners, self.bosses)
            if self.current.end_reason:
                self.close("reset")
        elif ev in ("wipe", "history_credit", "reset", "boss_kill", "assistance"):
            self.outside.append(compact(row, "t ev a n value why extra"))
        if k in ("raid", "event", "action"):
            self.recent.append(row)

    def report(self):
        self.close("open")
        caps = self.header.get("caps", [])
        if "raid_events_v1" not in caps or "cp16" not in caps:
            self.issues.add("missing_raid_channels")
        if self.header.get("bot_cheats") != "empty":
            self.issues.add("check_cheat_config")
        if not self.end:
            self.issues.add("missing_trailer")
        else:
            c = self.end["counters"]
            if c.get("truncated") or c.get("dropped") or self.end["reason"] != "stop":
                self.issues.add("incomplete_recording")
            if (c.get("records") != self.count or c.get("frames") != self.frame_count or
                    c.get("raid_events", 0) != self.seq):
                self.issues.add("counter_mismatch")
        if any(e["ev"] in ("reset", "wipe") for e in self.outside):
            self.issues.add("unmatched_reset")
        if self.end and self.end["counters"].get("deaths", 0) > sum(len(p["deaths"]) for p in self.pulls):
            self.issues.add("death_counter_mismatch")
        if not self.frame_count or not self.party or not self.pulls or not self.seq:
            self.issues.add("insufficient_evidence")
        for pull in self.pulls:
            self.issues.update(pull["issues"])
            if pull["outcome"] in ("boundary", "open", "unconfirmed"):
                self.issues.add("unresolved_pull")
        return dict(schema="ga-raid-review-v1", header=self.header, end=self.end,
                    issues=sorted(self.issues), party=self.party, mobs=self.mobs, pulls=self.pulls,
                    deaths=sum(len(p["deaths"]) for p in self.pulls),
                    assistance=self.assistance, outside_pull=self.outside,
                    travel=dict(counts=self.travel, stops=self.stops),
                    review_required=True)


def analyse(rows):
    stream = iter(rows)
    header = next(stream, {})
    if header.get("k") != "header" or header.get("schema") != "bt-trace" or not header.get("run"):
        raise ValueError("expected a bt-trace header")
    review = Review(header)
    for row in stream:
        review.feed(row)
    return review.report()


def replay(path, report, number):
    if not 1 <= number <= len(report["pulls"]):
        raise ValueError("select an existing pull using --attempt")
    pull = report["pulls"][number - 1]
    lo = max(0, pull["start_ms"] - 3000)
    hi = max([pull["last_combat_ms"]] + [d["t"] for d in pull["deaths"]] +
             [m["t"] for m in pull["markers"]]) + GRACE_MS
    frames, mobs = [], {}
    for row in records(path):
        if row["k"] == "mobs":
            mobs[row["g"]] = row["name"]
        if row["k"] == "frame" and lo <= row["t"] <= hi:
            frames.append(row)
    if not frames:
        raise ValueError("no frames in selected pull")
    data = dict(frames=frames, party=report["party"], mobs=mobs, pull=pull, issues=report["issues"])
    encoded = json.dumps(data, ensure_ascii=True, allow_nan=False, separators=(",", ":")).replace("<", "\\u003c")
    return Path(__file__).with_name("raid_replay.html").read_text(encoding="utf-8").replace("__TRACE__", encoded)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--json", type=Path, help="write the full evidence report")
    parser.add_argument("--replay", type=Path, help="write a local HTML replay")
    parser.add_argument("--attempt", type=int, default=1)
    parser.add_argument("--strict", action="store_true", help="exit 2 for gaps, losses, assistance or deaths")
    args = parser.parse_args()
    try:
        report = analyse(records(args.trace))
        html = replay(args.trace, report, args.attempt) if args.replay else None
        if args.json:
            with args.json.open("x", encoding="utf-8") as dst:
                json.dump(report, dst, indent=2, allow_nan=False)
        if html:
            with args.replay.open("x", encoding="utf-8") as dst:
                dst.write(html)
        for i, p in enumerate(report["pulls"], 1):
            print(f"{i:3}  {p['id']}  {p['duration_ms']/1000:7.1f}s  {p['outcome']}  "
                  f"bosses={p['bosses']}  deaths={len(p['deaths'])}  aids={sum(p['assistance'].values())}")
            m = p["healer_mana"]
            if p["bosses"] and m["low_pct"] is not None:
                print(f"     {m['sampled_healers']} healers, {m['low_pct']}% of observed time below 10% mana, "
                      f"{m['mana_potion']} mana potions, {m['dark_rune']} dark and {m['demonic_rune']} demonic runes, "
                      f"{m['innervates_received']} Innervates, {m['mana_tide_pulses']} Mana Tide pulse targets")
            if p["boss_death_ms"] is not None:
                print(f"     All bosses dead at {p['boss_duration_ms']/1000:.1f}s, "
                      f"requests through kill {dict(p['assistance_through_kill'])}, "
                      f"after {dict(p['assistance_after_kill'])}")
        print(f"Deaths {report['deaths']}   Requests {dict(report['assistance'])}   "
              f"Data issues {report['issues']}   Manual encounter review required")
        if args.strict and (report["issues"] or report["deaths"] or
                            set(report["assistance"]) - TRANSPORT or
                            any(p["outcome"] in ("wipe", "evade", "reset") for p in report["pulls"])):
            return 2
        return 0
    except (OSError, EOFError, KeyError, TypeError, ValueError) as exc:
        print(f"Cannot review trace. {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
