import importlib.machinery
import importlib.util
import os
import unittest
from unittest import mock

SCRIPT_PATH = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "scripts", "yt-chapters")
)
loader = importlib.machinery.SourceFileLoader("yt_chapters", SCRIPT_PATH)
spec = importlib.util.spec_from_loader(loader.name, loader)
yt_chapters = importlib.util.module_from_spec(spec)
loader.exec_module(yt_chapters)


class YtChaptersTests(unittest.TestCase):
    def test_video_id(self):
        self.assertEqual(yt_chapters.video_id("https://www.youtube.com/watch?v=abc123&list=PL1"), "abc123")
        self.assertEqual(yt_chapters.video_id("https://youtu.be/xyz789?t=42"), "xyz789")
        self.assertEqual(yt_chapters.video_id("https://www.youtube.com/shorts/sh1"), "sh1")
        self.assertEqual(yt_chapters.video_id("https://www.youtube.com/live/lv2"), "lv2")
        self.assertEqual(yt_chapters.video_id("https://www.youtube.com/embed/em3"), "em3")
        self.assertEqual(yt_chapters.video_id("https://example.com/watch?v=abc123"), "")

    def test_validate_url(self):
        self.assertTrue(yt_chapters.validate_url("https://www.youtube.com/watch?v=abc123"))
        self.assertTrue(yt_chapters.validate_url("http://youtu.be/xyz789"))
        self.assertFalse(yt_chapters.validate_url("file:///etc/passwd"))
        self.assertFalse(yt_chapters.validate_url("https://www.youtube.com/results?search_query=foo"))
        self.assertFalse(yt_chapters.validate_url("https://example.com/watch?v=abc123"))

    def test_system_language(self):
        with mock.patch.dict(os.environ, {"LC_ALL": "ru_RU.UTF-8"}, clear=True):
            self.assertEqual(yt_chapters.system_language(), "ru")
            self.assertEqual(yt_chapters.accept_language("ru"), "ru,en;q=0.8")
        with mock.patch.dict(os.environ, {"LANG": "C.UTF-8"}, clear=True):
            self.assertEqual(yt_chapters.system_language(), "en")
            self.assertEqual(yt_chapters.accept_language("en"), "en")
        with mock.patch.dict(os.environ, {"LC_MESSAGES": "de_DE@euro"}, clear=True):
            self.assertEqual(yt_chapters.system_language(), "de")

    def test_walk(self):
        tree = {
            "a": [{"chapterRenderer": {"start": 0}}, {"x": {"chapterRenderer": {"start": 10}}}],
            "b": {"chapterRenderer": {"start": 20}},
        }
        found = list(yt_chapters.walk(tree, "chapterRenderer"))
        self.assertEqual([item["start"] for item in found], [0, 10, 20])


if __name__ == "__main__":
    unittest.main()
