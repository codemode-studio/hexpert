#include "listener.h"
#include "microphone.h"
#include "othersound.h"
#include "ownvoice.h"
#include "speech.h"
#include "voicesegmenter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <sys/stat.h>

namespace {
bool writeFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool installTool(const QString &name, const QByteArray &script) {
    const auto path = QDir::home().filePath("bin/" + name);
    return writeFile(path, "#!/bin/sh\n" + script + "\n")
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool installPythonTool(const QString &name, const QByteArray &script) {
    const auto path = QDir::home().filePath("bin/" + name);
    return writeFile(path, "#!/usr/bin/python3\n" + script + "\n")
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool waitForFile(const QString &path) {
    if (QFileInfo::exists(path))
        return true;
    const QString dir = QFileInfo(path).absolutePath();
    QFileSystemWatcher watcher({dir});
    QSignalSpy changed(&watcher, &QFileSystemWatcher::directoryChanged);
    while (!QFileInfo::exists(path)) {
        if (!changed.wait(5000))
            return false;
    }
    return true;
}

QByteArray samplePattern(int startSample, int count) {
    QByteArray out(count * 2, Qt::Uninitialized);
    for (int i = 0; i < count; ++i) {
        const auto value = static_cast<qint16>((startSample + i) & 0x7fff);
        qToLittleEndian(value, reinterpret_cast<uchar *>(out.data() + i * 2));
    }
    return out;
}

QByteArray loudAudio(int bytes) {
    QByteArray out(bytes, Qt::Uninitialized);
    for (int i = 0; i + 1 < bytes; i += 2) {
        const qint16 value = (i / 2) % 2 == 0 ? 12000 : -12000;
        qToLittleEndian(value, reinterpret_cast<uchar *>(out.data() + i));
    }
    return out;
}

void cleanScratch() {
    QDir home = QDir::home();
    for (const auto &entry : home.entryList(QDir::Files))
        home.remove(entry);
    QDir bin(home.filePath("bin"));
    for (const auto &entry : bin.entryList(QDir::Files))
        bin.remove(entry);
}
}

class MicrophoneTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(QDir::home().mkpath("bin"));
    }

    void init() {
        cleanScratch();
    }

    void idleByDefaultDoesNotSpawnRecorder() {
        const auto log = QDir::home().filePath("invocations.log");
        QVERIFY(installTool("pw-record", "echo \"$*\" >> \"" + log.toUtf8() + "\"\nexit 0"));

        Microphone mic;
        QVERIFY(!mic.active());
        const auto warm = mic.takeStandby({});
        QCOMPARE(warm.process, nullptr);
        QVERIFY(warm.audio.isEmpty());
        mic.finish();
        mic.standby("mic.a", false);
        mic.cancel();
        QCoreApplication::processEvents();

        QVERIFY(!QFileInfo::exists(log));
        QVERIFY(!mic.active());
    }

