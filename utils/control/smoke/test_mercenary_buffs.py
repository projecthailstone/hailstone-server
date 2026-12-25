"""Private JSON evidence checker for six-phase buff lifecycle verification."""

import json
import os
import subprocess
import sys
import tempfile
import unittest


def verify(data):
    """Verify a six-phase buff lifecycle evidence array.

    Args:
        data: A list of exactly 6 dicts representing ordered phases.

    Raises:
        ValueError: On any structural or semantic validation failure.
    """
    if not isinstance(data, list):
        raise ValueError("Evidence must be a JSON array")

    if len(data) != 6:
        raise ValueError("Evidence must contain exactly 6 phase objects")

    required_keys = {"phase", "merc_id", "buffs", "active"}
    buff_required_keys = {"spell_id", "remaining", "initial"}

    # Validate each observation's top-level structure
    for i, obs in enumerate(data):
        if not isinstance(obs, dict):
            raise ValueError(f"Observation {i} must be an object")
        if set(obs.keys()) != required_keys:
            raise ValueError(f"Observation {i} has incorrect keys")
        if not isinstance(obs["phase"], str):
            raise ValueError(f"Observation {i} phase must be a string")
        if not isinstance(obs["merc_id"], int) or isinstance(obs["merc_id"], bool):
            raise ValueError(f"Observation {i} merc_id must be a positive integer")
        if obs["merc_id"] < 1:
            raise ValueError(f"Observation {i} merc_id must be positive")
        if not isinstance(obs["buffs"], list):
            raise ValueError(f"Observation {i} buffs must be an array")
        if not isinstance(obs["active"], bool):
            raise ValueError(f"Observation {i} active must be a boolean")

    # Validate phase names in order
    expected_phases = ["saved", "resumed", "faded", "reloaded", "cleared", "final"]
    for i, obs in enumerate(data):
        if obs["phase"] != expected_phases[i]:
            raise ValueError(f"Observation {i} phase mismatch")

    # Validate merc_id consistency across all observations
    merc_id = data[0]["merc_id"]
    for i, obs in enumerate(data):
        if obs["merc_id"] != merc_id:
            raise ValueError("merc_id changed between observations")

    # Validate buff structure in each observation
    for i, obs in enumerate(data):
        for j, buff in enumerate(obs["buffs"]):
            if not isinstance(buff, dict):
                raise ValueError(f"Observation {i} buff {j} must be an object")
            if set(buff.keys()) != buff_required_keys:
                raise ValueError(f"Observation {i} buff {j} has incorrect keys")
            for key in ("spell_id", "remaining", "initial"):
                if not isinstance(buff[key], int) or isinstance(buff[key], bool):
                    raise ValueError(
                        f"Observation {i} buff {j} field {key} must be a positive integer"
                    )
                if buff[key] < 1:
                    raise ValueError(
                        f"Observation {i} buff {j} field {key} must be positive"
                    )
            if buff["remaining"] > buff["initial"]:
                raise ValueError(
                    f"Observation {i} buff {j} remaining exceeds initial"
                )

    # Validate active flags match expected phase semantics
    expected_active = [False, True, False, True, False, True]
    for i, obs in enumerate(data):
        if obs["active"] != expected_active[i]:
            raise ValueError(f"Observation {i} active flag incorrect for phase")

    # Phase 0 (saved): exactly two buffs with distinct spell_ids
    saved_buffs = data[0]["buffs"]
    if len(saved_buffs) != 2:
        raise ValueError("Saved phase must have exactly 2 buffs")
    saved_spell_ids = [b["spell_id"] for b in saved_buffs]
    if len(set(saved_spell_ids)) != 2:
        raise ValueError("Saved phase buff spell_ids must be distinct")

    # Phase 1 (resumed): same two buffs as saved (same spell_ids, same order)
    resumed_buffs = data[1]["buffs"]
    if len(resumed_buffs) != 2:
        raise ValueError("Resumed phase must have exactly 2 buffs")
    resumed_spell_ids = [b["spell_id"] for b in resumed_buffs]
    if resumed_spell_ids != saved_spell_ids:
        raise ValueError("Resumed phase buffs must match saved phase spell_ids in order")

    # Phase 2 (faded): only the second buff from saved, inactive
    faded_buffs = data[2]["buffs"]
    if len(faded_buffs) != 1:
        raise ValueError("Faded phase must have exactly 1 buff")
    if faded_buffs[0]["spell_id"] != saved_spell_ids[1]:
        raise ValueError("Faded phase buff must be the second saved spell")

    # Phase 3 (reloaded): only the second buff from saved, active
    reloaded_buffs = data[3]["buffs"]
    if len(reloaded_buffs) != 1:
        raise ValueError("Reloaded phase must have exactly 1 buff")
    if reloaded_buffs[0]["spell_id"] != saved_spell_ids[1]:
        raise ValueError("Reloaded phase buff must be the second saved spell")

    # Phase 4 (cleared): empty buffs
    if len(data[4]["buffs"]) != 0:
        raise ValueError("Cleared phase must have no buffs")

    # Phase 5 (final): active but empty buffs
    if len(data[5]["buffs"]) != 0:
        raise ValueError("Final phase must have no buffs")

    # Cross-observation invariants for the first spell (saved -> resumed)
    saved_first = saved_buffs[0]
    resumed_first = resumed_buffs[0]
    if saved_first["initial"] != resumed_first["initial"]:
        raise ValueError("Initial value changed for first spell between saved and resumed")
    if resumed_first["remaining"] > saved_first["remaining"]:
        raise ValueError("Remaining increased for first spell between saved and resumed")

    # Cross-observation invariants for the second spell (saved -> resumed -> faded -> reloaded)
    saved_second = saved_buffs[1]
    resumed_second = resumed_buffs[1]
    if saved_second["initial"] != resumed_second["initial"]:
        raise ValueError("Initial value changed for second spell between saved and resumed")
    if resumed_second["remaining"] > saved_second["remaining"]:
        raise ValueError("Remaining increased for second spell between saved and resumed")

    if saved_second["initial"] != faded_buffs[0]["initial"]:
        raise ValueError("Initial value changed for second spell between saved and faded")
    if faded_buffs[0]["remaining"] > resumed_second["remaining"]:
        raise ValueError("Remaining increased for second spell between resumed and faded")

    if saved_second["initial"] != reloaded_buffs[0]["initial"]:
        raise ValueError("Initial value changed for second spell between saved and reloaded")
    if reloaded_buffs[0]["remaining"] > faded_buffs[0]["remaining"]:
        raise ValueError("Remaining increased for second spell between faded and reloaded")


