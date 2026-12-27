#pragma once

#include <QString>
#include <optional>

// Turns the speakers down while the user talks, and back to where they were.
class OtherSound {
public:
    OtherSound();
    ~OtherSound() { restore(); }
    bool lowered() const { return m_change.has_value(); }
    void lower(int speakers);
    // One step back up. A jump would sound like a voice to the echo canceller. Returns whether more steps are left.
    bool raise();
    void restore();

    // The volume the user picked, which is what the speakers go back to after being turned down.
    std::optional<double> chosen() const;
    bool choose(double volume);
    static bool mute(bool on);

private:
    struct Change {
        QString speakers;
        double before;
        double now;
    };
    bool move(double target);
    static std::optional<double> volume(const QString &speakers);
    static bool setVolume(const QString &speakers, double volume);
    static QString recordPath();

    std::optional<Change> m_change;
};
