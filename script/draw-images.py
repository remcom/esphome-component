#!/usr/bin/env python3
"""Draw the illustrations in docs/images/ from the component sources.

shelly_ht_gen3.svg uses the segment codes in seg7_font.h, aqara_fp2_zones.svg the grid in the
example config. Run it again after changing one of them.
"""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"
FONT = "font-family='Helvetica, Arial, sans-serif'"
INK = "#1d1d1b"
PAPER = "#e9e8e2"


def load_font() -> dict[str, int]:
    """Return the seg7alpha codes from the header (bit 6..0 = segment A..G)."""
    text = (ROOT / "components/shelly_ht_gen3/seg7_font.h").read_text()

    def table(name: str) -> list[int]:
        body = re.search(rf"{name}\[\d+\] = \{{(.*?)\}};", text, re.DOTALL).group(1)
        return [int(code, 16) for code in re.findall(r"0x[0-9A-F]{2}", body)]

    font = {str(i): code for i, code in enumerate(table("SEG7_DIGITS"))}
    font |= {
        chr(ord("A") + i): code for i, code in enumerate(table("SEG7ALPHA_LETTERS"))
    }
    for name, char in (("MINUS", "-"), ("DOT", "."), ("BLANK", " ")):
        font[char] = int(re.search(rf"SEG7_{name} = (0x[0-9A-F]+)", text).group(1), 16)
    return font


def digit(code: int, x: float, y: float, w: float, h: float) -> str:
    """Draw the lit segments of one digit."""
    t = w * 0.17  # segment thickness
    gap = t * 0.12
    mid = y + h / 2

    def horizontal(cy: float) -> str:
        a, b = x + t / 2 + gap, x + w - t / 2 - gap
        k = t / 2
        return f"{a},{cy} {a + k},{cy - k} {b - k},{cy - k} {b},{cy} {b - k},{cy + k} {a + k},{cy + k}"

    def vertical(cx: float, top: float, bottom: float) -> str:
        a, b = top + gap, bottom - gap
        k = t / 2
        return f"{cx},{a} {cx + k},{a + k} {cx + k},{b - k} {cx},{b} {cx - k},{b - k} {cx - k},{a + k}"

    left, right, top, bottom = x + t / 2, x + w - t / 2, y + t / 2, y + h - t / 2
    segments = [
        horizontal(top),
        vertical(right, top, mid),
        vertical(right, mid, bottom),
        horizontal(bottom),
        vertical(left, mid, bottom),
        vertical(left, top, mid),
        horizontal(mid),
    ]
    return "".join(
        f"<polygon points='{p}'/>"
        for i, p in enumerate(segments)
        if code >> (6 - i) & 1
    )


def text_digits(
    font: dict[str, int],
    text: str,
    position: tuple[float, float],
    size: tuple[float, float],
) -> str:
    """Draw a row of digits; position is the top left corner, size that of one digit."""
    x, y = position
    w, h = size
    return "".join(
        digit(font[c.upper()], x + i * w * 1.25, y, w, h) for i, c in enumerate(text)
    )


def panel(
    font: dict[str, int], x: float, y: float, title: str, screen: dict[str, object]
) -> str:
    """Draw one display: clock and icons on top, temperature in the middle, humidity below."""
    out = [f"<g transform='translate({x} {y})'>"]
    out.append(
        f"<rect width='300' height='300' rx='18' fill='{PAPER}' stroke='#b9b7ad' stroke-width='2'/>"
    )
    out.append(f"<g fill='{INK}'>")
    out.append(text_digits(font, screen["clock"][:2], (82, 24), (26, 46)))
    out.append(text_digits(font, screen["clock"][2:], (158, 24), (26, 46)))
    if screen.get("colon"):
        out.append(
            "<circle cx='149' cy='38' r='3.5'/><circle cx='149' cy='56' r='3.5'/>"
        )
    if (bars := screen.get("signal")) is not None:
        out += [
            f"<rect x='{22 + i * 8}' y='{52 - i * 6}' width='5' height='{8 + i * 6}'/>"
            for i in range(bars)
        ]
    if (bars := screen.get("battery")) is not None:
        out.append(
            f"<rect x='238' y='36' width='38' height='20' rx='3' fill='none' stroke='{INK}' stroke-width='2.5'/>"
        )
        out.append("<rect x='277' y='42' width='4' height='8'/>")
        out += [
            f"<rect x='{242 + i * 8}' y='40' width='6' height='12'/>"
            for i in range(bars)
        ]
    out.append(text_digits(font, screen["big"], (28, 96), (56, 104)))
    if screen.get("point"):
        out.append("<circle cx='161' cy='199' r='5'/>")
    if unit := screen.get("unit"):
        out.append(
            f"<circle cx='240' cy='104' r='6' fill='none' stroke='{INK}' stroke-width='3.5'/>"
        )
        out.append(digit(font[unit], 252, 98, 26, 46))
    out.append(text_digits(font, screen["humidity"], (168, 226), (30, 52)))
    if screen.get("percent"):
        out.append(
            f"<text x='246' y='277' font-size='34' font-weight='bold' {FONT}>%</text>"
        )
    out.append("</g>")
    out.append(
        f"<text x='150' y='328' font-size='17' text-anchor='middle' fill='#808080' {FONT}>{title}</text></g>"
    )
    return "".join(out)


