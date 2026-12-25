#pragma once

// Call recording through a baresip audio filter: the filter sees every
// call's audio (encode side = our microphone, decode side = the peer) and,
// while a recording runs, the two are written as one stereo 16-bit WAV
// (left = us, right = the peer). One recording at a time. The same filter
// plays hold music, because the recording must not hear it.

#include "core/hold_music.h"

#include <filesystem>
#include <string>

namespace sosip {

// Engine thread, after baresip is up / before it goes down. The filter
// applies to calls whose audio starts after registration.
void call_recorder_register();
void call_recorder_unregister();

// Any thread. start() creates the folder and the file; false with a reason.
// path becomes the file really used: a name that is taken is never overwritten.
bool call_recorder_start(std::filesystem::path &path, std::string &error);
// Leaves out what is said until resumed; the file stays open.
void call_recorder_pause(bool paused);
// The call is on hold: the microphone is not sent, so it is not recorded
// either. The held time stays in the file as silence.
void call_recorder_hold(bool held);
// The peer hears the music, from its start and over again, instead of the
// microphone, and the peer is not heard. Null: the call goes on.
void call_filter_music(HoldMusic music);

struct FinishedRecording {
    std::filesystem::path path; // empty: no sound came, so no file was kept
    double seconds = 0;
    bool complete = true;       // false: the disk did not take all of it
};
// Finishes the file (WAV sizes); false when nothing was being recorded.
bool call_recorder_stop(FinishedRecording &finished);
bool call_recorder_active(); // a file is open, paused or not

} // namespace sosip
