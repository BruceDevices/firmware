#!/usr/bin/env python3

import argparse
import math
import re
from dataclasses import dataclass
from html import escape
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
THEME_SOURCE = ROOT / "src/core/settingsColor.h"


@dataclass(frozen=True)
class Colors:
    name: str
    primary: int
    secondary: int
    background: int


def parse_entries(name: str, fields: int) -> list[tuple[str, ...]]:
    source = THEME_SOURCE.read_text(encoding="utf-8")
    match = re.search(rf"{name}\[\] = \{{(.*?)\n\}};", source, re.DOTALL)
    if not match:
        raise ValueError(f"Cannot find {name} in {THEME_SOURCE}")
    pattern = (
        r'\{"([^"]+)"'
        + r",\s*(0x[0-9A-Fa-f]+|[A-Z0-9_]+)" * (fields - 1)
        + r"\s*\}"
    )
    entries = re.findall(pattern, match.group(1))
    if not entries:
        raise ValueError(f"Cannot parse {name} in {THEME_SOURCE}")
    return entries


def parse_legacy_themes() -> list[Colors]:
    source = THEME_SOURCE.read_text(encoding="utf-8")
    definitions = dict(re.findall(r"^#define\s+(UI_COLOR_[A-Z_]+)\s+(0x[0-9A-Fa-f]+)$", source, re.MULTILINE))
    definitions["UI_COLOR_DEFAULT_PRI"] = definitions.get("UI_COLOR_DEFAULT_PRI", "0xA80F")
    definitions["UI_COLOR_DEFAULT_SEC"] = definitions.get("UI_COLOR_DEFAULT_SEC", "0xCB76")
    definitions["UI_COLOR_DEFAULT_BG"] = definitions.get("UI_COLOR_DEFAULT_BG", "0x0000")
    themes = []
    for name, primary, secondary, background in parse_entries("UI_COLORS", 4):
        values = []
        for value in (primary, secondary, background):
            resolved = definitions[value] if value in definitions else value
            if resolved.startswith("0x"):
                values.append(int(resolved, 16))
            else:
                values.append(0)
        themes.append(Colors(f"Legacy - {name}", *values))
    return themes


def rgb565(value: int) -> tuple[int, int, int]:
    return (
        round(((value >> 11) & 0x1F) * 255 / 31),
        round(((value >> 5) & 0x3F) * 255 / 63),
        round((value & 0x1F) * 255 / 31),
    )


def rgb888(value: int) -> str:
    return "#{:02X}{:02X}{:02X}".format(*rgb565(value))


def luminance(value: int) -> float:
    channels = [channel / 255 for channel in rgb565(value)]
    linear = [channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4 for channel in channels]
    return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2]


def contrast(first: int, second: int) -> float:
    first_luminance = luminance(first)
    second_luminance = luminance(second)
    return (max(first_luminance, second_luminance) + 0.05) / (
        min(first_luminance, second_luminance) + 0.05
    )


def parse_accents() -> list[tuple[str, int, int, int, int]]:
    accents = []
    for name, dark_primary, dark_secondary, light_primary, light_secondary in parse_entries(
        "UI_ACCENTS", 5
    ):
        accents.append(
            (
                name,
                int(dark_primary, 16),
                int(dark_secondary, 16),
                int(light_primary, 16),
                int(light_secondary, 16),
            )
        )
    return accents


def composed_themes() -> tuple[list[Colors], list[Colors]]:
    dark: list[Colors] = []
    light: list[Colors] = []
    for name, dark_primary, dark_secondary, light_primary, light_secondary in parse_accents():
        for contrast_name, primary, secondary, background in (
            ("Standard", dark_primary, dark_secondary, 0x0000),
            ("High Contrast", 0xFFFF, dark_primary, 0x0000),
        ):
            dark.append(Colors(f"Dark {contrast_name} - {name}", primary, secondary, background))
        for contrast_name, primary, secondary, background in (
            ("Standard", light_primary, light_secondary, 0xFFFF),
            ("High Contrast", 0x0000, light_primary, 0xFFFF),
        ):
            light.append(Colors(f"Light {contrast_name} - {name}", primary, secondary, background))
    return dark, light


def check_contrast(themes: list[Colors]) -> None:
    failures = []
    for theme in themes:
        high_contrast = "High Contrast" in theme.name
        primary_minimum = 7.0 if high_contrast else 4.5
        secondary_minimum = 4.5 if high_contrast else 3.0
        primary_ratio = contrast(theme.primary, theme.background)
        secondary_ratio = contrast(theme.secondary, theme.background)
        if primary_ratio < primary_minimum or secondary_ratio < secondary_minimum:
            failures.append(
                f"{theme.name}: primary {primary_ratio:.2f}, secondary {secondary_ratio:.2f}"
            )
    if failures:
        raise SystemExit("Theme contrast failures:\n" + "\n".join(failures))


