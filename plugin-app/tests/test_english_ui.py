"""Check English runtime strings, clean native menus and DTC coverage offline."""
import io
import re
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'toolchain'))
from stats_app_resources import generate

# Match comments as whole tokens so example strings inside comments are ignored.
TOKENS = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:[^"\\]|\\.)*"', re.S)

class EnglishUI(unittest.TestCase):
    def test_runtime_strings_are_english(self):
        paths = list((ROOT/'src').glob('*.cpp')) + list((ROOT/'src').glob('*.hpp'))
        paths += list((ROOT.parent/'src').glob('*.c'))
        for path in paths:
            for token in TOKENS.findall(path.read_text()):
                if token.startswith('"'):
                    self.assertNotRegex(token, r'[\u4e00-\u9fff]', str(path))
                    self.assertNotIn('Built By', token)
                    self.assertNotIn('Github.com/cerary', token)

    def test_resources_are_english_without_author_footer(self):
        with tempfile.TemporaryDirectory() as tmp:
            generate(Path(tmp))
            xml = ET.fromstring((Path(tmp)/'MiniStatsApp.xml').read_bytes())
            self.assertIsNone(xml.find('.//textIdModel[@id="411"]'))
            self.assertIsNone(xml.find('.//label[@id="611"]'))
            self.assertIsNone(xml.find('.//hmiAction[@target="15"]'))
            self.assertIsNotNone(xml.find('.//focusEvent[@id="95"]'))
            with zipfile.ZipFile(Path(tmp)/'MiniStatsApp_ALL_Texts.zip') as z:
                for name in z.namelist():
                    text = z.read(name).decode()
                    self.assertNotRegex(text, r'[\u4e00-\u9fff]')
                    self.assertNotIn('Built By', text)
                    self.assertIn('Console / Clear & Settings', text)
                    self.assertIn('Cancel and return', text)

    def test_dtc_dictionary_preserves_coverage(self):
        source = (ROOT/'src/stats_dtc_dict.hpp').read_text()
        entries = re.findall(r'\{ (0x[0-9A-Fa-f]+)u, "([^"]+)" \}', source)
        self.assertEqual(len(entries), 139)
        self.assertEqual(len({code for code, _ in entries}), 139)
        for _, description in entries:
            self.assertTrue(description.isascii())
            self.assertTrue(description.strip())

if __name__ == '__main__':
    unittest.main()