    void coldOneShotMatchesExistingPwRecordBehavior() {
        Microphone mic;
        QSignalSpy captured(&mic, &Microphone::captured);
        QSignalSpy failed(&mic, &Microphone::failed);

        // Missing pw-record fails cleanly without leaving active() stuck true.
        mic.start("mic.a", 15);
        if (failed.isEmpty())
            QVERIFY(failed.wait(5000));
        QCOMPARE(failed.size(), 1);
        QVERIFY(failed.takeFirst().first().toString().contains("pw-record"));
        QVERIFY(!mic.active());
        QVERIFY(captured.isEmpty());

        // Normal exit 0 passes --sample-count and --target.
        const auto argsFile = QDir::home().filePath("args.txt");
        QVERIFY(installTool("pw-record",
            "printf '%s\\n' \"$*\" > \"" + argsFile.toUtf8() + "\"\nprintf '1234'"));
        mic.start("studio.input", 15);
        QVERIFY(mic.active());
        QVERIFY(captured.wait(5000));
        QVERIFY(!mic.active());
        QCOMPARE(captured.takeFirst().first().toByteArray(), QByteArray("1234"));
        const auto args = QString::fromUtf8(readFile(argsFile));
        QVERIFY(args.contains("--sample-count 240000"));
        QVERIFY(args.contains("--target studio.input"));
        QVERIFY(failed.isEmpty());

        // PipeWire sample-count limit exits 1 with exact byte count.
        QVERIFY(installTool("pw-record", "/usr/bin/head -c 480000 /dev/zero\nexit 1"));
        mic.start({}, 15);
        QVERIFY(captured.wait(5000));
        QVERIFY(!mic.active());
        QCOMPARE(captured.takeFirst().first().toByteArray().size(), 480000);
        QVERIFY(failed.isEmpty());

        // Unexpected exit 1 with partial audio fails.
        QVERIFY(installTool("pw-record", "printf '1234'\nexit 1"));
        mic.start({}, 15);
        QVERIFY(failed.wait(5000));
        QVERIFY(!mic.active());
        QCOMPARE(failed.size(), 1);
        failed.clear();
        QVERIFY(captured.isEmpty());

        // Exit 0 with empty audio fails.
        QVERIFY(installTool("pw-record", "exit 0"));
        mic.start({}, 15);
        QVERIFY(failed.wait(5000));
        QVERIFY(!mic.active());
        QCOMPARE(failed.size(), 1);
        failed.clear();

        // Held/toggle finish() with SIGTERM trapped -> exit 1 succeeds with captured audio.
        const auto ready = QDir::home().filePath("cold.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys
def on_term(signum, frame):
    sys.stdout.buffer.write(b'TAIL')
    sys.stdout.buffer.flush()
    os._exit(1)
signal.signal(signal.SIGTERM, on_term)
sys.stdout.buffer.write(b'HEAD')
sys.stdout.buffer.flush()
open(os.path.join(os.environ['HOME'], 'cold.ready'), 'wb').close()
signal.pause()
)"));
        mic.start({}, 15);
        QVERIFY(waitForFile(ready));
        QCoreApplication::processEvents();
        mic.finish();
        QVERIFY(captured.wait(5000));
        QVERIFY(!mic.active());
        QCOMPARE(captured.takeFirst().first().toByteArray(), QByteArray("HEADTAIL"));
        QVERIFY(failed.isEmpty());

        // Held/toggle finish() on a recorder without a SIGTERM handler (CrashExit) still delivers audio.
        QVERIFY(QFile::remove(ready));
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys
sys.stdout.buffer.write(b'LIVE')
sys.stdout.buffer.flush()
open(os.path.join(os.environ['HOME'], 'cold.ready'), 'wb').close()
signal.pause()
)"));
        mic.start({}, 15);
        QVERIFY(waitForFile(ready));
        QCoreApplication::processEvents();
        mic.finish();
        QVERIFY(captured.wait(5000));
        QCOMPARE(captured.takeFirst().first().toByteArray(), QByteArray("LIVE"));
        QVERIFY(failed.isEmpty());

