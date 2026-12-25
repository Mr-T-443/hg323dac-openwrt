#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Unit tests for tools/check_docs_links.py."""

import tempfile
import unittest
from pathlib import Path

import check_docs_links as checker


class CheckDocsLinksTest(unittest.TestCase):
    def test_valid_and_duplicate_headings(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            other = root / "other.md"
            other.write_text("# Setup Guide\n\n## Details\n\n## Details\n", encoding="utf-8")
            main = root / "main.md"
            main.write_text(
                "# Main\n\n"
                "See [setup](other.md#setup-guide), [d1](other.md#details), [d2](other.md#details-1).\n"
                "```md\n"
                "[ignored](missing.md#nope)\n"
                "```\n",
                encoding="utf-8",
            )
            cache = {}
            self.assertEqual(checker.check_links(main, cache), [])

    def test_broken_link_and_anchor(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            other = root / "other.md"
            other.write_text("# Real Heading\n", encoding="utf-8")
            main = root / "main.md"
            main.write_text(
                "[badfile](nope.md)\n[badanchor](other.md#missing-anchor)\n",
                encoding="utf-8",
            )
            errs = checker.check_links(main, {})
            self.assertEqual(len(errs), 2)
            self.assertIn("broken link", errs[0])
            self.assertIn("broken anchor", errs[1])

    def test_privacy_hits_and_allowlist(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bad = root / "bad.md"
            bad.write_text(
                "mac=aa:bb:cc:dd:ee:ff\n"
                "path=/home/alice/secret\n"
                "token=ghp_0123456789abcdefghij\n"
                "password=supersecret\n",
                encoding="utf-8",
            )
            errs = checker.check_privacy(bad)
            self.assertEqual(len(errs), 4)

            good = root / "good.md"
            good.write_text(
                "bench=192.168.5.1\n"
                "sha=c5b717015444\n"
                "psk=<PSK>\n"
                "password=deadbeef1234\n",
                encoding="utf-8",
            )
            self.assertEqual(checker.check_privacy(good), [])

    def test_cli_exit_codes(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "doc.md"
            p.write_text("# Hello\n\n[self](#hello)\n", encoding="utf-8")
            self.assertEqual(checker.main(["--privacy", str(p)]), 0)
            p.write_text("[broken](missing.md)\n", encoding="utf-8")
            self.assertEqual(checker.main([str(p)]), 1)


if __name__ == "__main__":
    unittest.main()
