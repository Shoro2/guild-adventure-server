#!/usr/bin/env python3
"""Generates modules/mod-guild-adventure/data/sql/db-world/base/ga_road_link.sql: walking links the travel node graph of
mod-playerbots lacks, found on the server's navmesh (docs/orders.md "Road links from the navmesh").

mod-playerbots' graph (playerbots_travelnode, _link) has parts that no walking link joins to the rest of their map:
the start mesa of the Tauren (Camp Narache, Red Cloud Mesa) has links among its own seven nodes and none down to the
plains, so the road map has no route off it, and the worldserver's path finder cannot see the way down either (the
plains' grid is not loaded while a recruit stands on the mesa). For each such part this script asks the navmesh
(tools/navpath, the core's Detour with the filter the core gives bots) for walks between its nodes and the nodes of
the other parts of its map, and keeps the shortest walk that is not much longer than the straight line, one per pair
of parts, until no part can be joined any more.

    python tools/gen_road_links.py [--cnf _work\\mysql-client.cnf] [--db GA_playerbots] [--data _work\\server\\Data]
                                   [--navpath _work\\tools-bin\\navpath.exe]

Build tools/navpath first (tools\\navpath\\build.ps1). Ids are assigned anew on every run (the table is not referenced
by anything else). Reload: a restart of the worldserver (the road map is read at startup and with ".ga reload").

The same file holds the ways along which steep ground is walkable (ga_nav_steep_way, STEEP_WAYS below): the walks
between their nodes with steep ground allowed. The navmesh walks of this script treat the polygons along them as
walkable ground, as the module does on the server (PathProbe.cpp WalkableSteepTile). Links the last file had and this
run does not find are printed at the end (a regenerated navmesh can cut a part off again).
"""

import argparse
import math
import os
import re
import subprocess
import sys
import tempfile
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'modules', 'mod-guild-adventure', 'data', 'sql', 'db-world', 'base', 'ga_road_link.sql')
MYSQL = r'C:\Program Files\MySQL\MySQL Server 8.4\bin\mysql.exe'
OPEN_WORLD = (0, 1, 530, 571)

# Pairs of nodes asked per part (the nearest first), and how far apart they may be as the crow flies.
CANDIDATES = 16
MAX_STRAIGHT = 1800.0
# A walk is kept when it is at most this many times the straight line and not longer than MAX_WALK yards (a way over
# the mountains around a cliff is no road).
MAX_DETOUR = 3.0
MAX_WALK = 2600.0
# A walked path that rises or falls JUMP_YARDS or more within a short stretch, and the navmesh has no walk between the
# two points of at most JUMP_WALK times their distance (JUMP_WALK_MIN yards at least): the link is left out. The walk
# between its two nodes takes its place when it is at most REPAIR_DETOUR times their distance (400 yd more at least).
JUMP_YARDS = 10.0
JUMP_WALK = 4.0
JUMP_WALK_MIN = 200.0
REPAIR_DETOUR = 4.0

