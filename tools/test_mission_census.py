"""Tests for tools/mission-census.py: the parts that need no game."""
import runpy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from missiondata import Brick  # noqa: E402

tool = runpy.run_path(str(Path(__file__).with_name("mission-census.py")))


def brick(members, refs=None, links=(), exposed_inputs=(), exposed_outputs=()):
    """members: (name, type) pairs; the rest index into them."""
    return Brick([name for name, _ in members], [kind for _, kind in members], refs=refs or {}, links=list(links),
                 exposed_inputs=list(exposed_inputs), exposed_outputs=list(exposed_outputs))


def kinds(causes):
    return {kind for kind, _ in causes}


class Sorting(unittest.TestCase):
    def test_a_value_is_set_and_a_worked_out_one_is_not_state(self):
        for name in ("valuebool_basic", "valueint_stepcount", "valuebool_timeout", "zpersistentbool", "valuefloat_basic"):
            self.assertTrue(tool["is_value"](name), name)
        for name in ("valuebool_proxy", "valuebool_delayed", "valuebool_poll", "valuebool_set", "valueint_evaluation",
                     "valueinterpolator_startstop", "dramasituation", "enableconditions"):
            self.assertFalse(tool["is_value"](name), name)
        self.assertTrue(tool["is_holder"]("state"))

    def test_setters_include_a_state_machine(self):
        for name in ("valuebool_set", "state_set", "statecontrol", "statecontrolproxy"):
            self.assertTrue(tool["is_setter"](name), name)

    def test_causes_by_type_name(self):
        for name, kind in (("dramasituation", "a scene"), ("dramasituationproxy", "a scene"),
                           ("dramahelper_talkto", "the player"), ("ld_bulldog_dialogueoptions", "the player"),
                           ("zitemspawner", "the player"), ("socialactortargetbyoutfit_greeting", "the player"),
                           ("volumetriggercharacter", "an area trigger"), ("zactordeathentity", "an NPC's life or death"), ("zactoralivecondition", "an NPC's life or death"),
                           ("herospawn", "a mission event"), ("zheroinventorycondition", "the player"), ("zlistenerdistancemeasurerentity", "an area trigger"),
                           ("setpiece_bulldog_trap_fountain", "a prop"), ("setpiecehelpers_activator_singlepress", "the player"),
                           ("timersimple", "a timer"), ("act_stand", "an NPC or a line"), ("conversation", "an NPC or a line"),
                           ("zsequenceentity", "a cutscene"), ("herospawnsequencedirector", "a cutscene"),
                           ("zobjectivecompletedentity", "a mission event"), ("valuebool_basic", "other state"), ("state", "other state"),
                           ("signalfork", None), ("valuebool_poll", None), ("ztriggerswitchentity", None)):
            self.assertEqual(tool["cause_of"](name), kind, name)


