"""Unit tests verifying shared/test_vectors.json against Python J1939 encoders."""

import json
import unittest
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parent.parent
CONFIG_PATH = ROOT_DIR / "shared" / "j1939_config.json"
VECTORS_PATH = ROOT_DIR / "shared" / "test_vectors.json"


def round_u8(value: float) -> int:
    if value <= 0.0:
        return 0
    if value >= 255.0:
        return 255
    return int(value + 0.5)


def round_u16(value: float) -> int:
    if value <= 0.0:
        return 0
    if value >= 65535.0:
        return 65535
    return int(value + 0.5)


def build_id(priority: int, pgn: int, sa: int) -> int:
    return (((priority & 0x07) << 26) | ((pgn & 0x3FFFF) << 8) | (sa & 0xFF)) & 0x1FFFFFFF


def extract_id(can_id: int) -> tuple[int, int, int]:
    priority = (can_id >> 26) & 0x07
    pgn = (can_id >> 8) & 0x3FFFF
    sa = can_id & 0xFF
    return priority, pgn, sa


def encode_signal(msg_cfg: dict, value: float, unused_byte: int = 0xFF) -> list[int]:
    payload = [unused_byte] * 8
    idx = msg_cfg["start_byte_1based"] - 1
    length = msg_cfg["length_bytes"]
    scale = msg_cfg["scale"]
    offset = msg_cfg["offset"]
    raw_float = (value - offset) / scale

    if length == 1:
        payload[idx] = round_u8(raw_float)
    elif length == 2:
        raw = round_u16(raw_float)
        payload[idx] = raw & 0xFF
        payload[idx + 1] = (raw >> 8) & 0xFF
    else:
        raise ValueError(f"Unsupported signal length: {length}")
    return payload


def decode_signal(msg_cfg: dict, payload: list[int]) -> float:
    idx = msg_cfg["start_byte_1based"] - 1
    length = msg_cfg["length_bytes"]
    scale = msg_cfg["scale"]
    offset = msg_cfg["offset"]

    if length == 1:
        raw = payload[idx]
    elif length == 2:
        raw = payload[idx] | (payload[idx + 1] << 8)
    else:
        raise ValueError(f"Unsupported signal length: {length}")
    return raw * scale + offset


class TestJ1939Encoding(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.config = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
        cls.vectors = json.loads(VECTORS_PATH.read_text(encoding="utf-8"))

    def test_id_vectors(self) -> None:
        reserved = set(self.config["addresses"]["reserved_do_not_use"])
        for vec in self.vectors["id_vectors"]:
            with self.subTest(name=vec["name"]):
                sa = int(vec["sa"], 16)
                self.assertNotIn(sa, reserved)
                can_id = build_id(vec["priority"], vec["pgn"], sa)
                expected = int(vec["expected_id_hex"], 16)
                self.assertEqual(can_id, expected)
                prio, pgn, parsed_sa = extract_id(can_id)
                self.assertEqual((prio, pgn, parsed_sa), (vec["priority"], vec["pgn"], sa))

    def test_payload_vectors_encode_and_decode(self) -> None:
        unused = self.config["protocol"]["unused_byte"]
        messages = self.config["messages"]
        for vec in self.vectors["payload_vectors"]:
            msg_name = vec["message"]
            with self.subTest(message=msg_name, desc=vec["description"]):
                msg_cfg = messages[msg_name]
                expected_bytes = [int(b, 16) for b in vec["bytes_hex"]]
                encoded = encode_signal(msg_cfg, vec["value"], unused_byte=unused)
                self.assertEqual(encoded, expected_bytes)

                decoded = decode_signal(msg_cfg, encoded)
                self.assertAlmostEqual(decoded, vec["value"], places=4)

                bounds = msg_cfg["bounds"]
                in_bounds = bounds["min"] <= decoded <= bounds["max"]
                self.assertEqual(in_bounds, vec["in_bounds"])


if __name__ == "__main__":
    unittest.main()