# Hand-verified broken travelnode links preserved across regenerations (from_node, to_node, comment).
STATIC_UNLINKS = [
    (78, 3464, 'Stormwind Trade District to Mirror Lake cuts across Stormwind gate canal instead of Valley of Heroes bridge'),
    (3464, 382, 'Mirror Lake to Stormwind Trade District cuts across Stormwind gate canal instead of Valley of Heroes bridge'),
    (2557, 2465, 'Valley of Heroes to Stormwind Harbor cuts across Stormwind gate canal'),
    (1915, 2443, 'Searing Gorge Scaffold Cars mid-shaft to disconnected The Cauldron balcony island 2443 (NAV-15)'),
    (2443, 1915, 'Searing Gorge disconnected The Cauldron balcony island 2443 to Scaffold Cars mid-shaft (NAV-15)'),
    (2295, 3311, 'Feralas Grimtotem Compound to Lariss Pavilion stock link loops past Camp Mojache guards (replaced by ga_road_link #49; NAV-16)'),
    (3311, 2295, 'Feralas Lariss Pavilion to Grimtotem Compound stock link loops past Camp Mojache guards (replaced by ga_road_link #49; NAV-16)'),
    (3311, 3684, 'Feralas Lariss Pavilion to Lower Wilds stock link loops past Camp Mojache south-gate guards (replaced by ga_road_link #46; NAV-16)'),
    (3684, 3311, 'Feralas Lower Wilds to Lariss Pavilion stock link loops past Camp Mojache south-gate guards (replaced by ga_road_link #46; NAV-16)'),
    (3311, 367, 'Feralas Lariss Pavilion to spirithealer stock link cuts straight through Camp Mojache (NAV-16)'),
    (2611, 1932, 'Searing Gorge to Scaffold Cars node 1932 (-6900.4, -1339.3, 239.7) has no navmesh at endpoint (NAV-15)'),
    (1932, 2611, 'Searing Gorge Scaffold Cars node 1932 to Searing Gorge has no navmesh at start (NAV-15)'),
    (2854, 1932, 'Searing Gorge Dustfire Valley to Scaffold Cars node 1932 has no navmesh at endpoint (NAV-15)'),
    (1932, 2854, 'Searing Gorge Scaffold Cars node 1932 to Dustfire Valley has no navmesh at start (NAV-15)'),
    (1916, 1932, 'Searing Gorge Scaffold Cars 1916 to node 1932 has no navmesh at endpoint (NAV-15)'),
    (1932, 1916, 'Searing Gorge Scaffold Cars node 1932 to 1916 has no navmesh at start (NAV-15)'),
]
# Travel nodes whose walking links are left out of the road map (ga_road_unlink): dead-end or indoor nodes that caused
# pass-through routes to walk into rooms or up onto ledges beside canals.
#   128:  King Varian Wrynn (Stormwind Keep throne room; dead end linking only to 2890 and 382)
#   2890: Stormwind City (Jelinek Sharpshear inside the Barber Shop, z=105.2 beside the canal wall)
SKIP_NODES = {128, 2890}
# Walking links added from the navmesh even when both ends are already connected (ga_road_link):
#   (0, 78, 2465):   Stormwind City innkeeper (Trade District plaza) <-> Stormwind Harbor (~903 yd along open streets
#                    and the harbor ramp, replacing the unlinked Barber Shop 2890 links).
#   (0, 2930, 3440): Arathi Highlands GoShek Farm <-> Drywhisker Gorge (~1042 yd south-west hillside bypass 120+ yd
#                    clear of Hammerfall; stock travelnode_link only has 3440->2930 one-way, forcing Alliance bots
#                    through Hammerfall on Q642 "The Princess Trapped"; NAV-13).
#   (1, 3684, 3311): Feralas Lower Wilds <-> Lariss Pavilion (~685 yd eastern bypass 180+ yd east of Camp Mojache;
#                    stock travelnode_link only has 3311->3684 one-way, forcing northbound Alliance bots past Camp
#                    Mojache's level-65 east-gate guards; NAV-13).
#   (0, 467, 2611):  Searing Gorge The Cauldron spirithealer <-> Searing Gorge east rim (~986 yd, avoids 3,051-3,776 yd
#                    zone-perimeter detours around The Cauldron; NAV-15).
#   (0, 467, 1913):  Searing Gorge The Cauldron spirithealer <-> Scaffold Cars pit floor (~1004 yd down western Cauldron
#                    ramp without riding the mid-shaft elevator; NAV-15).
#   (1, 2295, 3311): Feralas Grimtotem Compound <-> Lariss Pavilion (~700 yd eastern bypass >=154 yd clear of Camp
#                    Mojache, replacing stock 2295<->3311 west loop; NAV-16).
#   (1, 367, 2295):  Feralas spirithealer <-> Grimtotem Compound (~390 yd clean north-east exit >=69 yd clear of Camp
#                    Mojache; NAV-16).
#   (1, 3194, 3684): Feralas Gordunni Outpost <-> Lower Wilds (~758 yd eastern bypass >=192 yd clear of Camp Mojache;
#                    NAV-16).
CURATED_LINKS = [
    (0, 78, 2465),
    (0, 2930, 3440),
    (1, 3684, 3311),
    (0, 467, 2611),
    (0, 467, 1913),
    (1, 2295, 3311),
    (1, 367, 2295),
    (1, 3194, 3684),
]
# Ways along which steep ground is walkable (ga_nav_steep_way): (map, from node, to node, radius in yards). The 50-degree
# tagging of the server's navmesh (mod-playerbots' mmaps generator) marks stretches of a few ramps and tunnels steep
# that every player walks; the bots' filter then has no way through them. The walk between the nodes with steep ground
# allowed is written as the way, and the polygons within `radius` yards of it count as walkable ground for the walks of
# this script (navpath's NAVPATH_WALKABLE_STEEP) and on the server (PathProbe.cpp WalkableSteepTile).
#   (1, 655, 3767): Moonglade flightMaster -> Felwood Timbermaw Hold, through the Timbermaw Hold tunnel
#   (1, 447, 3679): Winterspring spirithealer -> Felwood Talonbranch Glade, through the tunnel's Winterspring branch
# Both were walks of the stock navmesh (ga_road_link); the regenerated one (CP-15) cut Moonglade and Winterspring off
# from Felwood and from each other for every bot (2026-12-02, L9).
STEEP_WAYS = [
    (1, 655, 3767, 3.0),
    (1, 447, 3679, 3.0),
]
# A row of the previous file's ga_road_link insert: (id, map, from node, to node, yards, ...
LINK_ROW = re.compile(r"^\((\d+), (\d+), (\d+), (\d+), ([0-9.]+), '")


