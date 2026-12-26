#!/usr/bin/env python3
"""Write the relay's settings (Wi-Fi, wattwatch's address and token) into the board's NVS over USB.

The settings come from the environment or from config.env, never from the command line, and are not part of the
firmware image. Run it once per board, after flashing; run it again to change something (readings still waiting in
the board's queue stay). Needs ESP-IDF's environment (. export.sh).

    scripts/provision.py [--port /dev/cu.usbserial-0001] [--env config.env]
"""

from __future__ import annotations

import argparse
import csv
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVS_OFFSET, NVS_SIZE = "0x9000", "0x6000"  # partitions.csv
# setting -> (NVS key, longest value, required)
SETTINGS = {
    "WIFI_SSID": ("ssid", 32, True), "WIFI_PASSWORD": ("password", 64, False),
    "WATTWATCH_RELAY_URL": ("url", 127, True), "WATTWATCH_RELAY_TOKEN": ("token", 95, True),
    "INVERTER_NAME": ("inverter", 23, False),
}


def read_env(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    if path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            key, sep, value = line.partition("=")
            if sep and not key.lstrip().startswith("#"):
                value = value.strip()
                out[key.strip()] = value[1:-1] if len(value) > 1 and value[0] == value[-1] and value[0] in "\"'" else value
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", default=os.environ.get("ESPPORT"))
    ap.add_argument("--env", type=Path, default=ROOT / "config.env")
    args = ap.parse_args()
    if "IDF_PATH" not in os.environ:
        sys.exit("ESP-IDF's environment is missing: . ~/esp/esp-idf-v5.5.7/export.sh")
    values = read_env(args.env) | {k: v for k in SETTINGS if (v := os.environ.get(k))}
    rows = [["key", "type", "encoding", "value"], ["relay", "namespace", "", ""]]
    for name, (key, longest, required) in SETTINGS.items():
        value = values.get(name, "")
        if required and not value:
            sys.exit(f"{name} is not set (environment or {args.env})")
        if len(value.encode()) > longest:
            sys.exit(f"{name} is longer than {longest} bytes")
        if value:
            rows.append([key, "data", "string", value])
    generator = Path(os.environ["IDF_PATH"], "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py")
    with tempfile.TemporaryDirectory() as tmp:  # mode 700; the files hold the Wi-Fi password
        table, image = Path(tmp, "nvs.csv"), Path(tmp, "nvs.bin")
        with table.open("w", newline="", encoding="utf-8") as f:
            csv.writer(f).writerows(rows)
        subprocess.run([sys.executable, str(generator), "generate", str(table), str(image), NVS_SIZE],
                       check=True, stdout=subprocess.DEVNULL)
        port = ["--port", args.port] if args.port else []
        subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", *port, "--baud", "460800",
                        "write_flash", NVS_OFFSET, str(image)], check=True)
    print("settings written:", ", ".join(k for k, (key, *_) in SETTINGS.items() if values.get(k)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
