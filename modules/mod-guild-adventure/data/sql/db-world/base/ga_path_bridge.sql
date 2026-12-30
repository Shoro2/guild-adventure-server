-- mod-guild-adventure: crossings of gaps in the path finder's ground (GA_world).
-- Applied by the worldserver's DB updater; every statement is idempotent. Design: docs/orders.md "Live round 42"
-- (round 80), src/OrderRoutes.cpp (OrderService::BridgeGap).

-- The navmesh has places where two pieces of walkable ground do not connect although characters walk from one to
-- the other (a corridor's junction, a doorway): the path finder ends at the gap. One row per such place: two points,
-- one on each piece, a few yards apart with open floor between them. A bot whose path ends short of its target
-- walks to the one point and steps straight to the other. Hand-checked rows only (two points a patrol walks between,
-- or positions read in the client with .gps).
CREATE TABLE IF NOT EXISTS `ga_path_bridge` (
    `id`      INT UNSIGNED NOT NULL,
    `map`     SMALLINT UNSIGNED NOT NULL,
    `x1`      FLOAT NOT NULL,
    `y1`      FLOAT NOT NULL,
    `z1`      FLOAT NOT NULL,
    `x2`      FLOAT NOT NULL,
    `y2`      FLOAT NOT NULL,
    `z2`      FLOAT NOT NULL,
    `comment` VARCHAR(255) NOT NULL DEFAULT '',
    PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: crossings of gaps in the path finder''s ground';

DELETE FROM `ga_path_bridge` WHERE `id` IN (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13);
INSERT INTO `ga_path_bridge` (`id`, `map`, `x1`, `y1`, `z1`, `x2`, `y2`, `z2`, `comment`) VALUES
-- Stormwind Keep: where the corridor to the Royal Library leaves the entrance ramp. The hall's ground ends at the
-- first point, the library wing's begins at the second (probed with .ga admin path); a guard's patrol walks across
-- (waypoint_data 105280, points 8 to 9). Behind it: Milton Sheaf ("An Old History Book"), Donyal Tovald.
(1, 0, -8471.8, 413.0, 111.6, -8469.3, 413.0, 112.0, 'Stormwind Keep: the corridor to the Royal Library'),
-- Dun Morogh <-> Loch Modan (South Gate Pass eastern tunnel mouth): the tunnel-side navmesh ends at (-5650.4, -2538.7)
-- and the Loch Modan road navmesh begins ~3 yd south-east although open paved road runs straight through
-- (playerbots_travelnode_path 2558 -> 3458 nr 37 to nr 38; probed both ways with .ga admin path and .ga admin navway).
(2, 0, -5649.0, -2538.4, 372.9, -5653.0, -2542.5, 369.7, 'Dun Morogh <-> Loch Modan: South Gate Pass eastern tunnel mouth'),
-- Stormwind City <-> The Park (western archway, Canals/Mage Quarter side): the entire Park district is a disconnected
-- navmesh island in stock AC mmaps; Officer Pomeroy's guard patrol walks straight across both archways
-- (waypoint_data 904840, points 152 to 153 here; probed both ways with .ga admin path and .ga admin navway, on the ground
-- all the way). Behind it: Argos Nightwhisper ("The Corruption Abroad"), Druid/Night Elf Park NPCs.
(3, 0, -8772.8, 966.9, 100.5, -8765.2, 973.4, 99.2, 'Stormwind City <-> The Park: western archway'),
-- Stormwind City <-> The Park (eastern archway, Cathedral Square side): second entrance to The Park walked by Officer
-- Pomeroy's patrol (waypoint_data 904840, points 31 to 30; probed both ways with .ga admin path and .ga admin navway,
-- on the ground all the way).
(4, 0, -8733.7, 942.3, 101.0, -8736.0, 948.7, 101.2, 'Stormwind City <-> The Park: eastern archway'),
-- Stormwind City Trade District <-> Trias' Cheese front porch: stock AC mmaps disconnect the entire Trias' Cheese Shop
-- interior & front porch from Trade District across a 3 yd flat cobblestone curb seam (probed both ways with .ga admin
-- path "on the ground all the way" and .ga admin navway: Side A connects to SW Innkeeper 90 yd & Flight Master 212 yd;
-- Side B connects to Elaine Trias 28 yd & upstairs Elling Trias 50 yd path: normal). Behind it: Elling Trias ("The
-- Missing Diplomat" Q1242/Q1243), Elaine Trias, Ben Trias, Battleground Emissaries.
(5, 0, -8853.0, 591.5, 93.1, -8850.7, 589.5, 93.8, 'Stormwind City Trade District <-> Trias'' Cheese: front porch'),
-- Booty Bay: Gringer's deck (the Horde's flight master, 2858). Stock AC mmaps keep the deck a part of its own (36 polygons,
-- z 19.8 to 30.6) beside Booty Bay's main navmesh at the same height: a Horde bot that landed there found no walk off it,
-- had its hand-ins set aside and went home by hearthstone (L19, 2026-12-03). The deck's ground ends at the first point
-- (a walk from Gringer ends there, .ga admin path), Booty Bay's begins at the second, 3 yd across open floor (probed both
-- ways with .ga admin path, on the ground all the way; .ga admin navway: Side A to Gringer 2 yd, Side B to Crank
-- Fizzlebub 67 yd and First Mate Crazz 153 yd, 0 drops).
(6, 0, -14448.3, 503.7, 26.4, -14450.4, 501.6, 26.4, 'Booty Bay: Gringer''s deck (Horde flight master)'),
-- Booty Bay <-> the land tunnel to the Cape of Stranglethorn (its town end, above the upper walkway). Stock AC mmaps keep
-- the tunnel a part of its own: its polygons and the town's lie on top of each other there and are not linked, so the
-- whole navmesh's way from the town into the tunnel is a swim of 760 yd across the harbour, and the road map's links step
-- straight through the rock. Bots that left Booty Bay for the Cape stood on the dock or swam for minutes (L29,
-- 2026-12-03: Sylvara, Mortrel, Tinkerspark, Corvin). A guard's patrol walks across (waypoint_data 5940, points 21 to
-- 20; 1357120 points 9 to 10). The town's ground ends near the first point, the tunnel's begins at the second, 8 yd
-- apart on a floor rising 1.5 yd (.ga admin path from the second to the first: a straight line on the ground all the way;
-- .ga admin navway: the first reaches Booty Bay's walkway in 37 yd, the second the Cape's road in 100 yd, 0 drops).
(7, 0, -14287.0, 428.9, 34.0, -14280.9, 424.5, 35.5, 'Booty Bay <-> the land tunnel to the Cape (its town end)'),
-- Teldrassil, Starbreeze Village treehouse (Gaerolas Talvethren, Q475 "A Troubling Breeze"): stock AC mmaps split
-- the curved wooden spiral ramp at a 1.7 yd flat seam halfway up (probed both ways with navpath: lower leg 30.7 yd
-- from ground floor to 9827.5, 424.0, 1312.8; upper leg 27.2 yd from 9829.1, 423.5, 1313.0 to Gaerolas Talvethren).
(8, 1, 9827.5, 424.0, 1312.8, 9829.1, 423.5, 1313.0, 'Teldrassil, Starbreeze Village: treehouse spiral ramp seam'),
-- Darkshore, Auberdine Sentinel Lodge 2nd floor (Sentinel Elissa Starbreeze): same Night Elf spiral ramp mmap split
-- of 1.3 yd halfway up (probed both ways with navpath: lower leg 40.2 yd to 6451.9, 371.1, 19.0; upper leg 25.6 yd
-- from 6451.2, 371.7, 19.9 to the 2nd floor).
(9, 1, 6451.9, 371.1, 19.0, 6451.2, 371.7, 19.9, 'Darkshore, Auberdine: Sentinel Lodge 2nd-floor spiral ramp seam'),
-- Dustwallow Marsh, Mudsprocket Goblin Inn (Brogg Q11158 "Bloodfen Feathers", Innkeeper Axle): stock AC mmaps keep
-- the entire Goblin Inn interior as a 14-polygon disconnected island (x -4632.0..-4612.8, y -3178.7..-3165.6,
-- z 34.9..41.9) separated from Mudsprocket's exterior navmesh across the east front doorway under the porch canopy
-- (probed both ways with navpath at z=34.9 clear of the z=37.9 awning: exterior side reaches Drazzit Dripvalve in
-- 43.9 yd and southwest inn wall in 38.8 yd; interior side at x=-4616.0 sits >3 yd clear of PathGenerator's exterior
-- nearest-poly search box and reaches Brogg in 6.6 yd and Axle in 11.9 yd flat across z=34.9; NAV-11).
(10, 1, -4609.2, -3169.4, 34.9, -4616.0, -3169.4, 34.9, 'Dustwallow Marsh, Mudsprocket: Goblin Inn front doorway'),
-- Tanaris, Gadgetzan Goblin Inn (Innkeeper Fizzgrimble 22681, Dirge Quikcleave 23413): stock AC mmaps split the
-- entire Goblin Inn interior into a 52-polygon disconnected island (x -7176..-7148, y -3859.7..-3829.3, z 8.7..10.5)
-- across the north front doorway beside the mailbox (probed both ways with navpath: exterior side reaches the mailbox
-- in 4.8 yd and Tran'rek in 75.5 yd; interior side at y=-3833.5 sits clear of PathGenerator's exterior nearest-poly
-- box and reaches Fizzgrimble in 8.6 yd and Dirge Quikcleave in 19.2 yd).
(11, 1, -7159.0, -3828.0, 8.9, -7159.0, -3833.5, 9.5, 'Tanaris, Gadgetzan: Goblin Inn front doorway'),
-- Winterspring, Everlook Goblin Inn (Innkeeper Vizzie / Gregor Greystone 42300, Jessica Redpath 42180, Storm
-- Shadowhoof 10431): stock AC mmaps split the entire Goblin Inn interior into a 58-polygon disconnected island
-- (x 6674.7..6703.7, y -4683.5..-4657.1, z 721.8..723.7) across the east front doorway beside the mailbox (probed
-- both ways with navpath: exterior side reaches the mailbox in 2.6 yd and east street in 19.5 yd; interior side at
-- x=6700.5 sits >3 yd clear of PathGenerator's exterior nearest-poly search box and reaches Storm Shadowhoof in
-- 15.1 yd, Gregor in 16.7 yd, and Jessica in 18.8 yd).
(12, 1, 6705.5, -4670.0, 721.8, 6700.5, -4670.0, 722.2, 'Winterspring, Everlook: Goblin Inn front doorway'),
-- Naxxramas, the entrance: the platform's ground ends at the first point, the stairs' begins at the second (probed with
-- navpath from both sides). A raid's tank walks across; members that stopped at the edge stayed there (2026-12-27).
(13, 533, 3012.0, -3444.6, 294.0, 3010.3, -3449.3, 295.2, 'Naxxramas: the stairs at the entrance');