        // Unexpected crash before finish() fails even if audio was already written.
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys
sys.stdout.buffer.write(b'PART')
sys.stdout.buffer.flush()
os.kill(os.getpid(), signal.SIGKILL)
)"));
        mic.start({}, 15);
        QVERIFY(failed.wait(5000));
        QCOMPARE(failed.size(), 1);
        failed.clear();
        QVERIFY(captured.isEmpty());
    }

    void warmStandbyPrependsBoundedAlignedPreRollWithoutSecondRecorder() {
        const auto log = QDir::home().filePath("invocations.log");
        const auto warmReady = QDir::home().filePath("warm.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, struct, sys

home = os.environ['HOME']
with open(os.path.join(home, 'invocations.log'), 'a') as f:
    f.write(' '.join(sys.argv[1:]) + '\n')

def samples(start, count):
    return b''.join(struct.pack('<h', (start + i) & 0x7fff) for i in range(count))

# 10000 full samples + 1 stray low byte (20001 bytes total, > 8000-byte preRollBytes)
stream = samples(0, 10001)
warm_bytes = stream[:20001]
post_bytes = stream[20001:] + samples(10001, 500)

os.write(1, warm_bytes)
tmp = os.path.join(home, '.warm.tmp')
open(tmp, 'wb').close()
os.replace(tmp, os.path.join(home, 'warm.ready'))

def on_term(signum, frame):
    os.write(1, post_bytes)
    os._exit(1)

signal.signal(signal.SIGTERM, on_term)
signal.pause()
)"));

        Microphone mic;
        QSignalSpy captured(&mic, &Microphone::captured);
        QSignalSpy failed(&mic, &Microphone::failed);

        mic.standby("mic.a", true);
        QVERIFY(!mic.active());
        QVERIFY(waitForFile(warmReady));
        QCoreApplication::processEvents();

        // Repeated standby on same device is a no-op (no second process).
        mic.standby("mic.a", true);
        QVERIFY(!mic.active());

        // Promote warmed standby into active one-shot capture.
        mic.start("mic.a", 15);
        QVERIFY(mic.active());
        mic.finish();

        QVERIFY(captured.wait(5000));
        QVERIFY(!mic.active());
        QVERIFY(failed.isEmpty());

        const auto pcm = captured.takeFirst().first().toByteArray();
        // 20001 bytes trimmed to preserve 2-byte sample alignment drops 12002 bytes -> 7999 bytes of preRoll
        // (starting at sample 6001, low byte), then post_bytes completes sample 10000 + 500 more samples.
        const auto expected = samplePattern(6001, 4500);
        QCOMPARE(pcm.size(), expected.size());
        QCOMPARE(pcm, expected);

        const auto invocations = QString::fromUtf8(readFile(log)).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(invocations.size(), 1);
        QVERIFY(!invocations.first().contains("--sample-count"));
        QVERIFY(invocations.first().contains("--target mic.a"));

        // After finish, standby is NOT auto-restarted; parent decides when to re-enable it.
        const auto leftover = mic.takeStandby("mic.a");
        QCOMPARE(leftover.process, nullptr);
        QVERIFY(leftover.audio.isEmpty());
    }

    void standbyFalseCancelsOnlyIdleAndCancelClearsAll() {
        const auto log = QDir::home().filePath("invocations.log");
        const auto ready1 = QDir::home().filePath("run1.ready");
        const auto ready2 = QDir::home().filePath("run2.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys

home = os.environ['HOME']
log = os.path.join(home, 'invocations.log')
n = 1
if os.path.exists(log):
    with open(log) as f:
        n = len(f.read().splitlines()) + 1
with open(log, 'a') as f:
    f.write(f'{n}: ' + ' '.join(sys.argv[1:]) + '\n')

def on_term(signum, frame):
    os._exit(1)

signal.signal(signal.SIGTERM, on_term)
if n == 1:
    os.write(1, b'OLD!' * 100)
    open(os.path.join(home, 'run1.ready'), 'wb').close()
    signal.pause()
elif n == 2:
    os.write(1, b'NEW!')
    open(os.path.join(home, 'run2.ready'), 'wb').close()
    signal.pause()
else:
    os.write(1, b'RUN3')
    os._exit(0)
)"));

        Microphone mic;
        QSignalSpy paused(&mic, &Microphone::paused);
        QSignalSpy captured(&mic, &Microphone::captured);
        QSignalSpy failed(&mic, &Microphone::failed);

        // standby(false) clears idle standby and prevents old pre-roll from leaking.
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(ready1));
        QCoreApplication::processEvents();
        mic.standby("mic.a", false);

        // Next start() cold-starts run 2; standby(false) during active capture must NOT stop it.
        mic.start("mic.a", 15);
        QVERIFY(mic.active());
        QVERIFY(waitForFile(ready2));
        QCoreApplication::processEvents();
        mic.standby("mic.a", false);
        QVERIFY(mic.active());
        mic.finish();
        QVERIFY(captured.wait(5000));
        QCOMPARE(captured.takeFirst().first().toByteArray(), QByteArray("NEW!"));
        QVERIFY(failed.isEmpty());

        // cancel() clears active capture AND standby without emitting signals.
        QVERIFY(QFile::remove(ready1));
        QVERIFY(QFile::remove(log));
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(ready1));
        QCoreApplication::processEvents();
        mic.cancel();
        QVERIFY(!mic.active());
        QCOMPARE(mic.takeStandby("mic.a").process, nullptr);

        // Active capture followed by cancel() emits nothing.
        QVERIFY(QFile::remove(ready2));
        mic.start("mic.a", 15);
        QVERIFY(mic.active());
        QVERIFY(waitForFile(ready2));
        QCoreApplication::processEvents();
        mic.cancel();
        QVERIFY(!mic.active());
        QCoreApplication::processEvents();
        QVERIFY(captured.isEmpty());
        QVERIFY(failed.isEmpty());
        QVERIFY(paused.isEmpty());

        // Subsequent start() gets fresh audio with zero leaked bytes.
        mic.start("mic.a", 15);
        QVERIFY(captured.wait(5000));
        QCOMPARE(captured.takeFirst().first().toByteArray(), QByteArray("RUN3"));
    }

    void deviceChangeNeverLeaksEarlierAudio() {
        const auto readyA = QDir::home().filePath("mic.a.ready");
        const auto readyB = QDir::home().filePath("mic.b.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys

home = os.environ['HOME']
dev = 'default'
if '--target' in sys.argv:
    dev = sys.argv[sys.argv.index('--target') + 1]

def on_term(signum, frame):
    os._exit(1)

signal.signal(signal.SIGTERM, on_term)
if dev == 'mic.a':
    os.write(1, b'AAAA' * 500)
    open(os.path.join(home, 'mic.a.ready'), 'wb').close()
    signal.pause()
elif '--sample-count' in sys.argv:
    os.write(1, b'COLD_B')
    os._exit(0)
else:
    os.write(1, b'BBBB' * 50)
    open(os.path.join(home, 'mic.b.ready'), 'wb').close()
    signal.pause()
)"));

        Microphone mic;
        QSignalSpy captured(&mic, &Microphone::captured);

        // Changing standby device wipes mic.a audio and warms mic.b.
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(readyA));
        QCoreApplication::processEvents();
        mic.standby("mic.b", true);
        QVERIFY(waitForFile(readyB));
        QCoreApplication::processEvents();
        mic.start("mic.b", 15);
        mic.finish();
        QVERIFY(captured.wait(5000));
        const auto pcm1 = captured.takeFirst().first().toByteArray();
        QCOMPARE(pcm1, QByteArray("BBBB").repeated(50));
        QVERIFY(!pcm1.contains('A'));

        // Starting a different device than the warmed standby wipes mic.a and cold-starts mic.b.
        QVERIFY(QFile::remove(readyA));
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(readyA));
        QCoreApplication::processEvents();
        mic.start("mic.b", 15);
        QVERIFY(captured.wait(5000));
        const auto pcm2 = captured.takeFirst().first().toByteArray();
        QCOMPARE(pcm2, QByteArray("COLD_B"));
    }

    void warmFailureFailsSafelyWithoutRetryLoopAndMidCaptureDropFails() {
        const auto log = QDir::home().filePath("invocations.log");
        const auto done = QDir::home().filePath("failed.done");
        QVERIFY(installPythonTool("pw-record", R"(
import os, sys
home = os.environ['HOME']
with open(os.path.join(home, 'invocations.log'), 'a') as f:
    f.write(' '.join(sys.argv[1:]) + '\n')
open(os.path.join(home, 'failed.done'), 'wb').close()
os._exit(1)
)"));

        Microphone mic;
        QSignalSpy captured(&mic, &Microphone::captured);
        QSignalSpy failed(&mic, &Microphone::failed);

        mic.standby("mic.bad", true);
        auto *standbyProc = mic.findChild<QProcess *>();
        QVERIFY(standbyProc != nullptr);
        QSignalSpy destroyed(standbyProc, &QObject::destroyed);
        QVERIFY(waitForFile(done));
        if (destroyed.isEmpty())
            QVERIFY(destroyed.wait(5000));
        QVERIFY(!mic.active());
        QVERIFY(failed.isEmpty());
        QVERIFY(captured.isEmpty());

        // Repeated standby on the same failed device must not spam retries.
        mic.standby("mic.bad", true);
        QCOMPARE(mic.findChild<QProcess *>(), nullptr);
        const auto count = QString::fromUtf8(readFile(log)).split('\n', Qt::SkipEmptyParts).size();
        QCOMPARE(count, 1);

        // Missing pw-record in standby also fails safely without emitting failed().
        QVERIFY(QFile::remove(QDir::home().filePath("bin/pw-record")));
        mic.standby("mic.missing", true);
        QVERIFY(failed.isEmpty());
        QVERIFY(captured.isEmpty());
        QVERIFY(!mic.active());

        // Reinstall failing pw-record; explicit start() still attempts cold capture and reports failure.
        QVERIFY(installTool("pw-record", "exit 1"));
        mic.start("mic.bad", 15);
        QVERIFY(failed.wait(5000));
        QCOMPARE(failed.size(), 1);
        failed.clear();
        QVERIFY(!mic.active());

        // Unexpected exit of an adopted warm recorder before finish() must fail, not emit captured().
        const auto dropReady = QDir::home().filePath("drop.ready");
        const auto dropGo = QDir::home().filePath("drop.go");
        QVERIFY(installPythonTool("pw-record", R"(
import os, select, sys
home = os.environ['HOME']
fifo = os.path.join(home, 'drop.go')
os.write(1, b'WARM' * 20)
open(os.path.join(home, 'drop.ready'), 'wb').close()
with open(fifo, 'rb') as f:
    f.read(1)
os._exit(1)
)"));
        QCOMPARE(::mkfifo(dropGo.toUtf8().constData(), 0600), 0);
        mic.standby("mic.drop", true);
        QVERIFY(waitForFile(dropReady));
        QCoreApplication::processEvents();
        mic.start("mic.drop", 15);
        QVERIFY(mic.active());
        {
            QFile trigger(dropGo);
            QVERIFY(trigger.open(QIODevice::WriteOnly));
            trigger.write("x");
            trigger.flush();
        }
        QVERIFY(failed.wait(5000));
        QVERIFY(!mic.active());
        QVERIFY(captured.isEmpty());
    }

    void warmAdoptedCaptureEnforcesLimitBytes() {
        const auto warmReady = QDir::home().filePath("limit.ready");
        const auto releaseFifo = QDir::home().filePath("limit.go");
        QCOMPARE(::mkfifo(releaseFifo.toUtf8().constData(), 0600), 0);
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, sys

home = os.environ['HOME']
signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))
os.write(1, b'W' * 12000)
open(os.path.join(home, 'limit.ready'), 'wb').close()
with open(os.path.join(home, 'limit.go'), 'rb') as f:
    f.read(1)
# Write 64000 bytes (> 1s = 32000 bytes) in chunks so Microphone caps at 32000 and terminates us.
chunk = b'A' * 8000
for _ in range(8):
    os.write(1, chunk)
signal.pause()
)"));

        Microphone mic;
        QSignalSpy captured(&mic, &Microphone::captured);
        QSignalSpy failed(&mic, &Microphone::failed);

        mic.standby("mic.a", true);
        QVERIFY(waitForFile(warmReady));
        QCoreApplication::processEvents();

        mic.start("mic.a", 1);
        QVERIFY(mic.active());
        {
            QFile trigger(releaseFifo);
            QVERIFY(trigger.open(QIODevice::WriteOnly));
            trigger.write("x");
            trigger.flush();
        }

        QVERIFY(captured.wait(5000));
        QVERIFY(!mic.active());
        QVERIFY(failed.isEmpty());
        const auto pcm = captured.takeFirst().first().toByteArray();
        QCOMPARE(pcm.size(), Microphone::preRollBytes + Speech::rate * 2);
        QCOMPARE(pcm.left(Microphone::preRollBytes), QByteArray(Microphone::preRollBytes, 'W'));
        QCOMPARE(pcm.mid(Microphone::preRollBytes), QByteArray(Speech::rate * 2, 'A'));
    }

    void hearsSoftSpeechButNotTheRoom() {
        auto starts = [](const QList<double> &loudness) {
            VoiceSegmenter voice;
            voice.feed(QByteArray(Speech::rate * 2, '\0'));
            for (const double level : loudness) {
                QByteArray frame;
                for (int i = 0; i < Speech::rate / 20; ++i) {
                    const auto sample = qToLittleEndian(qint16((i % 2 ? -1 : 1) * level * 32768));
                    frame.append(reinterpret_cast<const char *>(&sample), 2);
                }
                voice.feed(frame);
                if (voice.speaking())
                    return true;
            }
            return false;
        };
        QVERIFY2(starts({0.008, 0.009, 0.007, 0.008}), "soft speech");
        QVERIFY2(starts({0.02, 0.014, 0.004, 0.03, 0.02}), "a dip between syllables");
        QVERIFY2(!starts(QList<double>(100, 0.004)), "steady hiss");
        QVERIFY2(!starts({0.03, 0.001, 0.03, 0.001, 0.001, 0.03}), "single clicks");
    }

    void aPauseEndsThePhraseWhenItsWordsSaySo() {
        const auto quiet = [](double seconds) { return QByteArray(qsizetype(Speech::rate * seconds) * 2, '\0'); };
        const auto words = loudAudio(Speech::rate);
        VoiceSegmenter voice;
        voice.feed(quiet(0.5));
        QVERIFY(voice.feed(words + quiet(0.2)).isEmpty());
        QVERIFY(voice.takePause().isEmpty());
        QVERIFY(voice.feed(quiet(0.2)).isEmpty());
        const auto first = voice.takePause();
        QVERIFY(first.contains(words));
        QVERIFY2(voice.takePause().isEmpty(), "one pause is offered twice");

        voice.endAfter(1.6);
        QVERIFY2(voice.feed(quiet(0.8)).isEmpty(), "an unfinished sentence was cut off");
        QVERIFY(voice.feed(words).isEmpty());
        QVERIFY(!voice.pausing());
        voice.endAfter(0.1);
        QVERIFY2(voice.feed(quiet(0.4)).isEmpty(), "an answer about the last pause ended this one");

        const auto whole = voice.takePause();
        QVERIFY(whole.size() > first.size() + words.size());
        voice.endAfter(0.6);
        const auto phrases = voice.feed(quiet(0.25));
        QCOMPARE(phrases.size(), 1);
        QCOMPARE(phrases.first(), whole);

        voice.feed(words);
        QCOMPARE(voice.feed(quiet(0.8)).size(), 1);
    }

    void listenerAdoptsWarmedMicrophoneWithoutSecondRecorder() {
        const auto log = QDir::home().filePath("invocations.log");
        const auto warmReady = QDir::home().filePath("listen.ready");
        const auto releaseFifo = QDir::home().filePath("listen.go");
        QCOMPARE(::mkfifo(releaseFifo.toUtf8().constData(), 0600), 0);
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, struct, sys

home = os.environ['HOME']
with open(os.path.join(home, 'invocations.log'), 'a') as f:
    f.write(' '.join(sys.argv[1:]) + '\n')

signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))

