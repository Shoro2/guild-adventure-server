-- Clear stale per-bot quest blocks for quests now handled by QuestInteraction (drop-to-summon, goober-summoned
-- droppers, key-locked quest chests, reagent-craft items, death-summon gossip credit), patrolling mob tracking,
-- and direct-turn-in Unique reward checks.
DELETE FROM `ga_bot_quest_block`
WHERE `quest_id` IN (3483, 5054, 5056, 5206, 5211, 5245, 5401, 5405, 5503, 5781);
