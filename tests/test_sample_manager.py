# SPDX-License-Identifier: MPL-2.0
"""Static integration checks for the offline Web MIDI sample-bank manager."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PAGE = ROOT / "site" / "samples" / "index.html"
HOME = ROOT / "site" / "index.html"
SITE_BUILDER = ROOT / "tools" / "site.py"


class SampleManagerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.html = PAGE.read_text(encoding="utf-8")
        cls.home = HOME.read_text(encoding="utf-8")
        cls.builder = SITE_BUILDER.read_text(encoding="utf-8")

    def test_homepage_links_to_sample_manager(self):
        self.assertIn('href="samples/"', self.home)

    def test_offline_site_builder_copies_complete_site_tree(self):
        self.assertIn('shutil.copytree(APP / "site", out)', self.builder)
        self.assertIn("write_offline_files(out)", self.builder)

    def test_manager_uses_expected_device_namespace_and_commands(self):
        for token in ("manufacturer:0x7D", "product0:0x4D", "product1:0x53",
                      "INFO:1", "BEGIN:11", "WRITE:12", "END:13",
                      "ERASE:14", "HEADER:16", "ABORT:18"):
            self.assertIn(token, self.html)

    def test_manager_requires_sysex_and_uses_acknowledged_transfers(self):
        for token in ('requestMIDIAccess({sysex:true})', "transact(CMD.ERASE",
                      "transactRetry(CMD.WRITE", "transactRetry(CMD.HEADER",
                      "transact(CMD.END", "transact(CMD.ABORT",
                      "async function transactRetry"):
            self.assertIn(token, self.html)

    def test_manager_validates_bank_before_upload(self):
        for token in ("function validateBank", "crc32(bytes.subarray(BANK.header))",
                      "BANK.marker", "populated.length!==count",
                      "checkpoint+checkpointBytes>regionEnd"):
            self.assertIn(token, self.html)

    def test_manager_has_no_remote_script_or_style_dependencies(self):
        self.assertIsNone(re.search(r'<script[^>]+src\s*=\s*"https?://', self.html, re.I))
        self.assertIsNone(re.search(r'<link[^>]+href\s*=\s*"https?://', self.html, re.I))

    def test_manager_javascript_syntax_when_node_is_available(self):
        import shutil
        import subprocess
        import tempfile
        node = shutil.which("node")
        if not node:
            self.skipTest("Node.js is not installed")
        match = re.search(r"<script>(.*?)</script>", self.html, re.S)
        self.assertIsNotNone(match)
        with tempfile.TemporaryDirectory() as temp:
            script = Path(temp) / "sample_manager.js"
            script.write_text(match.group(1), encoding="utf-8")
            subprocess.run([node, "--check", str(script)], check=True)

    def test_manager_explains_flash_erase_and_secure_context(self):
        self.assertIn("erases the 25 reserved 4 KiB sample-bank sectors", self.html)
        self.assertIn("127.0.0.1", self.html)


if __name__ == "__main__":
    unittest.main()