def draw_shelly() -> str:
    font = load_font()
    reading = {"signal": 4, "unit": "C", "percent": True}
    screens = [
        (
            "Normal",
            reading
            | {
                "clock": "1234",
                "colon": True,
                "battery": 3,
                "big": "214",
                "point": True,
                "humidity": "47",
            },
        ),
        (
            "Low battery",
            reading
            | {
                "clock": " Lo ",
                "battery": 0,
                "big": "214",
                "point": True,
                "humidity": "47",
            },
        ),
        (
            "No reading from the sensor",
            reading
            | {
                "clock": "1234",
                "colon": True,
                "battery": 3,
                "big": "-- ",
                "humidity": "--",
            },
        ),
        ("Update started", {"clock": " ESP", "big": "otA", "humidity": " ."}),
    ]
    body = "".join(
        panel(font, 10 + 330 * (i % 2), 10 + 350 * (i // 2), *s)
        for i, s in enumerate(screens)
    )
    return svg(
        650, 700, "Drawing of the Shelly H&amp;T Gen3 display in four states", body
    )


def draw_zones() -> str:
    example = (ROOT / "examples/aqara_fp2/aqara-fp2.yaml").read_text()
    block = re.search(r"grid: \|-\n((?: +[X.\- ]+\n){14})", example).group(1)
    rows = [line.split() for line in block.splitlines()]
    if any(len(row) != 14 for row in rows):
        raise ValueError("Expected a grid of 14 x 14 cells")
    drawn = (8, 9, 12, 12)  # x1, y1, x2, y2 of the zone drawn with numbers
    size, left, top = 32, 50, 50
    grey = f"fill='#808080' font-size='14' {FONT}"
    out = []
    for n in range(14):
        centre = n * size + size / 2
        out.append(
            f"<text x='{left + centre}' y='{top - 10}' text-anchor='middle' {grey}>{n + 1}</text>"
        )
        out.append(
            f"<text x='{left - 10}' y='{top + centre + 5}' text-anchor='end' {grey}>{n + 1}</text>"
        )
        for col in range(14):
            fill = "none"
            if rows[n][col] == "X":
                fill = "#2f7ed8"
            elif drawn[0] <= col + 1 <= drawn[2] and drawn[1] <= n + 1 <= drawn[3]:
                fill = "#e08a1e"
            out.append(
                f"<rect x='{left + col * size}' y='{top + n * size}' width='{size}' height='{size}' "
                f"fill='{fill}' stroke='#9a9a9a' stroke-width='1'/>"
            )
    x = left + 14 * size + 24
    x1, y1, x2, y2 = drawn
    legend = [
        ("#2f7ed8", "zone_1", "from the grid in YAML"),
        ("#e08a1e", "zone_2", f"x1 {x1}, y1 {y1}, x2 {x2}, y2 {y2}"),
    ]
    for i, (colour, name, detail) in enumerate(legend):
        y = top + 10 + i * 60
        out.append(f"<rect x='{x}' y='{y}' width='18' height='18' fill='{colour}'/>")
        out.append(
            f"<text x='{x + 28}' y='{y + 14}' fill='#808080' font-size='16' font-weight='bold' {FONT}>{name}</text>"
        )
        out.append(f"<text x='{x + 28}' y='{y + 34}' {grey}>{detail}</text>")
    return svg(730, 510, "Grid of 14 by 14 cells with two zones", "".join(out))


def svg(width: int, height: int, label: str, body: str) -> str:
    return (
        f"<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 {width} {height}' width='{width}' height='{height}' "
        f"role='img' aria-label='{label}'>{body}</svg>\n"
    )


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "shelly_ht_gen3.svg").write_text(draw_shelly())
    (OUT / "aqara_fp2_zones.svg").write_text(draw_zones())
