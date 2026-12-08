# -*- coding: utf-8 -*-
"""后端核心逻辑单测（不加载模型，几秒跑完）。

    python -m unittest discover -s tests -v
"""
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "src")))

import torch  # noqa: E402

from stemdeck import audio, engines, fftfix, registry  # noqa: E402


class TestRegistry(unittest.TestCase):
    def test_all_models_registered_and_available(self):
        rows = engines.describe()
        self.assertGreaterEqual(len(rows), 3)
        for r in rows:
            self.assertEqual(r["missing"], [], "%s 缺件：%s" % (r["id"], r["missing"]))

    def test_unknown_model_reports(self):
        self.assertTrue(registry.check("nope"))


class TestEngines(unittest.TestCase):
    def test_tracks_match_entry(self):
        for model_id, entry in registry.models().items():
            eng = engines.build(model_id)
            self.assertEqual([t.key for t in eng.tracks], entry["tracks"])
            self.assertEqual(eng.sample_rate, entry["sample_rate"])
            self.assertIn(eng.page, ("film", "music"))

    def test_resolve(self):
        self.assertEqual(engines.resolve(engine="bandit"), "bandit_multi")
        self.assertEqual(engines.resolve(model_id="htdemucs_ft"), "htdemucs_ft")
        with self.assertRaises(KeyError):
            engines.resolve(engine="nope")

    def test_filter_tracks(self):
        eng = engines.build("bandit_multi")
        stems = {"speech": torch.zeros(2, 10), "music": torch.zeros(2, 10),
                 "sfx": torch.zeros(2, 10)}
        self.assertEqual(sorted(eng.filter_tracks(stems, ["speech", "sfx"])),
                         ["sfx", "speech"])
        self.assertEqual(len(eng.filter_tracks(stems, [])), 3)
        self.assertEqual(sorted(eng.filter_tracks(stems, ["nope", "music"])), ["music"])


class TestAudioIO(unittest.TestCase):
    def test_save_wav_does_not_overwrite_by_default(self):
        tmp = tempfile.mkdtemp()
        p = os.path.join(tmp, "a_speech.wav")
        x = torch.zeros(2, 4800)
        p1 = audio.save_wav(p, x, 48000)
        p2 = audio.save_wav(p, x, 48000)
        self.assertEqual(os.path.basename(p1), "a_speech.wav")
        self.assertEqual(os.path.basename(p2), "a_speech_1.wav")
        p3 = audio.save_wav(p, x, 48000, overwrite=True)
        self.assertEqual(p3, p1)

    def test_load_missing_raises(self):
        with self.assertRaises(audio.AudioError):
            audio.load_audio(os.path.join(tempfile.gettempdir(), "不存在_%d.wav" % os.getpid()))


class TestFftFix(unittest.TestCase):
    def test_idempotent(self):
        first = fftfix.install()
        second = fftfix.install()
        self.assertIn(first, (True, False))
        self.assertFalse(second)
        self.assertTrue(fftfix.status())


class TestCatalogParity(unittest.TestCase):
    """catalog（服务端用，不导入 torch）与 engines（推理侧）口径必须一致。"""

    def test_describe_matches_engines(self):
        from stemdeck import catalog

        a = {r["id"]: r for r in catalog.describe()}
        b = {r["id"]: r for r in engines.describe()}
        self.assertEqual(sorted(a), sorted(b))
        for model_id in b:
            for field in ("engine", "title", "page", "sample_rate", "tracks", "missing"):
                self.assertEqual(a[model_id][field], b[model_id][field],
                                 "%s 的 %s 两处口径不一致" % (model_id, field))

    def test_resolve_matches_engines(self):
        from stemdeck import catalog

        for engine in ("bandit", "mdx23c", "demucs"):
            self.assertEqual(catalog.resolve(engine=engine),
                             engines.resolve(engine=engine))
        with self.assertRaises(KeyError):
            catalog.resolve(engine="nope")

    def test_final_name_matches_save_wav(self):
        from stemdeck import proto

        tmp = tempfile.mkdtemp()
        try:
            x = torch.zeros(2, 4800)
            name1 = proto.final_name(tmp, "a", "speech")
            p1 = audio.save_wav(os.path.join(tmp, "a_speech.wav"), x, 48000)
            self.assertEqual(os.path.basename(p1), name1)
            name2 = proto.final_name(tmp, "a", "speech")
            p2 = audio.save_wav(os.path.join(tmp, "a_speech.wav"), x, 48000)
            self.assertEqual(os.path.basename(p2), name2)
            self.assertNotEqual(name1, name2)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
