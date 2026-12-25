#pragma once

#include "core/call_tones.h"

#include <future>
#include <memory>
#include <string>
#include <vector>

namespace sosip {

// Plays one call sound at a time through baresip's wasapi player. Used on
// the engine thread only, between baresip's start and its close.
//
// Not baresip's play_tone: that one closes the device on the calling thread
// and waits until it has finished opening, half a second and more with a
// wireless headset. SIP would stand still for that long.
class TonePlayer {
public:
    TonePlayer();
    ~TonePlayer();
    TonePlayer(const TonePlayer &) = delete;
    TonePlayer &operator=(const TonePlayer &) = delete;

    // Replaces what is playing. device: a wasapi id, empty = the default one.
    // Returns 0 or an error number.
    int start(Tone tone, bool repeat, const std::string &device);
    // Silent at once; the device is closed in the background.
    void stop();
    // True when a tone that does not repeat has been played to its end.
    bool finished() const;
    // stop(), then waits until every device is closed.
    void close();

private:
    struct Stream;
    std::unique_ptr<Stream> stream_;
    std::vector<std::future<void>> closing_;
};

} // namespace sosip