def _make_buff(spell_id, remaining, initial):
    return {"spell_id": spell_id, "remaining": remaining, "initial": initial}


def _make_obs(phase, merc_id, buffs, active):
    return {"phase": phase, "merc_id": merc_id, "buffs": buffs, "active": active}


def _valid_evidence():
    """Build a minimal valid six-phase evidence array."""
    return [
        _make_obs("saved", 101, [_make_buff(7, 30, 60), _make_buff(12, 50, 100)], False),
        _make_obs("resumed", 101, [_make_buff(7, 28, 60), _make_buff(12, 45, 100)], True),
        _make_obs("faded", 101, [_make_buff(12, 30, 100)], False),
        _make_obs("reloaded", 101, [_make_buff(12, 28, 100)], True),
        _make_obs("cleared", 101, [], False),
        _make_obs("final", 101, [], True),
    ]


class TestVerifyPositive(unittest.TestCase):
    def test_valid_evidence_passes(self):
        verify(_valid_evidence())

    def test_large_merc_id(self):
        data = [
            _make_obs("saved", 999999, [_make_buff(1, 10, 20), _make_buff(2, 5, 15)], False),
            _make_obs("resumed", 999999, [_make_buff(1, 8, 20), _make_buff(2, 4, 15)], True),
            _make_obs("faded", 999999, [_make_buff(2, 3, 15)], False),
            _make_obs("reloaded", 999999, [_make_buff(2, 2, 15)], True),
            _make_obs("cleared", 999999, [], False),
            _make_obs("final", 999999, [], True),
        ]
        verify(data)

    def test_remaining_equals_initial(self):
        data = [
            _make_obs("saved", 1, [_make_buff(5, 60, 60), _make_buff(9, 30, 30)], False),
            _make_obs("resumed", 1, [_make_buff(5, 60, 60), _make_buff(9, 30, 30)], True),
            _make_obs("faded", 1, [_make_buff(9, 20, 30)], False),
            _make_obs("reloaded", 1, [_make_buff(9, 18, 30)], True),
            _make_obs("cleared", 1, [], False),
            _make_obs("final", 1, [], True),
        ]
        verify(data)


