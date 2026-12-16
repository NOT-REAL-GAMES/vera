"""Exercise authored-camera benchmarking without USD, Python packages or external assets."""
import csv
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def fixture(path):
    # Deliberately shuffled declaration order. A route must resolve by name.
    cameras = ["grassCam", "shotCam", "rootsCam", "palmsCam", "dunesACam", "birdseyeCam", "beachCam"]
    records = ["VERAAS03 1 1", "groups 1 1"]
    for i, camera in enumerate(cameras):
        x = (i - 3) * .15
        records.append(f"camera {camera} {x} 0 2 {x} 0 1 0 1 0 58 0.01 100")
    records += ["mesh 1 0 3 3", "cell 0 0 0 1 0 1 0 0"]
    path.write_text("\n".join(records) + "\n")
    with path.with_suffix(".vera.geo").open("wb") as geo:
        for x, y in [(-.65, -.6), (.65, -.6), (0, .6)]:
            geo.write(struct.pack("<6f2I", x, y, 0, 0, 0, 1, 0xff3020fa, 0))
        geo.write(struct.pack("<3I", 0, 1, 2))
    for suffix in (".vera.tex", ".vera.inst"):
        path.with_suffix(suffix).touch()


def test(bench, directory):
    scene = directory / "camera test.vera"
    fixture(scene)
    cmd = [bench, "--scene", str(scene), "--width", "192", "--height", "108", "--warmup", "3",
           "--fixed", "--frames", "14", "--ram-mib", "2048", "--vram-mib", "1024"]
    trace = directory / "timings.csv"
    for route in ("flight", "cuts"):
        output = subprocess.check_output(cmd + ["--island-route", route, "--csv", str(trace)], text=True)
        assert "first_frame_ms=" in output and "pipeline=streamed" in output
        with trace.open(newline="") as file:
            rows = list(csv.DictReader(file))
        assert len(rows) == 14
        for index, row in enumerate(rows):
            assert int(row["camera_cut"]) == int(route == "cuts" and index % 2 == 0)
            assert row["complete"] == row["total_groups"] == row["completed_groups"] == "1"
            assert int(row["active_instances"]) and float(row["gpu_ms"]) > 0
            assert int(row["upload_failures"]) == 0
    video = subprocess.check_output(cmd + ["--island-route", "cuts", "--video-raw", "-", "--video-stride", "2"])
    size = 192 * 108 * 4
    assert len(video) == 7 * size
    assert len({video[i:i + size] for i in range(0, len(video), size)}) == 7
    image = directory / "pose.ppm"
    subprocess.run(cmd + ["--camera", "rootsCam", "--image", str(image)], check=True)
    assert image.read_bytes().startswith(b"P6\n192 108\n255\n")
    for invalid in (["--camera", "unavailable"], ["--camera", "shotCam", "--island-route", "cuts"],
                    ["--island-route", "flight", "--step", "1"], ["--island-route", "cuts", "--frames", "6"]):
        assert subprocess.run(cmd + invalid).returncode == 1


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test(sys.argv[1], Path(tmp))
