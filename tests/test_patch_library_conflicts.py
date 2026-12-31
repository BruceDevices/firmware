import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


PATCH_SCRIPT = Path(__file__).resolve().parents[1] / "patch_library_conflicts.py"


class SamYieldPatchTests(unittest.TestCase):
    def test_patch_declaration_and_calls_is_idempotent(self):
        for declaration in ("yield()", "yield(void)", "yield ( void )"):
            with self.subTest(declaration=declaration), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = root / ".pio" / "libdeps" / "board" / "ESP8266SAM" / "src" / "render.c"
                source.parent.mkdir(parents=True)
                source.write_text(f"static void {declaration} {{}}\nvoid render(void) {{ yield(); }}\n")

                for _ in range(2):
                    subprocess.run([sys.executable, str(PATCH_SCRIPT)], cwd=root, check=True, capture_output=True)
                    self.assertEqual(
                        source.read_text(),
                        "static void sam_yield(void) {}\nvoid render(void) { sam_yield(); }\n",
                    )

    def test_repairs_previously_renamed_calls(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / ".pio" / "libdeps" / "board" / "ESP8266SAM" / "src" / "render.c"
            source.parent.mkdir(parents=True)
            source.write_text("static void yield(void) {}\nvoid render(void) { sam_yield(); }\n")

            subprocess.run([sys.executable, str(PATCH_SCRIPT)], cwd=root, check=True, capture_output=True)
            self.assertEqual(
                source.read_text(),
                "static void sam_yield(void) {}\nvoid render(void) { sam_yield(); }\n",
            )


if __name__ == "__main__":
    unittest.main()
