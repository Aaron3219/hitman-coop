"""Tests for tools/prompt-coverage.py: the parts that need no game."""
import runpy
import struct
import unittest
from pathlib import Path

tool = runpy.run_path(str(Path(__file__).with_name("prompt-coverage.py")))
Brick, TALK = tool["Brick"], tool["TALK_TEMPLATE"]


class Lz4(unittest.TestCase):
    def test_literals_only(self):
        self.assertEqual(tool["lz4_block"](bytes([0x50]) + b"hello", 5), b"hello")

    def test_a_match_that_overlaps_itself_repeats(self):
        # "ab", then a match 2 back of length 6: ababab.
        block = bytes([0x22]) + b"ab" + struct.pack("<H", 2)
        self.assertEqual(tool["lz4_block"](block, 8), b"abababab")

    def test_a_wrong_size_is_refused(self):
        with self.assertRaises(ValueError):
            tool["lz4_block"](bytes([0x50]) + b"hello", 6)

    def test_a_match_before_the_start_is_refused(self):
        with self.assertRaises(ValueError):
            tool["lz4_block"](bytes([0x10]) + b"a" + struct.pack("<H", 5), 5)


class Kinds(unittest.TestCase):
    def test_types_are_sorted_by_their_template_or_class_name(self):
        for name, kind in (("valuebool_basic", "shared value"), ("ValueBool_Timeout", "shared value"), ("state", "shared state"),
                           ("dramasituation", "scene running"), ("dramahelper_talkto", "scene running"),
                           ("zherokeywordcondition", "hero disguise or items"), ("dialoglinecondition", "line playing"),
                           ("actstatecondition", "NPC act or state"), ("act_mr_stand_basic", "NPC act or state"),
                           ("setpiece_bulldog_sit", "NPC act or state")):
            self.assertEqual(tool["classify"](name), kind, name)

    def test_an_unknown_type_is_named_not_dropped(self):
        self.assertEqual(tool["classify"]("zsomethingnew"), "other: zsomethingnew")

    def test_wiring_holds_nothing_of_its_own(self):
        for name in ("valuebool_set", "state_set", "state_get", "valuebool_operation"):
            self.assertEqual(tool["classify"](name), "other: " + name)

    def test_names_that_only_contain_act_are_not_npc_acts(self):
        self.assertEqual(tool["classify"]("interactionhelper"), "other: interactionhelper")

    def test_a_volume_tests_47_unless_it_lists_other_characters(self):
        brick = Brick(["npc area", "hero area", "Alexa", "HeroStandIn", "bare area"],
                      ["volumetriggercharacter", "volumetriggercharacter", "npcactor", "zherostandin", "volumetriggercharacter"],
                      refs={0: [("characters", 2)], 1: [("characters", 3)]})
        self.assertEqual(tool["classify"](brick.types[0], brick, 0), "character in area")
        self.assertEqual(tool["classify"](brick.types[1], brick, 1), "hero in area")
        self.assertEqual(tool["classify"](brick.types[4], brick, 4), "hero in area")


def butler():
    """Two prompts on one actor, alternatives of each other, with one outcome between them."""
    names = ["see crime scene", "introduce yourself", "47 is investigator", "pending or snooping", "pending", "snooping",
             "butler talking", "react to 47", "set escorting", "escorting", "butler", "alexa alive", "not alive",
             "clue found", "clue item", "set clue", "story", "47 near butler"]
    types = [TALK, TALK, "zherokeywordcondition", "enableconditions", "state", "state",
             "enableconditions", "dramasituation", "state_set", "state", "npcactor", "valuebool_basic", "zinvertedcondition",
             "valuebool_basic", "zitemspawner", "valuebool_set", "statecontrol", "volumetriggercharacter"]
    refs = {
        0: [("m_aEnableConditions", 2), ("m_aEnableConditions", 3), ("BusyConditions", 6), ("m_pActor", 10)],
        1: [("m_aEnableConditions", 2), ("m_aEnableConditions", 3), ("m_aStartConditions", 12), ("m_pActor", 10)],
        3: [("m_aValues", 4), ("m_aValues", 5)],
        6: [("m_aValues", 7)],
        7: [("m_aStartConditions", 17), ("m_aEnableConditions", 13)],   # what the scene itself waits for
        8: [("m_rState", 9)],
        12: [("m_rCondition", 11)],
        15: [("m_rValueEntity", 13)],
        16: [("states", 4), ("states", 5)],
    }
    links = [(0, 8, "OnDone", "SetTrue"), (1, 8, "OnDone", "SetTrue"), (0, 11, "OnStart", "SetFalse"), (14, 15, "OnPickup", "SetTrue")]
    return Brick(names, types, refs=refs, links=links)


OFFER, BUSY = tool["OFFER_LISTS"], (tool["BUSY_LIST"],)