def query(args, sql):
    out = subprocess.run([MYSQL, f'--defaults-extra-file={args.cnf}', '-N', '-e', sql], capture_output=True, text=True,
                         check=True).stdout
    return [line.split('\t') for line in out.splitlines() if line]


def previous_links():
    """The links of the file this run replaces: {(map, lower node, higher node): comment}."""
    links = {}
    if not os.path.exists(OUT):
        return links
    table = None
    with open(OUT, encoding='utf-8') as f:
        for line in f:
            if line.startswith('INSERT INTO `'):
                table = line.split('`')[1]
                continue
            match = LINK_ROW.match(line)
            if table == 'ga_road_link' and match:
                map_id, a, b = int(match.group(2)), int(match.group(3)), int(match.group(4))
                comment = line.rstrip().rsplit(", '", 1)[-1].rstrip("');,")
                links[(map_id, min(a, b), max(a, b))] = comment
    return links


def blocked(name):
    # RoadMap::Load: nodes at instance portals and teleporters are no places to walk over.
    return name.endswith('entrance') or name.endswith('exit') or 'portal' in name


class Parts:
    def __init__(self):
        self.parent = {}

    def find(self, a):
        self.parent.setdefault(a, a)
        while self.parent[a] != a:
            self.parent[a] = self.parent[self.parent[a]]
            a = self.parent[a]
        return a

    def join(self, a, b):
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.parent[ra] = rb


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cnf', default=os.path.join(ROOT, '_work', 'mysql-client.cnf'))
    parser.add_argument('--db', default='GA_playerbots')
    parser.add_argument('--data', default=os.path.join(ROOT, '_work', 'server', 'Data'))
    parser.add_argument('--navpath', default=os.path.join(ROOT, '_work', 'tools-bin', 'navpath.exe'))
    args = parser.parse_args()

    nodes = {}
    for nid, name, map_id, x, y, z in query(args, f'SELECT id, name, map_id, x, y, z FROM {args.db}.playerbots_travelnode'):
        if int(map_id) in OPEN_WORLD and not blocked(name):
            nodes[int(nid)] = (name, int(map_id), float(x), float(y), float(z))

    before = previous_links()

    # The ways along which steep ground is walkable: walked with steep ground allowed (NAVPATH_STEEP=1).
    steep_rows = []  # (map, from node, to node, radius, yards, points)
    steep_walkers = {}
    steep_env = dict(os.environ, NAVPATH_STEEP='1')
    steep_env.pop('NAVPATH_WALKABLE_STEEP', None)
    for map_id, a, b, radius in STEEP_WAYS:
        if a not in nodes or b not in nodes or nodes[a][1] != map_id or nodes[b][1] != map_id:
            print(f'steep way {a} -> {b}: a node is missing or on another map', file=sys.stderr)
            continue
        if map_id not in steep_walkers:
            steep_walkers[map_id] = subprocess.Popen([args.navpath, args.data, str(map_id)], stdin=subprocess.PIPE,
                                                     stdout=subprocess.PIPE, text=True, env=steep_env)
        proc = steep_walkers[map_id]
        ax, ay, az = nodes[a][2:5]
        bx, by, bz = nodes[b][2:5]
        proc.stdin.write(f'{ax} {ay} {az} {bx} {by} {bz}\n')
        proc.stdin.flush()
        answer = proc.stdout.readline().strip()
        if not answer.startswith('OK '):
            print(f'steep way {nodes[a][0]} -> {nodes[b][0]}: no walk even with steep ground ({answer[:60]})', file=sys.stderr)
            continue
        _, length, _, points = answer.split(' ', 3)
        steep_rows.append((map_id, a, b, radius, float(length), points))
        print(f'map {map_id}: steep way {nodes[a][0]} -> {nodes[b][0]}: {float(length):.0f} yd', file=sys.stderr)
    for proc in steep_walkers.values():
        proc.stdin.close()
        proc.wait()
    walker_env = dict(os.environ)
    walker_env.pop('NAVPATH_STEEP', None)
    walker_env.pop('NAVPATH_WALKABLE_STEEP', None)
    ways_file = None
    if steep_rows:
        handle, ways_file = tempfile.mkstemp(prefix='ga-steep-ways-', suffix='.txt')
        with os.fdopen(handle, 'w', encoding='utf-8', newline='\n') as ways:
            for map_id, a, b, radius, length, points in steep_rows:
                ways.write(f'{map_id} {radius:.1f} {points}\n')
        walker_env['NAVPATH_WALKABLE_STEEP'] = ways_file

    walkers = {}

    def walk_points(map_id, a, b):
        if map_id not in walkers:
            walkers[map_id] = subprocess.Popen([args.navpath, args.data, str(map_id)], stdin=subprocess.PIPE,
                                               stdout=subprocess.PIPE, text=True, env=walker_env)
        proc = walkers[map_id]
        proc.stdin.write(f'{a[0]} {a[1]} {a[2]} {b[0]} {b[1]} {b[2]}\n')
        proc.stdin.flush()
        answer = proc.stdout.readline().strip()
        if not answer.startswith('OK '):
            return None
        _, length, _, points = answer.split(' ', 3)
        return float(length), points

    def walk(map_id, a, b):
        return walk_points(map_id, nodes[a][2:5], nodes[b][2:5])

    # Walking links only, as RoadMap::Load reads them (its routes ride no lifts and use no other links; a part joined
    # to the rest by a lift alone, Thunder Bluff on its mesa, gets no walk from the navmesh either).
    links = set()
    skip_unlinked = []
    for a, b in query(args, f'SELECT node_id, to_node_id FROM {args.db}.playerbots_travelnode_link WHERE type = 1'):
        a, b = int(a), int(b)
        if a in SKIP_NODES or b in SKIP_NODES:
            skip_unlinked.append((a, b))
            continue
        if a in nodes and b in nodes and nodes[a][1] == nodes[b][1]:
            links.add((a, b))
    # Links whose walked path jumps up or down (a height step of JUMP_YARDS or more within a short stretch) where the
    # navmesh has no walk of reasonable length: mod-playerbots recorded the walk from Cold Hearth Manor in Tirisfal to
    # Lady Sylvanas in the Undercity's Royal Quarter on the surface above it, its last point 90 yd below the one before;
    # the road map routed over it, and a recruit's hand-in at the Undercity's warlock trainer ended "stuck" at once.
    # Such a link is dropped (ga_road_unlink); the walk between its two nodes, when the navmesh has one, is a link of
    # its own (ga_road_link). Not links to a ship, zeppelin or portal (their nodes stand on decks and platforms).
    transportish = set()
    for a, b in query(args, f'SELECT node_id, to_node_id FROM {args.db}.playerbots_travelnode_link WHERE type IN (2, 3)'):
        transportish.update((int(a), int(b)))
    paths = defaultdict(list)
    for a, b, x, y, z in query(args, f'SELECT node_id, to_node_id, x, y, z FROM {args.db}.playerbots_travelnode_path '
                                     'ORDER BY node_id, to_node_id, nr'):
        key = (int(a), int(b))
        if key in links:
            paths[key].append((float(x), float(y), float(z)))
    unlinked = sorted(set(skip_unlinked))  # (from node, to node)
    found = []  # (map, from node, to node, walk yards, straight yards, points)
    repaired = set()
    for key in sorted(links):
        a, b = key
        if a in transportish or b in transportish:
            continue
        points = paths.get(key, [])
        for i in range(1, len(points)):
            p, q = points[i - 1], points[i]
            step = math.hypot(q[0] - p[0], q[1] - p[1])
            rise = abs(q[2] - p[2])
            if rise < JUMP_YARDS or rise <= step * 1.5:
                continue
            gap = math.dist(p, q)
            result = walk_points(nodes[a][1], p, q)
            if result and result[0] <= max(gap * JUMP_WALK, JUMP_WALK_MIN):
                break
            unlinked.append(key)
            pair = (min(a, b), max(a, b))
            if pair not in repaired:
                repaired.add(pair)
                straight = math.dist(nodes[a][2:5], nodes[b][2:5])
                whole = walk(nodes[a][1], a, b)
                if whole and whole[0] <= min(MAX_WALK, max(straight * REPAIR_DETOUR, straight + 400.0)):
                    found.append((nodes[a][1], a, b, whole[0], straight, whole[1]))
                    print(f'map {nodes[a][1]}: repaired {nodes[a][0]} -> {nodes[b][0]}: {whole[0]:.0f} yd walked', file=sys.stderr)
            break
    links -= set(unlinked)
    for map_id, a, b in CURATED_LINKS:
        if a in nodes and b in nodes and nodes[a][1] == map_id and nodes[b][1] == map_id:
            whole = walk(map_id, a, b)
            if whole:
                straight = math.dist(nodes[a][2:5], nodes[b][2:5])
                found.append((map_id, a, b, whole[0], straight, whole[1]))
                print(f'map {map_id}: curated {nodes[a][0]} -> {nodes[b][0]}: {whole[0]:.0f} yd walked', file=sys.stderr)

    parts = Parts()
    linked = set()
    for a, b in links:
        parts.join(a, b)
        linked.update((a, b))
    for map_id, a, b, *_ in found:
        parts.join(a, b)
        linked.update((a, b))
    repairs = len(found)
    for map_id in OPEN_WORLD:
        while True:
            groups = defaultdict(list)
            for n in linked:
                if nodes[n][1] == map_id:
                    groups[parts.find(n)].append(n)
            if len(groups) < 2:
                break
            joined = False
            # The smallest parts first: they are the ones cut off.
            for root, members in sorted(groups.items(), key=lambda g: len(g[1])):
                pairs = []
                for a in members:
                    _, _, ax, ay, _ = nodes[a]
                    for other, others in groups.items():
                        if other == root:
                            continue
                        for b in others:
                            d = math.hypot(nodes[b][2] - ax, nodes[b][3] - ay)
                            if d <= MAX_STRAIGHT:
                                pairs.append((d, a, b))
                pairs.sort()
                best = None
                tried_parts = defaultdict(int)
                asked = 0
                for d, a, b in pairs:
                    target = parts.find(b)
                    if asked >= CANDIDATES or tried_parts[target] >= 6:
                        continue
                    tried_parts[target] += 1
                    asked += 1
                    result = walk(map_id, a, b)
                    if not result:
                        continue
                    length, points = result
                    if length > MAX_WALK or length > max(d * MAX_DETOUR, d + 150.0):
                        continue
                    if not best or length < best[3]:
                        best = (map_id, a, b, length, d, points)
                if best:
                    found.append(best)
                    parts.join(best[1], best[2])
                    print(f'map {map_id}: {nodes[best[1]][0]} -> {nodes[best[2]][0]}: {best[3]:.0f} yd walked, {best[4]:.0f} '
                          f'straight ({len(members)} nodes joined)', file=sys.stderr)
                    joined = True
                    break
            if not joined:
                break
    for proc in walkers.values():
        proc.stdin.close()
        proc.wait()
    if ways_file:
        os.remove(ways_file)

    def esc(text):
        return text.replace('\\', '\\\\').replace("'", "\\'")

    with open(OUT, 'w', encoding='utf-8', newline='\n') as out:
        out.write('-- mod-guild-adventure: walking links the travel node graph of mod-playerbots lacks (GA_world). GENERATED by\n'
                  '-- tools/gen_road_links.py from the server\'s navmesh (tools/navpath); run the script again, do not edit.\n'
                  '-- Applied by the worldserver\'s DB updater (re-applied when the file changes); idempotent. RoadMap::Load\n'
                  '-- reads it at startup (".ga reload" too) as two walking links each. Docs: docs/orders.md\n'
                  '-- "Road links from the navmesh".\n'
                  '-- points: "x y z" a few yards apart, from `from_node` to `to_node` (playerbots_travelnode ids).\n')
        out.write('CREATE TABLE IF NOT EXISTS `ga_road_link` (\n'
                  '    `id`        INT UNSIGNED      NOT NULL,\n'
                  '    `map_id`    SMALLINT UNSIGNED NOT NULL,\n'
                  '    `from_node` INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `to_node`   INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `distance`  FLOAT             NOT NULL COMMENT \'yards walked\',\n'
                  '    `points`    MEDIUMTEXT        NOT NULL,\n'
                  '    `comment`   VARCHAR(255)      NOT NULL DEFAULT \'\',\n'
                  '    PRIMARY KEY (`id`)\n'
                  ') ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT=\'Guild Adventure: road links from the navmesh\';\n\n'
                  'DELETE FROM `ga_road_link`;\n')
        if found:
            out.write('INSERT INTO `ga_road_link` (`id`, `map_id`, `from_node`, `to_node`, `distance`, `points`, `comment`) VALUES\n')
            rows = []
            for i, (map_id, a, b, length, d, points) in enumerate(found, 1):
                comment = f'{nodes[a][0]} -> {nodes[b][0]} ({d:.0f} yd straight)'
                rows.append(f"({i}, {map_id}, {a}, {b}, {length:.1f}, '{points}', '{esc(comment)}')")
            out.write(',\n'.join(rows) + ';\n')
        out.write('\n-- Links of the travel node graph RoadMap::Load leaves out: their walked path jumps up or down where the\n'
                  '-- navmesh has no walk of reasonable length (the walk between their nodes, when there is one, is above).\n'
                  'CREATE TABLE IF NOT EXISTS `ga_road_unlink` (\n'
                  '    `from_node` INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `to_node`   INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `comment`   VARCHAR(255)      NOT NULL DEFAULT \'\',\n'
                  '    PRIMARY KEY (`from_node`, `to_node`)\n'
                  ') ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT=\'Guild Adventure: travel node links left out\';\n\n'
                  'DELETE FROM `ga_road_unlink`;\n')
        all_names = {int(nid): name for nid, name in query(args, f'SELECT id, name FROM {args.db}.playerbots_travelnode')} if unlinked else {}
        unlink_rows = [(a, b, f"{all_names.get(a, str(a))} -> {all_names.get(b, str(b))}") for a, b in unlinked]
        seen_unlinks = set(unlinked)
        for a, b, comment in STATIC_UNLINKS:
            if (a, b) not in seen_unlinks:
                seen_unlinks.add((a, b))
                unlink_rows.append((a, b, comment))
        if unlink_rows:
            out.write('INSERT INTO `ga_road_unlink` (`from_node`, `to_node`, `comment`) VALUES\n')
            out.write(',\n'.join(f"({a}, {b}, '{esc(comment)}')" for a, b, comment in unlink_rows) + ';\n')
        out.write('\n-- Ways along which steep ground is walkable: the polygons within `radius` yards of them lose the steep flag\n'
                  '-- the 50-degree tagging gave them (PathProbe.cpp WalkableSteepTile, on the map\'s navmesh and DungeonNav\'s;\n'
                  '-- read by RoadMap::Load). points: "x y z" of the walk from `from_node` to `to_node` with steep ground allowed.\n'
                  'CREATE TABLE IF NOT EXISTS `ga_nav_steep_way` (\n'
                  '    `id`        INT UNSIGNED      NOT NULL,\n'
                  '    `map_id`    SMALLINT UNSIGNED NOT NULL,\n'
                  '    `from_node` INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `to_node`   INT UNSIGNED      NOT NULL COMMENT \'playerbots_travelnode.id\',\n'
                  '    `radius`    FLOAT             NOT NULL COMMENT \'yards to either side of the way\',\n'
                  '    `points`    MEDIUMTEXT        NOT NULL,\n'
                  '    `comment`   VARCHAR(255)      NOT NULL DEFAULT \'\',\n'
                  '    PRIMARY KEY (`id`)\n'
                  ') ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT=\'Guild Adventure: ways along which steep ground is walkable\';\n\n'
                  'DELETE FROM `ga_nav_steep_way`;\n')
        if steep_rows:
            out.write('INSERT INTO `ga_nav_steep_way` (`id`, `map_id`, `from_node`, `to_node`, `radius`, `points`, `comment`) VALUES\n')
            rows = []
            for i, (map_id, a, b, radius, length, points) in enumerate(steep_rows, 1):
                comment = f'{nodes[a][0]} -> {nodes[b][0]} ({length:.0f} yd walked with steep ground)'
                rows.append(f"({i}, {map_id}, {a}, {b}, {radius:.1f}, '{points}', '{esc(comment)}')")
            out.write(',\n'.join(rows) + ';\n')
    print(f'{repairs} repaired walks, {len(found) - repairs} bridges between parts, {len(unlink_rows)} links left out, '
          f'{len(steep_rows)} ways with walkable steep ground; written to {OUT}', file=sys.stderr)
    after = {(map_id, min(a, b), max(a, b)): f'{nodes[a][0]} -> {nodes[b][0]}' for map_id, a, b, *_ in found}
    for key in sorted(set(before) - set(after)):
        print(f'LOST: map {key[0]} {key[1]} <-> {key[2]}: {before[key]}', file=sys.stderr)
    for key in sorted(set(after) - set(before)):
        print(f'NEW:  map {key[0]} {key[1]} <-> {key[2]}: {after[key]}', file=sys.stderr)


if __name__ == '__main__':
    main()
