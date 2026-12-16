#pragma once
// The dedicated server's window (Windows: Win32 + Direct3D 11 + Dear ImGui, ServerWindow.cpp). Builds without it
// (Linux, the browser) get the stubs below and run the text console instead.

namespace drakan::server {

class ServerHost;

#ifdef DRAKAN_SERVER_WINDOW
// True when the window can open (the build has it).
bool serverWindowAvailable();
// Runs `host` on a thread of its own and shows the window until it is closed or the host quits; every button posts a
// console command line to the host. Returns the process exit code.
int runServerWindow(ServerHost& host);
#else
inline bool serverWindowAvailable() {
    return false;
}
inline int runServerWindow(ServerHost&) {
    return 2;
}
#endif

} // namespace drakan::server