def svg_card(theme: Colors, x: int, y: int) -> str:
    background = rgb888(theme.background)
    primary = rgb888(theme.primary)
    secondary = rgb888(theme.secondary)
    return f"""
<g transform="translate({x},{y})">
  <rect width="292" height="142" rx="8" fill="{background}" stroke="{primary}" stroke-width="3"/>
  <text x="12" y="22" fill="{primary}" font-family="monospace" font-size="13">{escape(theme.name)}</text>
  <text x="12" y="48" fill="{primary}" font-family="monospace" font-size="16">Primary menu text</text>
  <text x="12" y="68" fill="{secondary}" font-family="monospace" font-size="13">Secondary detail text</text>
  <rect x="12" y="80" width="178" height="28" rx="4" fill="{primary}"/>
  <text x="20" y="99" fill="{background}" font-family="monospace" font-size="14">Selected option</text>
  <line x1="215" y1="129" x2="254" y2="90" stroke="{primary}" stroke-width="3"/>
  <polygon points="254,90 239,92 252,105" fill="{primary}"/>
  <text x="12" y="130" fill="#009900" font-family="monospace" font-size="11">OK</text>
  <text x="45" y="130" fill="#CC2222" font-family="monospace" font-size="11">ERROR</text>
</g>"""


def contact_sheet_geometry(theme_count: int) -> tuple[int, int, int, int, int, int, int]:
    columns = 3
    card_width = 292
    card_height = 142
    gap = 12
    header = 42
    rows = math.ceil(theme_count / columns)
    width = columns * card_width + (columns + 1) * gap
    height = header + rows * card_height + (rows + 1) * gap
    return columns, card_width, card_height, gap, header, width, height


def write_svg_contact_sheet(path: Path, title: str, themes: list[Colors]) -> None:
    columns, card_width, card_height, gap, header, width, height = contact_sheet_geometry(
        len(themes)
    )
    cards = []
    for index, theme in enumerate(themes):
        x = gap + (index % columns) * (card_width + gap)
        y = header + gap + (index // columns) * (card_height + gap)
        cards.append(svg_card(theme, x, y))
    path.write_text(
        f"""<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">
<rect width="100%" height="100%" fill="#888888"/>
<text x="{gap}" y="28" fill="#FFFFFF" font-family="sans-serif" font-size="22">{escape(title)}</text>
{"".join(cards)}
</svg>
""",
        encoding="utf-8",
    )


def write_png_contact_sheet(path: Path, title: str, themes: list[Colors]) -> None:
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError as exc:
        raise RuntimeError("PNG output requires Pillow: python -m pip install Pillow") from exc

    columns, card_width, card_height, gap, header, width, height = contact_sheet_geometry(
        len(themes)
    )
    image = Image.new("RGB", (width, height), "#888888")
    draw = ImageDraw.Draw(image)

    def font(size: int):
        try:
            return ImageFont.truetype("DejaVuSansMono.ttf", size)
        except OSError:
            return ImageFont.load_default(size=size)

    title_font = font(20)
    small_font = font(11)
    name_font = font(13)
    primary_font = font(16)
    secondary_font = font(13)
    selected_font = font(14)
    draw.text((gap, 7), title, fill="#FFFFFF", font=title_font)

    for index, theme in enumerate(themes):
        x = gap + (index % columns) * (card_width + gap)
        y = header + gap + (index // columns) * (card_height + gap)
        background = rgb565(theme.background)
        primary = rgb565(theme.primary)
        secondary = rgb565(theme.secondary)

        draw.rounded_rectangle(
            (x, y, x + card_width, y + card_height),
            radius=8,
            fill=background,
            outline=primary,
            width=3,
        )
        draw.text((x + 12, y + 5), theme.name, fill=primary, font=name_font)
        draw.text((x + 12, y + 27), "Primary menu text", fill=primary, font=primary_font)
        draw.text((x + 12, y + 51), "Secondary detail text", fill=secondary, font=secondary_font)
        draw.rounded_rectangle(
            (x + 12, y + 80, x + 190, y + 108),
            radius=4,
            fill=primary,
        )
        draw.text((x + 20, y + 84), "Selected option", fill=background, font=selected_font)
        draw.line((x + 215, y + 129, x + 254, y + 90), fill=primary, width=3)
        draw.polygon(
            ((x + 254, y + 90), (x + 239, y + 92), (x + 252, y + 105)),
            fill=primary,
        )
        draw.text((x + 12, y + 116), "OK", fill="#009900", font=small_font)
        draw.text((x + 45, y + 116), "ERROR", fill="#CC2222", font=small_font)

    image.save(path, format="PNG")


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate UI theme contrast and render contact sheets.")
    parser.add_argument(
        "--output",
        type=Path,
        default=ROOT / "build/theme-previews",
        help="Directory for generated SVG and PNG contact sheets.",
    )
    parser.add_argument("--check-only", action="store_true", help="Check contrast without writing SVG files.")
    args = parser.parse_args()

    dark, light = composed_themes()
    check_contrast(dark + light)
    if args.check_only:
        print(f"Validated {len(dark) + len(light)} composed themes.")
        return 0

    args.output.mkdir(parents=True, exist_ok=True)
    write_svg_contact_sheet(args.output / "dark-themes.svg", "Dark themes", dark)
    write_svg_contact_sheet(args.output / "light-themes.svg", "Light themes", light)
    write_png_contact_sheet(args.output / "dark-themes.png", "Dark themes", dark)
    write_png_contact_sheet(args.output / "light-themes.png", "Light themes", light)
    legacy = parse_legacy_themes()
    write_svg_contact_sheet(args.output / "legacy-themes.svg", "Legacy presets", legacy)
    write_png_contact_sheet(args.output / "legacy-themes.png", "Legacy presets", legacy)
    print(
        f"Validated {len(dark) + len(light)} composed themes and wrote "
        f"{len(dark) + len(light) + len(legacy)} theme previews to {args.output}."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
