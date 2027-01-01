"""Run with Python 3.11+ and the packaged launcher. No APKs or personal data required."""
import os
from pathlib import Path
import runpy
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

LAUNCHER = Path(sys.argv.pop(1)).resolve()


class F7Launcher(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        home = Path(tmp.name)
        self.folder = home / "Jogo F7" / "F7"
        self.folder.mkdir(parents=True)
        self.config = self.folder / "port.toml"
        self.config.write_bytes(b"# My usual settings\n")
        self.policy = self.folder / "auto-backups.txt"
        self.backups = self.folder / "Backups"
        env = {f"XDG_{k}_HOME": str(home / k) for k in ("DATA", "CACHE", "CONFIG", "STATE")}
        env.update(HOME=str(home), PB3_CONFIG=str(self.config), PB3_F7_ASSETS="custom assets")
        changes = patch.dict(os.environ, env)
        changes.start()
        self.addCleanup(changes.stop)
        for key in ("PB3_DATA", "PB3_EXT", "PB3_FOTO_DIR", "PB3_F7_SAFE"):
            os.environ.pop(key, None)
        with patch.object(sys, "argv", [str(LAUNCHER)]):
            self.engine = types.SimpleNamespace(**runpy.run_path(str(LAUNCHER)))
        import mantenimiento
        self.maint = mantenimiento
        self.control = self.engine.Control()
        self.saves = Path(self.engine.PARTIDAS)
        self.file = self.saves / "data" / "progress"
        self.file.parent.mkdir(parents=True)
        self.file.write_bytes(b"one")

    def snapshot(self):
        return self.maint.auto_backup(self.engine, self.control)

    def test_guarded_restore_and_retention(self):
        manual = self.maint.respaldar(self.engine, self.control)
        self.assertIsNone(self.snapshot())
        self.policy.write_text("3\n")
        photo = self.file.parent / "fotos" / "private.png"
        photo.parent.mkdir()
        photo.write_bytes(b"personal")
        first = self.snapshot()
        self.assertFalse((self.backups / first / "partidas/data/fotos").exists())
        self.assertIsNone(self.snapshot())
        (self.backups / "notes").write_text("private")
        for value in (b"two", b"three", b"four"):
            self.file.write_bytes(value)
            saved = self.snapshot()
        self.assertFalse((self.backups / first).exists())
        copies = self.maint.listar_respaldos(self.engine)
        self.assertEqual(len(copies), 4)
        self.assertIn(manual, {d["id"] for d in copies})
        self.file.write_bytes(b"newer")
        before = self.maint.restaurar(self.engine, self.control, "auto-" + saved)
        self.assertEqual(self.file.read_bytes(), b"four")
        self.assertEqual(photo.read_bytes(), b"personal")
        self.assertEqual((self.backups / "notes").read_text(), "private")
        self.assertEqual((self.maint.respaldos(self.engine) / before / "partidas/data/progress").read_bytes(), b"newer")

    def test_disabled_invalid_and_isolated(self):
        for value in ("0", "-1", "10000", "broken", "3garbage"):
            self.policy.write_text(value)
            self.assertIsNone(self.snapshot())
        self.policy.write_text("5")
        with patch.dict(os.environ, PB3_DATA=str(self.saves / "data")):
            self.assertIsNone(self.snapshot())
        self.file.unlink()
        self.assertIsNone(self.snapshot())
        self.assertFalse(self.backups.exists())

    def test_damaged_snapshot_and_failed_publication(self):
        self.policy.write_text("3")
        first = self.snapshot()
        damaged = self.backups / first / "partidas/data/progress"
        damaged.write_bytes(b"changed")
        self.assertIsNotNone(self.snapshot())
        with self.assertRaises(self.maint.configuracion.ErrorConfig):
            self.maint.restaurar(self.engine, self.control, "auto-" + first)
        self.file.write_bytes(b"two")
        self.snapshot()
        self.file.write_bytes(b"three")
        with patch.object(self.engine, "renombrar", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                self.snapshot()
        self.assertEqual(len(list(self.backups.iterdir())), 3)
        self.assertTrue(damaged.is_file())
        self.assertEqual(self.file.read_bytes(), b"three")

    def test_safe_mode_restores_environment_even_after_failure(self):
        original = self.config.read_bytes()
        with self.assertRaisesRegex(RuntimeError, "test"):
            with self.engine.f7_safe_mode():
                temporary = Path(os.environ["PB3_CONFIG"])
                self.assertNotEqual(temporary, self.config)
                self.assertNotIn("PB3_F7_ASSETS", os.environ)
                self.assertEqual(os.environ["PB3_F7_SAFE"], "1")
                self.assertEqual(self.engine.entorno_juego("lib")["PB3_CONFIG"], str(temporary))
                temporary.write_bytes(b"temporary")
                raise RuntimeError("test")
        self.assertFalse(temporary.exists())
        self.assertNotIn("PB3_F7_SAFE", os.environ)
        self.assertEqual(os.environ["PB3_F7_ASSETS"], "custom assets")
        self.assertEqual(os.environ["PB3_CONFIG"], str(self.config))
        self.assertEqual(self.config.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()
