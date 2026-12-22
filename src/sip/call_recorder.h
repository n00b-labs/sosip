#pragma once

// Call recording through a baresip audio filter: the filter sees every
// call's audio (encode side = our microphone, decode side = the peer) and,
// while a recording runs, the two are written as one stereo 16-bit WAV
// (left = us, right = the peer). One recording at a time.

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
// Finishes the file (WAV sizes); false when nothing was being recorded.
bool call_recorder_stop(std::filesystem::path &saved, double &seconds);
bool call_recorder_active();

} // namespace sosip
