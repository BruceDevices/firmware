
# Guition ADC compatibility for ESP32_Button. Register only during a PIO pre-script.
def register_guition_adc(env):
    if env.subst("$PIOENV") != "guition-jc3248w535":
        return

    from pathlib import Path
    from tempfile import TemporaryDirectory
    import subprocess

    root = Path(env.subst("$PROJECT_DIR"))
    source = (root / "lib/ESP32_Button/src/original/button_adc.c").resolve()
    patch = root / "patches/guition-jc3248w535/esp32-button-adc.patch"
    if not source.is_file() or not patch.is_file():
        raise RuntimeError("Missing ESP32_Button ADC source or Guition ADC patch")

    def guition_adc_object(env, node):
        if Path(node.srcnode().get_abspath()).resolve() != source:
            return node
        # Never apply the patch inside the shared submodule.
        with TemporaryDirectory(prefix="guition-adc-") as tmp:
            copy = Path(tmp) / source.name
            copy.write_bytes(source.read_bytes())
            cmd = ["git", "apply", "--no-index", "-p3"]
            def check(*flags):
                return subprocess.run(cmd + ["--check", *flags, str(patch)],
                                      cwd=tmp, capture_output=True).returncode == 0
            forward, reverse = check(), check("--reverse")
            if forward == reverse:
                raise RuntimeError("Ambiguous or incompatible ESP32_Button ADC patch")
            if forward:
                subprocess.run(cmd + [str(patch)], cwd=tmp, check=True)
            data = copy.read_bytes()

        out = Path(env.subst("$BUILD_DIR")) / "guition-adc" / source.name
        out.parent.mkdir(parents=True, exist_ok=True)
        if not out.exists() or out.read_bytes() != data:
            out.write_bytes(data)
        print("Guition ADC:", "patched build copy" if forward else "already patched", out)
        return env.Object(target=str(out) + ".o", source=str(out),
                          CPPPATH=[str(source.parent)] + list(env.get("CPPPATH", [])))

    env.AddBuildMiddleware(guition_adc_object, "*button_adc.c")


Import("env")
register_guition_adc(env)
