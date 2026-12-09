// Linux first start: compiles the game code from the player's disc in a window of its own.
#pragma once

#include <functional>
#include <string>

namespace tz::firststart {

// Runs `sh <script> <xex> <out> <work dir of xex>` (tools/make_module.sh): asks first unless `ask` is
// false, then shows the build's steps and progress; on failure the end of its output (all of it goes
// to build.log beside the xex). True when <out> was built. With `onLine` there is no window and no
// question: every line of the build's output goes to it instead (RecompLauncher's setup step, --prepare).
bool build(const std::string& script, const std::string& xexPath, const std::string& outPath, bool ask,
           const std::function<void(const std::string&)>& onLine = nullptr);

}  // namespace tz::firststart
