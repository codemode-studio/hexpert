#pragma once

#include <QString>
#include <optional>

// Turns the speakers down while the user talks, and back to where they were.
class OtherSound {
public:
    OtherSound();
    ~OtherSound() { restore(); }
    bool lowered() const { return m_lowered.has_value(); }
    void lower(int speakers);
    void restore();

private:
    struct Change {
        int speakers;
        double before;
        double lowered;
    };
    static std::optional<double> volume(int speakers);
    static bool setVolume(int speakers, double volume);
    static QString recordPath();

    std::optional<Change> m_lowered;
};
