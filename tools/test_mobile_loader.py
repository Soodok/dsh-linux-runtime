#!/usr/bin/env python3
"""Check the loader and filter generator together across the two Android ABIs."""

import re
import subprocess
import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class MobileLoaderTests(unittest.TestCase):
    def test_guest_runtime_includes_mobile_compatibility(self):
        src = (ROOT / "src/dsh_alpine.c").read_text(encoding="utf-8")
        for token in (
            "SYS_clone3", "SYS_getpgrp", "SYS_accept4", "SYS_signalfd4",
            '"PYTHONHOME"', "envp_has_", "ldr_crash", "g_resolve_missing",
        ):
            with self.subTest(token=token):
                self.assertIn(token, src)

    def test_generated_filter_matches_source_for_each_abi(self):
        src = (ROOT / "src/dsh_alpine.c").read_text(encoding="utf-8")
        inline = re.search(
            r"struct sock_filter f\[\] = \{.*?#if defined\(DSH_ARCH_AARCH64\)"
            r"(.*?)#else(.*?)#endif", src, re.S,
        )
        # Each branch is a complete filter. End-of-line comments do not affect the bytecode.
        self.assertIsNotNone(inline)

        def instructions(text):
            text = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
            return re.findall(r"BPF_(?:JUMP|STMT)\s*\([^\n]*\)", text)

        for abi, body in zip(("aarch64", "x86_64"), inline.groups()):
            with self.subTest(abi=abi):
                output = subprocess.check_output(
                    [sys.executable, str(ROOT / "tools/gen_bpf_tree.py"), abi],
                    encoding="utf-8",
                )
                self.assertEqual(instructions(output), instructions(body))
                for line in instructions(body):
                    match = re.search(r",\s*(\d+),\s*(\d+)\)$", line)
                    if match:
                        self.assertLessEqual(max(map(int, match.groups())), 255)


if __name__ == "__main__":
    unittest.main()
