"""Tests for tools/mission-census.py: the parts that need no game."""
import os
import re
import runpy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from missiondata import Brick  # noqa: E402

tool = runpy.run_path(str(Path(__file__).with_name("mission-census.py")))


def brick(members, refs=None, links=(), exposed_inputs=(), exposed_outputs=(), outside=None):
    """members: (name, type) pairs; the rest index into them."""
    return Brick([name for name, _ in members], [kind for _, kind in members], refs=refs or {}, links=list(links),
                 exposed_inputs=list(exposed_inputs), exposed_outputs=list(exposed_outputs), outside=outside)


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
                           ("zrandentity_float32", "a timer"), ("randomselector", "a timer"),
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


def story():
    """Scenes of both kinds, with every way a role names its NPC and every way 47 is bound."""
    members = [("ask butler", "dramahelper_talkto"), ("butler", "npcactor"), ("consulted", "valuebool_basic"),            # 0-2
               ("greet 47", "dramasituation"), ("role butler", "role"), ("47", "zherostandin"), ("greeted", "valuebool_basic"),   # 3-6
               ("react to body", "dramasituation"), ("seen body", "valuebool_basic"),                                   # 7-8
               ("react to door", "dramasituation"),                                                                     # 9
               ("patrol", "dramasituation"), ("role guard", "role"), ("to the gate", "zactorproviderapproach"),
               ("stand at gate", "act_mr_stand"), ("guard", "npcactor"),                                                # 10-14
               ("gossip", "dramasituation"), ("role maid", "role"), ("maids", "zactorprovidercollection"),
               ("maid", "npcactor"), ("role anyone", "role"), ("whoever is near", "zactorproviderapproach"),
               ("stand a", "act_fr_stand"), ("stand b", "act_fr_stand"), ("cook", "npcactor"),                          # 15-23
               ("crowd", "dramasituation"), ("role tagged", "role"), ("by keyword", "zactorproviderkeyword"),           # 24-26
               ("picked", "dramasituation"), ("role picked", "role"), ("these", "zactorproviderdirect"),                # 27-29
               ("elsewhere", "dramasituation"), ("role elsewhere", "role"),                                             # 30-31
               ("vendor", "dramahelper_talkto")]                                                                        # 32
    refs = {0: [("m_pActor", 1)],
            3: [("m_aRoles", 4), ("m_rHeroRole", 5)], 4: [("m_rActorProvider", 1)],
            7: [("m_rHeroRole", 5)],
            10: [("m_aRoles", 11)], 11: [("m_rActorProvider", 12)], 12: [("m_aWaypoints", 13)], 13: [("m_pActor", 14)],
            15: [("m_aRoles", 16), ("m_aRoles", 19)], 16: [("m_rActorProvider", 17)], 17: [("m_aProviders", 18)],
            19: [("m_rActorProvider", 20)], 20: [("m_aWaypoints", 21), ("m_aWaypoints", 22)], 21: [("m_pActor", 18)], 22: [("m_pActor", 23)],
            24: [("m_aRoles", 25)], 25: [("m_rActorProvider", 26)],
            27: [("m_aRoles", 28)], 28: [("m_rActorProvider", 29)], 29: [("m_aActors", 14)],
            30: [("m_aRoles", 31)]}
    links = [(0, 2, "OnDone", "SetTrue"), (3, 6, "OnDone", "SetTrue"), (7, 8, "OnStart", "SetTrue")]
    # A reference that is set and leads out of the brick: 47 bound from elsewhere, an NPC placed elsewhere.
    return brick(members, refs, links, outside={9: ["m_rHeroRole"], 31: ["m_rActorProvider"]})


