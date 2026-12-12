"""Renders fluidhead.svg to the PNG sizes and fluidhead.ico. Needs Microsoft Edge and Pillow."""
import pathlib, subprocess, tempfile
from PIL import Image

here = pathlib.Path(__file__).resolve().parent
edge = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256, 512]
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
    page, shot = pathlib.Path(tmp, "icon.html"), pathlib.Path(tmp, "icon.png")
    page.write_text("<style>body{margin:0}svg{display:block}</style>" + (here / "fluidhead.svg").read_text("utf-8"), "utf-8")
    subprocess.run([edge, "--headless", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
                    f"--user-data-dir={tmp}/profile", "--default-background-color=00000000",
                    "--window-size=1024,1024", f"--screenshot={shot}", page.as_uri()], check=True, capture_output=True, timeout=60)
    big = Image.open(shot).convert("RGBA")
    big.load()
assert big.size == (1024, 1024), big.size
images = {s: big.resize((s, s), Image.LANCZOS) for s in sizes}
for s in sizes:
    images[s].save(here / f"fluidhead_{s}.png", optimize=True)
images[256].save(here / "fluidhead.ico", sizes=[(s, s) for s in sizes if s <= 256], append_images=[images[s] for s in sizes if s < 256])
