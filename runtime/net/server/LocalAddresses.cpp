// The IPv4 addresses of this PC that players on other machines can type (the window and `status` show them).
#include "ServerHost.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#elif !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cstdlib>

namespace drakan::server {

namespace {

bool usable(const std::string& ip) {
    return !ip.empty() && ip.rfind("127.", 0) != 0 && ip.rfind("169.254.", 0) != 0 && ip != "0.0.0.0";
}

} // namespace

std::vector<std::string> localAddresses(const std::string& bind) {
    std::vector<std::string> out;
    if (!bind.empty() && bind != "0.0.0.0")
        return {bind};
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return out;
    char host[256] = {};
    if (gethostname(host, sizeof host) == 0) {
        addrinfo hints = {};
        hints.ai_family = AF_INET;
        addrinfo* list = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &list) == 0) {
            for (addrinfo* a = list; a; a = a->ai_next) {
                char ip[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr, ip, sizeof ip);
                if (usable(ip) && std::find(out.begin(), out.end(), ip) == out.end())
                    out.push_back(ip);
            }
            freeaddrinfo(list);
        }
    }
    WSACleanup();
#elif !defined(__EMSCRIPTEN__)
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (ifaddrs* a = list; a; a = a->ifa_next) {
            if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP))
                continue;
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr, ip, sizeof ip);
            if (usable(ip) && std::find(out.begin(), out.end(), ip) == out.end())
                out.push_back(ip);
        }
        freeifaddrs(list);
    }
#endif
    // The home and office network ranges first (192.168, 10, 172.16-31): that is the address most players type.
    const auto rank = [](const std::string& ip) {
        if (ip.rfind("192.168.", 0) == 0)
            return 0;
        if (ip.rfind("10.", 0) == 0)
            return 1;
        if (ip.rfind("172.", 0) == 0) {
            const int second = std::atoi(ip.c_str() + 4);
            if (second >= 16 && second <= 31)
                return 2;
        }
        return 3;
    };
    std::stable_sort(out.begin(), out.end(),
                     [&](const std::string& a, const std::string& b) { return rank(a) < rank(b); });
    return out;
}

} // namespace drakan::server