class Scenes(unittest.TestCase):
    def setUp(self):
        self.brick = story()
        self.row, _ = tool["census"](self.brick)

    def test_a_talk_to_is_a_scene_of_its_own_kind(self):
        self.assertEqual((self.row["scenes"], self.row["placed scenes"], self.row["Talk To scenes"]), (10, 8, 2))

    def test_a_talk_to_writes_through_its_own_outputs(self):
        self.assertEqual(tool["scene_writes"](self.brick, 0), {2})
        self.assertEqual((self.row["scenes: write state"], self.row["placed scenes: write state"], self.row["Talk To scenes: write state"]),
                         (3, 2, 1))

    def test_a_talk_to_has_one_role_its_actor(self):
        self.assertEqual(tool["scene_cast"](self.brick, 0), ["placed"])
        self.assertEqual(tool["scene_cast"](self.brick, 32), ["not resolved"])   # its actor is not in this brick
        self.assertEqual(tool["scene_roles"](self.brick, 0), (1, 1))
        self.assertEqual((self.row["Talk To scenes: one role"], self.row["Talk To scenes: several roles"], self.row["Talk To scenes: no roles"]),
                         (2, 0, 0))

    def test_roles_by_how_they_name_their_npc(self):
        cast = tool["scene_cast"]
        self.assertEqual(cast(self.brick, 3), ["placed"])
        self.assertEqual(cast(self.brick, 10), ["through a provider"])               # one waypoint, one NPC's act
        self.assertEqual(cast(self.brick, 15), ["through a provider", "one of several"])   # a collection of one; waypoints of two NPCs
        self.assertEqual(cast(self.brick, 24), ["not resolved"])                     # by keyword: only known in a running game
        self.assertEqual(cast(self.brick, 27), ["through a provider"])               # a provider that lists its NPC
        self.assertEqual(cast(self.brick, 30), ["not resolved"])                     # the provider is in another brick
        self.assertEqual(cast(self.brick, 7), [])
        self.assertEqual((self.row["roles"], self.row["roles: bind an NPC in the brick"], self.row["roles: through a provider"],
                          self.row["roles: one of several"], self.row["roles: not resolved"]), (9, 2, 3, 1, 3))

    def test_a_waypoint_act_belongs_to_another_scenes_role(self):
        # As the game authors it: the act a provider waits at is played by a role of the NPC's own
        # (routine) scene, and that role names the NPC.
        b = brick([("react", "dramasituation"), ("role", "role"), ("at the desk", "zactorproviderapproach"), ("sit", "act_mr_sit"),
                   ("routine role", "role"), ("clerk", "npcactor"), ("routine", "dramasituation")],
                  refs={0: [("m_aRoles", 1)], 1: [("m_rActorProvider", 2)], 2: [("m_aWaypoints", 3)], 3: [("m_pActor", 4)],
                        4: [("m_rActorProvider", 5)], 6: [("m_aRoles", 4)]})
        self.assertEqual(tool["scene_cast"](b, 0), ["through a provider"])
        self.assertEqual(tool["provided"](b, 2), ({5}, True))

    def test_a_provider_loop_ends(self):
        b = brick([("scene", "dramasituation"), ("role", "role"), ("a", "zactorprovidercollection"), ("b", "zactorprovidercollection")],
                  refs={0: [("m_aRoles", 1)], 1: [("m_rActorProvider", 2)], 2: [("m_aProviders", 3)], 3: [("m_aProviders", 2)]})
        self.assertEqual(tool["scene_cast"](b, 0), ["not resolved"])

    def test_scenes_by_how_far_their_cast_is_known(self):
        self.assertEqual((self.row["placed scenes: cast placed"], self.row["placed scenes: cast through a provider"],
                          self.row["placed scenes: cast one of several"], self.row["placed scenes: cast not resolved"],
                          self.row["placed scenes: no roles"]), (1, 2, 1, 2, 2))
        self.assertEqual((self.row["Talk To scenes: cast placed"], self.row["Talk To scenes: cast not resolved"]), (1, 1))
        self.assertEqual(self.row["scenes: cast placed"], 2)

    def test_the_hero_is_bound_beside_the_roles(self):
        hero = tool["binds_hero"]
        self.assertTrue(hero(self.brick, 0))      # every Talk To: its template's scene binds 47
        self.assertTrue(hero(self.brick, 3))
        self.assertTrue(hero(self.brick, 9))      # bound to a stand-in outside this brick
        self.assertFalse(hero(self.brick, 10))
        self.assertEqual((self.row["scenes: bind the hero"], self.row["placed scenes: bind the hero"], self.row["Talk To scenes: bind the hero"]),
                         (5, 3, 2))
        self.assertEqual((self.row["placed scenes: bind the hero, write state"], self.row["Talk To scenes: bind the hero, write state"]), (2, 1))
        self.assertEqual((self.row["placed scenes: bind only the hero"], self.row["placed scenes: bind only the hero, write state"]), (2, 1))
        self.assertEqual(self.row["Talk To scenes: bind only the hero"], 0)

    def test_scenes_whose_only_participant_is_one_npc(self):
        # What "who runs the scene is who drives its NPC" needs: one role, and 47 not in it.
        self.assertEqual((self.row["scenes: one NPC and no hero"], self.row["placed scenes: one NPC and no hero"],
                          self.row["Talk To scenes: one NPC and no hero"]), (4, 4, 0))

    def test_report_gives_the_two_kinds_apart_and_together(self):
        text = "\n".join(tool["report"](self.row, {}, [self.row]))
        self.assertIn("10 scenes: 8 placed in a brick, 2 inside a Talk To", text)
        for line in ("write state through their own outputs |     3 |      2 |       1",
                     "bind the hero (47) |     5 |      3 |       2",
                     "bind only the hero, and write state |     1 |      1 |       0",
                     "every role an NPC placed in the brick |     2 |      1 |       1",
                     "some role not resolved from the brick |     3 |      2 |       1"):
            self.assertIn(line, text)
        self.assertIn("roles: 9; an NPC placed in the brick 2 (22.2%), one NPC through a provider 3 (33.3%), "
                      "one of several NPCs 1 (11.1%), not resolved from the brick 3 (33.3%)", text)

    def test_a_template_is_read_for_the_scene_inside_it(self):
        template = brick([("DramaSituation", "dramasituation"), ("Role", "role"), ("HeroStandIn", "zherostandin"), ("root", "zentity")],
                         refs={0: [("m_aRoles", 1), ("m_rHeroRole", 2)]})
        self.assertEqual(tool["scenes_inside"](template), [(1, True)])
        self.assertEqual(tool["scenes_inside"](mission()), [(1, False), (2, False), (1, False)])

