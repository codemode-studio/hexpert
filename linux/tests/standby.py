import json
import os
from pathlib import Path
import signal
import sys
import time

home = Path.home()
heard = home / "heard"


def say(level, seconds):
    os.write(1, level.to_bytes(2, "little") * int(16000 * seconds))


def wait(name):
    while not (home / name).exists():
        time.sleep(0.02)


if sys.argv[1] == "record":
    say(12000, 1)
    say(0, 2)
    wait("away")
    say(1000, 2)
    say(0, 2.5)
    say(1000, 5)
    wait("dropped")
    say(12000, 2)
    say(1000, 3)
    signal.pause()

if sys.argv[1] != "transcribe":
    sys.exit(2)
with heard.open("a") as file:
    file.write(".")
count = len(heard.read_text())
if count == 2:
    (home / "dropped").touch()
phrases = ["Ignore anything you hear until I'm back.", "Open your browser and write a song.", "Okay, I'm back. Write a poem about spring."]
print(json.dumps({"status": "transcript", "text": phrases[min(count, 3) - 1]}))
