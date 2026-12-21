# SPDX-License-Identifier: Apache-2.0
"""Bundle the local interview guide into one offline HTML file. No external tools."""
import argparse
import base64
from pathlib import Path
import re

GUIDE = Path(__file__).resolve().parents[1] / "docs" / "interview"
TYPES = {".png": "image/png", ".jpg": "image/jpeg", ".svg": "image/svg+xml",
         ".mp4": "video/mp4", ".wav": "audio/wav"}


def bundle():
    def media(match):
        path = (GUIDE / match[1]).resolve()
        if not path.is_relative_to(GUIDE.parent):
            raise ValueError(f"Unexpected media outside docs: {path}")
        data = base64.b64encode(path.read_bytes()).decode("ascii")
        return f'src="data:{TYPES[path.suffix]};base64,{data}"'

    page = (GUIDE / "index.html").read_text(encoding="utf-8")
    page = page.replace('<script defer src="guide.js"></script>', '')
    page = re.sub(r'src="([^"]+)"', media, page)
    style = (GUIDE / "guide.css").read_text(encoding="utf-8")
    script = (GUIDE / "guide.js").read_text(encoding="utf-8")
    page = page.replace('<link rel="stylesheet" href="guide.css">', f'<style>\n{style}\n</style>')
    return page.replace("</body>", f"<script>\n{script}\n</script>\n</body>")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("destination", type=Path, nargs="?",
                     default=GUIDE.parents[1] / "build" / "interview" / "Choralim.html")
    output = cli.parse_args().destination.resolve()
    if output == GUIDE / "index.html" or output.suffix != ".html":
        cli.error("Choose a separate .html file for the portable guide.")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(bundle(), encoding="utf-8")
    print(output)