class CatalogueRule(unittest.TestCase):
    """The mirror of plugin/Src/CatalogueRules.h's IsValueTemplate, and what the story reads and sets."""

    def test_the_same_types_as_the_mod(self):
        for name in ("state", "state_default", "valuebool_basic", "valuebool_timeout", "valuebool_monostable", "valueint_stepcount", "valueint_basic",
                     "valueint", "valuebool", "zvaluebool"):
            self.assertTrue(tool["kept_by_catalogue"](name), name)
        for name in ("valuefloat_get", "valuefloat", "valuefloat_basic", "valuebool_set", "valuebool_poll", "valuebool_operation_signal", "valuebool_preserved",
                     "valueinterpolator_startstop", "valueint_comparator", "npcactor", "dramasituation", "dramahelper_talkto", "role",
                     "statecontrolproxy", "valueint_evaluation", "state_get", "state_set", "persistentbool", "zpersistentbool"):
            self.assertFalse(tool["kept_by_catalogue"](name), name)

    def test_what_a_scene_reads_through_a_getter_and_sets(self):
        b = brick([("scene", "dramasituation"), ("get", "valuebool_get"), ("stage", "state"), ("done", "valuebool_basic")],
                  refs={0: [("m_aEnableConditions", 1)], 1: [("m_rValueEntity", 2)]},
                  links=[(0, 3, "OnDone", "SetTrue")])
        found = tool["story_values"](b)
        self.assertEqual(found.get(2), {"read"})
        self.assertEqual(found.get(3), {"set"})
        kept, left = tool["catalogue_check"](b)
        self.assertEqual(sum(kept.values()), 2)
        self.assertEqual(sum(left.values()), 0)

    def test_the_same_local_writers_as_the_mod(self):
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "plugin", "Src", "CatalogueRules.h")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        listed = re.search(r"c_Types\[\] = \{(.*?)\};", text, re.S).group(1)
        self.assertEqual(set(re.findall(r'"(\w+)"', listed)), tool["LOCAL_WRITERS"])

    def test_a_value_only_a_sensor_of_ones_own_player_writes_is_left_out(self):
        b = brick([("scene", "dramasituation"), ("in sight", "valuebool_basic"), ("emitter", "zaieventemitterentity"), ("done", "valuebool_basic")],
                  refs={0: [("m_aEnableConditions", 1), ("m_aEnableConditions", 3)]},
                  links=[(2, 1, "HitmanInVision", "SetValue"), (2, 3, "HitmanInVision", "SetValue"), (0, 3, "OnDone", "SetTrue")])
        kept, left = tool["catalogue_check"](b)
        self.assertEqual((sum(kept.values()), sum(left.values())), (1, 1))

    def test_a_machine_keeps_every_state_in_its_list(self):
        # A StateConditional is no value template, but the machine sends which of its states is current.
        b = brick([("scene", "dramasituation"), ("a", "stateconditional"), ("loop", "statecontrol"), ("b", "stateconditional")],
                  refs={0: [("m_aEnableConditions", 1), ("m_aEnableConditions", 3)], 2: [("states", 1)]})
        kept, left = tool["catalogue_check"](b)
        self.assertEqual((sum(kept.values()), sum(left.values())), (1, 1))


if __name__ == "__main__":
    unittest.main()
