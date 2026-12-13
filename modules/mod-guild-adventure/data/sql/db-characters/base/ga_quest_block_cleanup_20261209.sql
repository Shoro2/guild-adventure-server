-- Quests the planner can do now, whose "no_progress" blocks guild bots collected before (they would keep the quests
-- "learned": left alone by every AI-played character). Applied once by the DB updater; a bot that fails again is counted
-- afresh.
-- The three crystal pylons of Un'Goro Crater (4285, 4287, 4288): hand rows of kind 'talk_go' in ga_quest_event_template
-- only greeted the pylon; their credit comes from the pylon's gossip option, which the traced SmartAI plan picks.
-- "All Along the Watchtowers" (5097): the Beacon Torch is put down beside each Andorhal tower now (a placesObject plan);
-- before, the planner tried helpful spells on the towers.
DELETE FROM `ga_bot_quest_block`
WHERE `reason` = 'no_progress'
  AND `quest_id` IN (4285, 4287, 4288, 5097);