class TestVerifyNegative(unittest.TestCase):
    def test_not_a_list(self):
        with self.assertRaises(ValueError):
            verify({"phase": "saved"})

    def test_wrong_length(self):
        with self.assertRaises(ValueError):
            verify(_valid_evidence()[:5])

    def test_duplicate_spell_id_in_saved(self):
        data = _valid_evidence()
        data[0]["buffs"][1]["spell_id"] = 7  # duplicate of first
        with self.assertRaises(ValueError):
            verify(data)

    def test_order_swap_resumed_vs_saved(self):
        data = _valid_evidence()
        data[1]["buffs"] = [data[1]["buffs"][1], data[1]["buffs"][0]]
        with self.assertRaises(ValueError):
            verify(data)

    def test_dropped_buff_in_resumed(self):
        data = _valid_evidence()
        data[1]["buffs"] = [data[1]["buffs"][0]]  # only one buff
        with self.assertRaises(ValueError):
            verify(data)

    def test_changed_merc_id(self):
        data = _valid_evidence()
        data[3]["merc_id"] = 202
        with self.assertRaises(ValueError):
            verify(data)

    def test_restored_expired_buff_in_faded(self):
        data = _valid_evidence()
        # Add back the first buff to faded (should only have second)
        data[2]["buffs"] = [_make_buff(7, 10, 60), _make_buff(12, 30, 100)]
        with self.assertRaises(ValueError):
            verify(data)

    def test_increased_duration_between_saved_and_resumed(self):
        data = _valid_evidence()
        # First spell remaining increases from saved to resumed
        data[1]["buffs"][0]["remaining"] = 35  # was 30 in saved
        with self.assertRaises(ValueError):
            verify(data)

    def test_increased_duration_between_resumed_and_faded(self):
        data = _valid_evidence()
        # Second spell remaining increases from resumed to faded
        data[2]["buffs"][0]["remaining"] = 55  # was 45 in resumed
        with self.assertRaises(ValueError):
            verify(data)

    def test_changed_initial_between_observations(self):
        data = _valid_evidence()
        data[1]["buffs"][0]["initial"] = 99  # was 60 in saved
        with self.assertRaises(ValueError):
            verify(data)

    def test_boolean_spell_id_rejected(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["spell_id"] = True
        with self.assertRaises(ValueError):
            verify(data)

    def test_boolean_remaining_rejected(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["remaining"] = False
        with self.assertRaises(ValueError):
            verify(data)

    def test_boolean_initial_rejected(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["initial"] = True
        with self.assertRaises(ValueError):
            verify(data)

    def test_boolean_merc_id_rejected(self):
        data = _valid_evidence()
        for obs in data:
            obs["merc_id"] = True
        with self.assertRaises(ValueError):
            verify(data)

    def test_active_as_string_rejected(self):
        data = _valid_evidence()
        data[0]["active"] = "false"
        with self.assertRaises(ValueError):
            verify(data)

    def test_zero_spell_id_rejected(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["spell_id"] = 0
        with self.assertRaises(ValueError):
            verify(data)

    def test_negative_merc_id_rejected(self):
        data = _valid_evidence()
        for obs in data:
            obs["merc_id"] = -5
        with self.assertRaises(ValueError):
            verify(data)

    def test_remaining_exceeds_initial(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["remaining"] = 100  # initial is 60
        with self.assertRaises(ValueError):
            verify(data)

    def test_float_spell_id_rejected(self):
        data = _valid_evidence()
        data[0]["buffs"][0]["spell_id"] = 7.5
        with self.assertRaises(ValueError):
            verify(data)

    def test_wrong_phase_order(self):
        data = _valid_evidence()
        data[0]["phase"] = "resumed"
        data[1]["phase"] = "saved"
        with self.assertRaises(ValueError):
            verify(data)

    def test_extra_keys_rejected(self):
        data = _valid_evidence()
        data[0]["extra"] = "oops"
        with self.assertRaises(ValueError):
            verify(data)

    def test_missing_key_rejected(self):
        data = _valid_evidence()
        del data[0]["merc_id"]
        with self.assertRaises(ValueError):
            verify(data)

    def test_buffs_not_a_list(self):
        data = _valid_evidence()
        data[0]["buffs"] = "not a list"
        with self.assertRaises(ValueError):
            verify(data)

    def test_cleared_has_buffs(self):
        data = _valid_evidence()
        data[4]["buffs"] = [_make_buff(7, 1, 60)]
        with self.assertRaises(ValueError):
            verify(data)

    def test_final_has_buffs(self):
        data = _valid_evidence()
        data[5]["buffs"] = [_make_buff(12, 1, 100)]
        with self.assertRaises(ValueError):
            verify(data)

    def test_faded_wrong_spell(self):
        data = _valid_evidence()
        data[2]["buffs"] = [_make_buff(7, 10, 60)]  # should be spell 12
        with self.assertRaises(ValueError):
            verify(data)


    def test_boolean_buff_fields_rejected(self):
        for changes in ({"spell_id": True}, {"remaining": True},
                        {"remaining": 1, "initial": True}):
            with self.subTest(changes=changes):
                data = _valid_evidence()
                for obs in data[:2]:
                    obs["buffs"][0].update(changes)
                with self.assertRaises(ValueError):
                    verify(data)

def _unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("Duplicate key")
    return obj


class TestCLI(unittest.TestCase):
    def test_valid_evidence(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            path = os.path.join(tmpdir, "valid.json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump(_valid_evidence(), f)
            result = subprocess.run(
                [sys.executable, __file__, str(path)],
                capture_output=True, text=True, check=False, cwd=tmpdir,
            )
            self.assertEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "PASS\n")
            self.assertEqual(result.stderr, "")

    def test_invalid_empty_array(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            path = os.path.join(tmpdir, "invalid.json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump([], f)
            result = subprocess.run(
                [sys.executable, __file__, str(path)],
                capture_output=True, text=True, check=False, cwd=tmpdir,
            )
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "FAIL\n")
            self.assertEqual(result.stderr, "")

    def test_deeply_nested_malformed(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            path = os.path.join(tmpdir, "deep.json")
            with open(path, "w", encoding="utf-8") as f:
                f.write("[" * 100_000 + "]" * 100_000)
            result = subprocess.run(
                [sys.executable, __file__, str(path)],
                capture_output=True, text=True, check=False, cwd=tmpdir,
            )
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "FAIL\n")
            self.assertEqual(result.stderr, "")

    def test_duplicate_key_invalid_first_value(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            path = os.path.join(tmpdir, "dup.json")
            raw = json.dumps(_valid_evidence()).replace(
                '"initial": 60', '"initial": -1, "initial": 60', 1)
            with open(path, "w", encoding="utf-8") as f:
                f.write(raw)
            result = subprocess.run(
                [sys.executable, __file__, str(path)],
                capture_output=True, text=True, check=False, cwd=tmpdir,
            )
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "FAIL\n")
            self.assertEqual(result.stderr, "")


def main():
    if len(sys.argv) != 2:
        print("FAIL")
        sys.exit(1)

    try:
        with open(sys.argv[1], "r", encoding="utf-8") as f:
            data = json.load(f, object_pairs_hook=_unique_object)
        verify(data)
        print("PASS")
    except (ValueError, OSError, RecursionError):
        print("FAIL")
        sys.exit(1)


if __name__ == "__main__":
    main()
