# Raid recording and review

The server ships with the CP-16 combat observation hook. Administrators can capture a local trace for one raid group. Choose a unique name and replace `TankName` with the actual group leader. Start recording with the group together before the pull. The driver name must be `raid` or begin with `raid-`.

```text
.ga admin trace start raid_001 bot TankName driver=raid
.ga admin trace status
.ga admin trace stop raid_001
```

Wait until delayed damage has ended and allow at least 3.5 seconds of quiet before stopping. Use the file path reported by the server. With Python 3 and the tools from the source repository, run the following command from its root.

```text
python tools/raid_trace.py raid_001.jsonl --json report.json --replay replay.html --attempt 1
```

Use new output filenames for each review. The report separates pulls, lists deaths, and records recovery requests. The local replay shows the selected pull. Check missing frames, roster changes and post-combat damage before drawing conclusions. A strict check counts all deaths, including scripted ones. Recordings and replays can contain names, movement and combat events. Keep them private.

## Followers on the road

Compare a follower's position with the leader's path over time. Check casts, speed, combat, mounting and obstacles before interpreting a pause as a path failure. Separate requests to enter or leave an instance from movement assistance within it.