class Walk(unittest.TestCase):
    def test_a_setter_is_followed_back_through_what_passes_signals_on(self):
        b = brick([("scene", "dramasituation"), ("fork", "signalfork"), ("set", "state_set")],
                  links=[(0, 1, "OnDone", "In"), (1, 2, "Out01", "SetTrue")])
        self.assertEqual(tool["input_causes"](b, 2, "SetTrue"), {("a scene", 0)})

    def test_only_wires_into_that_pin_count(self):
        b = brick([("scene", "dramasituation"), ("item", "zitemspawner"), ("value", "valuebool_basic")],
                  links=[(0, 2, "OnStart", "SetTrue"), (1, 2, "OnPickup", "SetFalse")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetTrue")), {"a scene"})
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetFalse")), {"the player"})

    def test_a_poll_is_walked_through_to_what_triggers_it(self):
        b = brick([("death", "zactordeathentity"), ("poll", "valuebool_poll"), ("value", "valuebool_basic")],
                  links=[(0, 1, "OnDead", "Poll"), (1, 2, "PollValue", "SetValue")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetValue")), {"an NPC's life or death"})

    def test_a_worked_out_value_nothing_triggers_is_other_state(self):
        b = brick([("operation", "valuebool_operation"), ("value", "valuebool_basic")], links=[(0, 1, "OnValue", "SetValue")])
        self.assertEqual(kinds(tool["input_causes"](b, 1, "SetValue")), {"other state"})

    def test_a_worked_out_value_is_followed_to_what_it_reads(self):
        b = brick([("alive?", "zactoralivecondition"), ("operation", "valuebool_operation"), ("value", "valuebool_basic"),
                   ("in library", "volumetriggercharacter"), ("flag", "valuebool_basic")],
                  refs={1: [("m_aValues", 0), ("m_aValues", 3)]}, links=[(1, 2, "OnValue", "SetValue")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetValue")), {"an NPC's life or death", "an area trigger"})
        b.refs[1] = [("m_aValues", 4)]
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetValue")), {"other state"})

    def test_a_triggered_poll_is_caused_by_its_trigger_not_by_what_it_reads(self):
        b = brick([("scene", "dramasituation"), ("poll", "valuebool_poll"), ("value", "valuebool_basic"), ("alive?", "zactoralivecondition")],
                  refs={1: [("m_rValueEntity", 3)]}, links=[(0, 1, "OnDone", "Poll"), (1, 2, "PollValue", "SetValue")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetValue")), {"a scene"})

    def test_a_value_changing_is_other_state(self):
        b = brick([("first", "valuebool_basic"), ("second", "valuebool_basic")], links=[(0, 1, "OnTrue", "SetTrue")])
        self.assertEqual(kinds(tool["input_causes"](b, 1, "SetTrue")), {"other state"})

    def test_an_exposed_input_is_followed_to_what_is_wired_to_the_exposer(self):
        b = brick([("timer", "timersimple"), ("group", "zentity"), ("value", "valuebool_basic")],
                  links=[(0, 1, "OnTimeout", "Arm")], exposed_inputs=[(1, "Arm", 2, "SetTrue")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetTrue")), {"a timer"})

    def test_an_exposed_input_nothing_is_wired_to_is_named(self):
        b = brick([("group", "zentity"), ("value", "valuebool_basic")], exposed_inputs=[(0, "Arm", 1, "SetTrue")])
        self.assertEqual(kinds(tool["input_causes"](b, 1, "SetTrue")), {tool["NO_DRIVER"]})
        self.assertIn((1, "SetTrue"), tool["writing_inputs"](b))

    def test_an_exposed_output_comes_from_inside(self):
        b = brick([("item", "zitemspawner"), ("group", "zentity"), ("value", "valuebool_basic")],
                  links=[(1, 2, "OnTaken", "SetTrue")], exposed_outputs=[(0, "OnPickup", 1, "OnTaken")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetTrue")), {"the player"})

    def test_a_dead_end_is_named_by_its_type(self):
        b = brick([("receiver", "zeventreceiverentity_void"), ("value", "valuebool_basic")], links=[(0, 1, "EventReceived", "SetTrue")])
        self.assertEqual(kinds(tool["input_causes"](b, 1, "SetTrue")), {"not sorted: zeventreceiverentity_void"})

    def test_a_loop_of_relays_ends(self):
        b = brick([("a", "signalfork"), ("b", "signalfork"), ("value", "valuebool_basic")],
                  links=[(0, 1, "Out", "In"), (1, 0, "Out", "In"), (1, 2, "Out", "SetTrue")])
        self.assertEqual(kinds(tool["input_causes"](b, 2, "SetTrue")), {"not sorted: signalfork"})


def mission():
    members = [("butler scene", "dramasituation"), ("role", "role"), ("butler", "npcactor"), ("set escorting", "state_set"),
               ("escorting", "state"), ("clue item", "zitemspawner"), ("clue found", "valuebool_basic"),              # 0-6
               ("mixed", "valuebool_basic"), ("crowd scene", "dramasituation"), ("role a", "role"), ("role b", "role"),
               ("guard", "npcactor"), ("maid", "npcactor"), ("ambient scene", "dramasituation"), ("role c", "role"),   # 7-14
               ("provider", "zactorproviderapproach"), ("alive", "valuebool_operation"), ("is alive", "valuebool_basic"),
               ("untouched", "valuebool_basic"), ("machine", "statecontrol"), ("stage", "state"), ("camera", "zsecuritysystemcamera"),
               ("copy", "valuebool_proxy")]                                                                           # 15-22
    refs = {0: [("m_aRoles", 1)], 1: [("m_rActorProvider", 2)], 3: [("m_rState", 4)],
            8: [("m_aRoles", 9), ("m_aRoles", 10)], 9: [("m_rActorProvider", 11)], 10: [("m_rActorProvider", 12)],
            13: [("m_aRoles", 14)], 14: [("m_rActorProvider", 15)], 19: [("states", 20)]}
    links = [(0, 3, "OnDone", "SetTrue"), (8, 3, "OnDone", "SetTrue"),        # two scenes, one setter pin
             (5, 6, "OnPickup", "SetTrue"),
             (0, 7, "OnStart", "SetTrue"), (5, 7, "OnPickup", "SetTrue"),     # two kinds on one pin
             (16, 17, "OnValue", "SetValue"),                                 # worked out from other state
             (0, 19, "OnDone", "NextState"),                                  # a state machine stepped by a scene
             (21, 6, "OnSpotted", "SetFalse"), (5, 6, "OnDropped", "SetFalse")]   # a known kind and something not sorted
    return brick(members, refs, links)


class Census(unittest.TestCase):
    def setUp(self):
        self.brick = mission()
        self.row, self.unsorted = tool["census"](self.brick)

    def test_what_counts_as_state(self):
        self.assertEqual((self.row["values"], self.row["states"], self.row["worked-out value entities"]), (4, 2, 2))

    def test_inputs_by_cause(self):
        self.assertEqual(self.row["writing inputs"], 6)
        self.assertEqual(self.row["inputs: a scene"], 2)             # the setter, and the state machine
        self.assertEqual(self.row["inputs: a scene, more than one"], 1)
        self.assertEqual(self.row["inputs: the player"], 1)
        self.assertEqual(self.row["inputs: other state"], 1)
        self.assertEqual(self.row["inputs: several kinds"], 1)
        self.assertEqual(self.row["inputs: one kind and something not sorted"], 1)
        self.assertEqual(self.unsorted, {"zsecuritysystemcamera": 1})

    def test_holders_gather_their_pins_setters_and_state_machine(self):
        holders = tool["holder_causes"](self.brick, tool["writing_inputs"](self.brick))
        self.assertEqual(holders[4], {"a scene"})        # through the setter that names it
        self.assertEqual(holders[20], {"a scene"})       # through its state machine
        self.assertEqual(holders[17], {"other state"})
        self.assertEqual(holders[18], set())
        self.assertEqual(self.row["holders: written only by other state"], 1)
        self.assertEqual(self.row["holders: no writer in this brick"], 1)
        self.assertEqual(self.row["holders: several kinds of cause"], 1)

    def test_scenes(self):
        self.assertEqual(tool["scene_writes"](self.brick, 0), {4, 7, 20})
        self.assertEqual(tool["scene_writes"](self.brick, 13), set())
        self.assertEqual(tool["scene_roles"](self.brick, 0), (1, 1))
        self.assertEqual(tool["scene_roles"](self.brick, 8), (2, 2))
        self.assertEqual(tool["scene_roles"](self.brick, 13), (1, 0))   # through a provider: the NPC isn't in the wiring
        self.assertEqual((self.row["scenes"], self.row["scenes: write state"], self.row["scenes: one role"], self.row["scenes: several roles"]),
                         (3, 2, 2, 1))

    def test_report_gives_both_shares(self):
        text = "\n".join(tool["report"](self.row, self.unsorted, [self.row]))
        self.assertIn("one kind of cause: 4 of 6 (66.7%); one kind that is not other state: 3 (50.0%)", text)
        self.assertIn("scene-caused inputs that more than one scene can signal: 1 of 2", text)
        self.assertIn("of the scenes with roles, one role: 2 of 3 (66.7%)", text)
        self.assertIn("not sorted: zsecuritysystemcamera 1", text)


if __name__ == "__main__":
    unittest.main()