class Conditions(unittest.TestCase):
    def test_offer_conditions_are_followed_down_to_what_they_read(self):
        self.assertEqual(set(tool["inputs_of"](butler(), 0, OFFER)), {2, 4, 5})

    def test_busy_conditions_are_their_own_list(self):
        self.assertEqual(set(tool["inputs_of"](butler(), 0, BUSY)), {7})

    def test_an_inverted_condition_reads_its_value(self):
        self.assertEqual(set(tool["inputs_of"](butler(), 1, OFFER)), {2, 4, 5, 11})

    def test_the_condition_nodes_on_the_way_are_kept(self):
        self.assertEqual(tool["inputs_of"](butler(), 0, OFFER)[4], {3})

    def test_a_scenes_own_conditions_are_followed_only_when_asked(self):
        self.assertEqual(set(tool["inputs_of"](butler(), 0, BUSY, through_scenes=True)), {7, 13, 17})

    def test_rows_sort_a_prompts_inputs_by_kind(self):
        rows = {row["name"]: row for row in tool["analyse"](butler())}
        row = rows["see crime scene"]
        self.assertEqual({kind: len(members) for kind, members in row["offer"].items()}, {"hero disguise or items": 1, "shared state": 2})
        self.assertEqual({kind: len(members) for kind, members in row["busy"].items()}, {"scene running": 1})
        self.assertEqual({kind: len(members) for kind, members in row["behind"].items()}, {"shared value": 1, "hero in area": 1})
        self.assertEqual(row["actor"], 10)

    def test_an_outcome_is_what_a_setter_names_and_never_the_setter_or_what_onstart_sets(self):
        self.assertEqual(tool["outcome_targets"](butler(), 0), {9})

    def test_prompts_with_one_outcome_between_them_are_grouped(self):
        self.assertEqual(tool["same_outcome_groups"](tool["analyse"](butler())), {9: {0, 1}})

    def test_prompts_on_one_actor_with_the_same_inputs_are_alternatives(self):
        brick = butler()
        brick.refs[1] = [ref for ref in brick.refs[1] if ref[0] != "m_aStartConditions"]
        self.assertEqual(tool["same_input_groups"](tool["analyse"](brick)), [{0, 1}])
        self.assertEqual(tool["same_input_groups"](tool["analyse"](butler())), [])

    def test_a_writer_is_a_setter_a_pin_or_the_state_machine(self):
        brick = butler()
        self.assertTrue(tool["has_writer"](brick, 9))    # the setter names it
        self.assertTrue(tool["has_writer"](brick, 11))   # a pin sets it
        self.assertTrue(tool["has_writer"](brick, 4))    # a state of a state machine
        self.assertFalse(tool["has_writer"](brick, 2))

    def test_a_value_only_a_pickup_sets_is_the_heros_doing(self):
        brick = butler()
        self.assertTrue(tool["set_by_the_hero_only"](brick, 13))
        self.assertFalse(tool["set_by_the_hero_only"](brick, 9))   # prompts set it
        self.assertFalse(tool["set_by_the_hero_only"](brick, 4))   # nothing does


class Summary(unittest.TestCase):
    def test_totals_and_what_a_build_sent(self):
        brick = butler()
        text = "\n".join(tool["summarise"]({7: tool["analyse"](brick)}, {7: brick}, {"protocol 47": {(7, 3), (7, 11)}}))
        self.assertIn("2 Talk To prompts in 1 bricks.", text)
        self.assertIn("reads 4 distinct inputs", text)
        self.assertIn("2  shared state; protocol 47: 0 sent, 2 more under a sent condition", text)
        self.assertIn("1  shared value; protocol 47: 1 sent, 0 more under a sent condition", text)
        self.assertIn("whether its actor is busy (its busy conditions) reads 1:", text)
        self.assertIn("wait for 2 more of their own", text)
        self.assertIn("2  shared state plus the hero's own disguise, items or place", text)
        self.assertIn("1  also scenes running, NPCs or lines playing", text)
        self.assertIn("several prompts): 2", text)
        self.assertIn("of the 3 shared inputs: 0 are only ever set by something 47 does", text)


class Archives(unittest.TestCase):
    def test_the_start_of_a_block_can_be_read_from_a_cut_source(self):
        block = bytes([0xF0, 5]) + bytes(range(20)) + bytes([0x50]) + b"hello"
        self.assertEqual(tool["lz4_block"](block[:12], 25, first=8), bytes(range(8)))


class Keys(unittest.TestCase):
    def test_keys_are_odd_and_differ_by_member_and_by_form(self):
        first, second = tool["value_keys"](0x4F945201F83AB1, 1), tool["value_keys"](0x4F945201F83AB1, 2)
        self.assertTrue(all(key & 1 for key in first + second))
        self.assertEqual(len(set(first + second)), 4)


if __name__ == "__main__":
    unittest.main()
