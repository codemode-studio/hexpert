import json
import signal
import struct
import sys
import wave


if sys.argv[1] == "listen":
    for level in (4000, 4100, 4200, 4300):
        sys.stdout.buffer.write(struct.pack("<h", level) * 3200)
        sys.stdout.buffer.write(bytes(32000))
    sys.stdout.buffer.flush()
    signal.pause()
elif sys.argv[1] == "record":
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
    system = "stream.capture.sink = true" in " ".join(sys.argv)
    level = 2500 if system else 3500
    stream = sys.stdout.buffer
    if not system:
        stream.write(bytes(6400))
    stream.write(struct.pack("<h", level) * 3200)
    stream.write(bytes(12800))
    stream.write(struct.pack("<h", level + 100) * (6400 if system else 3200))
    stream.flush()
    signal.pause()
elif sys.argv[1] == "transcribe":
    with wave.open(sys.stdin.buffer, "rb") as audio:
        assert audio.getframerate() == 16000
        samples = audio.readframes(audio.getnframes())
    speech = {
        3500: "I can finish it.",
        3600: "I will send the update.",
        2500: "When can we launch?",
        2600: "Friday works for me.",
        4000: "Type this, let us begin.",
        4100: "Open Chromium",
        4200: "Scratch that, write the report.",
        4300: "Finish dictation",
    }
    value = max(v[0] for v in struct.iter_unpack("<h", samples))
    print(json.dumps({"text": speech[value], "status": "transcript"}))
else:
    sys.exit(2)
