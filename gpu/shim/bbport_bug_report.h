// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge M-R8; LittleBigPlanet 3 PC's PT4-REPORT, lbp3_bug_report.h, rewritten for LBPPC's privacy rules):
// the in-game bug report. F12 (only with lbppc.ini bug_report=1, off by default) or the About page's button writes
// ONE local zip, <data>/out/reports/LBPPC-ingame-<date>-<time>.zip, next to the launcher's "Make a report" zips:
//   report.txt  when, the trigger, LBPPC's version, where player 1 is (level, position), frame stats, players;
//   lbppc.ini   the game's settings, lines whose key names a secret left out (password, token, key, ...);
//   inputs.csv  the last 30 s of controller reads (buttons, sticks; no keyboard text);
//   picture.png only when the player turned report_picture on (off by default): the next game frame, no menu.
// Nothing is sent anywhere: the player chooses whether to send the file. launcher.json (the password, sign-in tokens)
// is never read. The game's log is not in it (the launcher's "Make a report" adds the logs with names scrubbed).
// Nothing here waits on the game's threads; the zip is written on a thread of its own.
#pragma once

#include <string>
#include "../../src/record_pad.h"

namespace BbBugReport {

/// Any thread: starts a report. False while one is still being made.
bool Request(const char* trigger);
/// A report is being made.
bool Busy();
/// Present thread, each game frame: the PNG path this frame's picture goes to (only when the player opted in), or "".
std::string TakePictureRequest();
/// Writer thread: the picture is written (`ok`) or could not be.
void PictureWritten(bool ok);
/// Pad reads are wanted (the input log; only while F12 or the About button can make a report).
bool InputsWanted();
/// Pad thread: one controller read.
void NotePad(const Lbp3PadRecord& record);
/// The overlay: the line to show now ("Saved ..." / "Making a bug report ..."), empty for none; `alpha` fades it.
std::string Toast(float& alpha, bool& error);
/// A toast is up (the overlay draws while it is).
bool ToastActive();
/// The last result for the About page, empty before the first report.
std::string LastResult();

/// merge M-R9: the overlay's "perf now" line (their perf-stats sampler: GPU, CPU, RAM, VRAM), in report.txt when set.
void SetPerfLine(std::string (*line)());

/// For tests: the lbppc.ini text with secret-looking keys left out.
std::string ScrubSettings(const std::string& ini);

} // namespace BbBugReport