def loud(byte_count, amp):
    n = byte_count // 2
    return b''.join(struct.pack('<h', amp if i % 2 == 0 else -amp) for i in range(n))

# Standby delivers silence followed by 6400 bytes (200 ms) of speech onset at the tail of the 250 ms pre-roll.
os.write(1, b'\x00' * 12000 + loud(6400, 12000))
open(os.path.join(home, 'listen.ready'), 'wb').close()

with open(os.path.join(home, 'listen.go'), 'rb') as f:
    f.read(1)

# Continue streaming speech (2560 bytes) + 1.0s silence (32000 bytes) to flush one utterance.
os.write(1, loud(2560, 14000) + b'\x00' * 32000)
signal.pause()
)"));

        Microphone mic;
        QSignalSpy paused(&mic, &Microphone::paused);
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(warmReady));
        QCoreApplication::processEvents();

        Listener listener;
        QSignalSpy ready(&listener, &Listener::ready);
        QSignalSpy failed(&listener, &Listener::failed);

        listener.start("mic.a", 60, &mic);
        QVERIFY(paused.isEmpty());
        QVERIFY(listener.active());
        // The 200 ms of voice in the pre-roll is enough to start a phrase.
        QVERIFY(listener.speaking());

        {
            QFile trigger(releaseFifo);
            QVERIFY(trigger.open(QIODevice::WriteOnly));
            trigger.write("x");
            trigger.flush();
        }

        QVERIFY(ready.wait(5000));
        QVERIFY(failed.isEmpty());
        const auto utterance = listener.takeAudio();
        QVERIFY(utterance.contains(loudAudio(6400)));
        QVERIFY(utterance.size() >= 6400 + 2560);

        const auto invocations = QString::fromUtf8(readFile(log)).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(invocations.size(), 1);
        listener.finish();
        QVERIFY(ready.wait(5000));
        QVERIFY(listener.drained());
        listener.cancel();
    }

    void listenerTwoArgColdStartRemainsUnchanged() {
        const auto readyFile = QDir::home().filePath("coldlisten.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, struct
home = os.environ['HOME']
signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))
n = 3200
loud = b''.join(struct.pack('<h', 12000 if i % 2 == 0 else -12000) for i in range(n))
os.write(1, loud + b'\x00' * 32000)
open(os.path.join(home, 'coldlisten.ready'), 'wb').close()
signal.pause()
)"));

        Listener listener;
        QSignalSpy ready(&listener, &Listener::ready);
        listener.start("mic.a", 60);
        QVERIFY(waitForFile(readyFile));
        if (ready.isEmpty())
            QVERIFY(ready.wait(5000));
        QVERIFY(!listener.takeAudio().isEmpty());
        listener.cancel();
    }

    void onlyTheUsersVoiceGetsPastTheSpeakers() {
        const auto song = loudAudio(3200), faint = QByteArray(3200, '\0');
        SpeakerGate untouched;
        QVERIFY(untouched.pass(song.repeated(20)).isEmpty());
        auto kept = untouched.pass(song.repeated(20));
        QVERIFY(kept.size() > 3200 * 36);
        kept += untouched.flush();
        QCOMPARE(kept, song.repeated(40));

        SpeakerGate slow;
        QVERIFY(slow.pass(song.repeated(8)).isEmpty());
        slow.hear(song);
        QVERIFY2(slow.pass(song).startsWith(song), "words said while the canceller starts are lost");

        SpeakerGate gate;
        QByteArray heard;
        const auto feed = [&](const QByteArray &cleaned) {
            gate.hear(cleaned);
            heard += gate.pass(song);
        };
        for (int i = 0; i < 10; ++i)
            feed(faint);
        QVERIFY(heard.size() > 3200 * 5);
        QCOMPARE(heard, QByteArray(heard.size(), '\0'));

        heard.clear();
        for (int i = 0; i < 5; ++i)
            feed(song);
        QVERIFY2(heard.count('\0') < 3200 * 2, "the start of what the user says is lost");
        QCOMPARE(heard.last(3200), song);

        heard.clear();
        for (int i = 0; i < 12; ++i)
            feed(faint);
        QCOMPARE(heard.last(3200), faint);
    }

    void otherSoundComesBackAfterTalkingAndAfterACrash() {
        const auto level = QDir::home().filePath("volume");
        const auto change = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert-volume.json";
        QFile::remove(change);
        QVERIFY(writeFile(level, "0.80\n"));
        QVERIFY(installTool("wpctl", R"(case "$1" in
get-volume) read -r v < "$HOME/volume"; echo "Volume: $v" ;;
set-volume) echo "$3" > "$HOME/volume" ;;
esac)"));
        {
            OtherSound sound;
            sound.lower(59);
            QCOMPARE(readFile(level), "0.40\n");
            sound.lower(59);
            QCOMPARE(readFile(level), "0.40\n");
            QVERIFY(sound.raise());
            QCOMPARE(readFile(level), "0.47\n");
            sound.lower(59);
            QCOMPARE(readFile(level), "0.40\n");
            while (sound.raise()) {}
            QCOMPARE(readFile(level), "0.80\n");
            QVERIFY(!sound.lowered());

            sound.lower(59);
            QVERIFY(writeFile(level, "0.65\n"));
            sound.restore();
            QCOMPARE(readFile(level), "0.65\n");
            QVERIFY(!QFile::exists(change));

            sound.lower(59);
            QVERIFY(sound.choose(0.9));
            QCOMPARE(sound.chosen(), 0.9);
            while (sound.raise()) {}
            QCOMPARE(readFile(level), "0.90\n");
            sound.lower(59);
            QVERIFY(sound.choose(0.2));
            sound.restore();
            QCOMPARE(readFile(level), "0.20\n");
        }
        QVERIFY(writeFile(level, "0.30\n"));
        QVERIFY(writeFile(change, R"({"speakers":59,"before":0.6,"now":0.3})"));
        OtherSound restarted;
        QCOMPARE(readFile(level), "0.60\n");
        QVERIFY(!QFile::exists(change));
    }

    void listenerEndsAPhraseOnAHissyMicrophone() {
        QVERIFY(installPythonTool("pw-record", R"(
import os, random, signal, struct
signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))
rng = random.Random(1)
hiss = lambda seconds: b''.join(struct.pack('<h', int(rng.gauss(0, 280))) for _ in range(int(16000 * seconds)))
voice = b''.join(struct.pack('<h', 12000 if i % 2 == 0 else -12000) for i in range(16000))
os.write(1, hiss(1.5) + voice)
os.write(1, hiss(2))
signal.pause()
)"));

        Listener listener;
        QSignalSpy ready(&listener, &Listener::ready);
        listener.start("mic.a", 60);
        QVERIFY(ready.wait(5000));
        const auto phrase = listener.takeAudio();
        QVERIFY(phrase.contains(loudAudio(32000)));
        QVERIFY(phrase.size() < 32000 * 2.5);
        QTRY_VERIFY(!listener.speaking());
        listener.cancel();
    }

    void listenerDoesNotFallAsleepWhileARequestIsRunning() {
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, time
signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))
while True:
    os.write(1, bytes(3200))
    time.sleep(0.05)
)"));
        Listener listener;
        QSignalSpy ready(&listener, &Listener::ready);
        listener.stayAwake(true);
        listener.start("mic.a", 1);
        QVERIFY(!ready.wait(1400));
        listener.stayAwake(false);
        QVERIFY(ready.wait(3000));
        QVERIFY(listener.drained());
        listener.cancel();
    }

    void listenerMismatchedStandbyTearsDownOldDeviceAndStartsClean() {
        const auto log = QDir::home().filePath("invocations.log");
        const auto readyA = QDir::home().filePath("a.ready");
        const auto readyB = QDir::home().filePath("b.ready");
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, struct, sys

home = os.environ['HOME']
dev = 'default'
if '--target' in sys.argv:
    dev = sys.argv[sys.argv.index('--target') + 1]
with open(os.path.join(home, 'invocations.log'), 'a') as f:
    f.write(dev + '\n')

signal.signal(signal.SIGTERM, lambda s, f: os._exit(1))

def loud(byte_count, amp):
    n = byte_count // 2
    return b''.join(struct.pack('<h', amp if i % 2 == 0 else -amp) for i in range(n))

if dev == 'mic.a':
    os.write(1, loud(6400, 12000))
    open(os.path.join(home, 'a.ready'), 'wb').close()
    signal.pause()
else:
    os.write(1, loud(6400, 9000) + b'\x00' * 32000)
    open(os.path.join(home, 'b.ready'), 'wb').close()
    signal.pause()
)"));

        Microphone mic;
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(readyA));
        QCoreApplication::processEvents();

        Listener listener;
        QSignalSpy ready(&listener, &Listener::ready);
        listener.start("mic.b", 60, &mic);
        QVERIFY(waitForFile(readyB));
        if (ready.isEmpty())
            QVERIFY(ready.wait(5000));
        const auto utterance = listener.takeAudio();
        QVERIFY(!utterance.isEmpty());
        QVERIFY(!utterance.contains(loudAudio(6400)));
        QCOMPARE(mic.takeStandby("mic.a").process, nullptr);

        const auto invocations = QString::fromUtf8(readFile(log)).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(invocations, QStringList({"mic.a", "mic.b"}));
        listener.cancel();
    }

    void emitsPausedOncePerVoiceBurstWithFullPrefixAndNeverAfterStop() {
        const auto warmReady = QDir::home().filePath("pause.ready"), goFifo = QDir::home().filePath("pause.go");
        QCOMPARE(::mkfifo(goFifo.toUtf8().constData(), 0600), 0);
        QVERIFY(installPythonTool("pw-record", R"(
import os, signal, struct
tone = lambda n, a: b''.join(struct.pack('<h', a if i % 2 == 0 else -a) for i in range(n // 2))
voice, quiet, blip = tone(12800, 12000), tone(6400, 65), tone(3200, 12000)
signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
os.write(1, voice + quiet + quiet)
open(os.path.join(os.environ['HOME'], 'pause.ready'), 'wb').close()
with open(os.path.join(os.environ['HOME'], 'pause.go'), 'rb', buffering=0) as f:
    for pad in (tone(320, 65), b''):
        f.read(1); os.write(1, pad + tone(16000, 65) + blip + quiet + voice + quiet)
signal.sigwait({signal.SIGTERM})
os.write(1, voice + quiet)
os._exit(1)
)"));
        Microphone mic;
        QSignalSpy paused(&mic, &Microphone::paused), captured(&mic, &Microphone::captured);
        mic.standby("mic.a", true);
        QVERIFY(waitForFile(warmReady));
        QCoreApplication::processEvents();
        mic.start("mic.a", 15);
        QVERIFY(paused.isEmpty());
        QFile trigger(goFifo);
        QVERIFY(trigger.open(QIODevice::WriteOnly));
        const int burst = 16000 + 3200 + 6400 + 12800 + 6400;
        trigger.write("1"); trigger.flush();
        QVERIFY(paused.wait(5000) && paused.size() == 1);
        const auto first = paused.at(0).first().toByteArray();
        QCOMPARE(first.size(), Microphone::preRollBytes + 320 + burst);
        trigger.write("2"); trigger.flush();
        QVERIFY(paused.wait(5000) && paused.size() == 2);
        const auto second = paused.at(1).first().toByteArray();
        QCOMPARE(second.size(), first.size() + burst);
        QVERIFY(second.startsWith(first));
        mic.finish();
        QVERIFY(captured.wait(5000) && paused.size() == 2);
        const auto finalPcm = captured.takeFirst().first().toByteArray();
        QCOMPARE(finalPcm.size(), second.size() + 12800 + 6400);
        QVERIFY(finalPcm.startsWith(second));
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    qputenv("PATH", home.filePath("bin").toUtf8());
    QCoreApplication app(argc, argv);
    MicrophoneTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "microphone_test.moc"
