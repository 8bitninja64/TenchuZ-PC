#include "net/session.h"

#include "host/settings.h"
#include "net/config.h"
#include "net/identity.h"
#include "net/presence.h"
#include "net/steam.h"

namespace tz {
void logf(const char* format, ...);
}

namespace tz::net {

void startMultiplayer(const host::Settings& settings, const std::string& version) {
    Options options;
    options.enabled = settings.multiplayer;
    options.mode = settings.multiplayerSteam ? Mode::Steam : Mode::Lan;
    options.address = settings.multiplayerAddress;
    options.name = settings.onlineName;
    configure(options);
    const Resolved& r = resolved();
    if (!r.requested) return;
    try {
        identity::self();  // made now on the first start, so the menu can show the code
    } catch (const std::exception& error) {
        disable(std::string("Your player identity could not be saved: ") + error.what());
        return;
    }
    if (r.mode == Mode::Steam) {
        std::string problem;
        if (!steam::start(problem, settings.steamFindable)) {
            disable(problem);
            return;
        }
    }
    presence::start(version);
}

}  // namespace tz::net
