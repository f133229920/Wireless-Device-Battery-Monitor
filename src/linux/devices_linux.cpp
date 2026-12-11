// Linux driver orchestration.
//
// Runs every portable vendor driver in the exact priority order from src/devices.cpp so shared
// vendor IDs (e.g. 3554, 3710, 373E, 248A, 1532, 046D) are claimed in the right order, plus
// Linux-specific serial, Bluetooth RFCOMM, and 4-tier kernel/UPower/BlueZ/HID power fallbacks.
#include "../devices.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "../drivers/drivers.h"
#include "../hid.h"
#include "power_linux.h"

#ifdef __linux__
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#ifndef HIDIOCGINPUT
#define HIDIOCGINPUT(len) _IOC(_IOC_READ | _IOC_WRITE, 'H', 0x0A, len)
#endif
#endif

bool HidDev::GetInputReport(BYTE reportId, std::vector<BYTE>& out) {
    if (!ok() || !c_.inLen()) return false;
#ifdef __linux__
    // hidraw control requests include the report-ID byte, even for an unnumbered report.
    std::vector<BYTE> report(c_.inLen() + (reportId == 0 ? 1 : 0), 0);
    report[0] = reportId;
    int count = ioctl(fd_, HIDIOCGINPUT(report.size()), report.data());
    if (count > 0 && (size_t)count <= report.size() && report[0] == reportId) {
        report.resize((size_t)count);
        out = std::move(report);
        return true;
    }
#endif
    // Keep upstream's interrupt-read fallback for numbered reports, but reject unrelated
    // input. Read() strips a leading zero, so it cannot reliably preserve an ID-0 report.
    std::vector<BYTE> input;
    if (reportId != 0 && Read(input, 50) > 0 && !input.empty() &&
        input[0] == reportId && input.size() <= c_.inLen()) {
        out = std::move(input);
        return true;
    }
    return false;
}

namespace {

std::string ConfigFilePath() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/wireless-battery/config.ini";
    const char* home = std::getenv("HOME");
    if (home && *home) return std::string(home) + "/.config/wireless-battery/config.ini";
    return "config.ini";
}

std::string TrimAscii(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// $XDG_CONFIG_HOME/wireless-battery/config.ini ([general] ignore-devices): "VID:PID" pairs in hex,
// separated by spaces, commas or semicolons (e.g. "28BD:0947, 046D:C547"). Matching devices are
// filtered out before any driver runs (issue #232).
std::vector<std::pair<USHORT, USHORT>> IgnoredDevices() {
    std::vector<std::pair<USHORT, USHORT>> out;
    std::ifstream f(ConfigFilePath());
    if (!f.is_open()) return out;

    bool inGeneral = false;
    std::string rawValue;
    std::string line;
    while (std::getline(f, line)) {
        std::string t = TrimAscii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t.front() == '[' && t.back() == ']') {
            std::string sec = TrimAscii(t.substr(1, t.size() - 2));
            inGeneral = (sec == "general");
            continue;
        }
        if (!inGeneral) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = TrimAscii(t.substr(0, eq));
        if (key == "ignore-devices") {
            rawValue = TrimAscii(t.substr(eq + 1));
            break;
        }
    }

    for (const char* p = rawValue.c_str(); *p;) {
        unsigned vid = 0, pid = 0;
        int used = 0;
        if (std::sscanf(p, " %x:%x%n", &vid, &pid, &used) == 2 && used > 0) {
            out.push_back({ (USHORT)vid, (USHORT)pid });
            p += used;
        } else {
            p++;
        }
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t') p++;
    }
    return out;
}

}  // namespace

std::vector<DeviceStatus> PollAllDevices() {
    PollContext ctx;
    ctx.colls = EnumHid();
    auto ignored = IgnoredDevices();
    if (!ignored.empty())
        ctx.colls.erase(std::remove_if(ctx.colls.begin(), ctx.colls.end(), [&](const HidColl& c) {
                            return std::find(ignored.begin(), ignored.end(), std::make_pair(c.vid, c.pid)) != ignored.end();
                        }),
                        ctx.colls.end());

    PollZebronics(ctx);  // Compx 3554:FC0A, before AULA and Kysona, which also scan VID 3554
    PollSinowealthReceiver(ctx);
    PollGlorious(ctx);
    PollAula(ctx);       // before Kysona (shares the 3554 vendor id) and SONiX (shares 05AC:024F)
    PollAulaMouse(ctx);
    PollAulaHeadset(ctx);
    PollEweadn(ctx);     // BeiYing mice: EWEADN S9 on 372E:1026/1033/103D/1055 receivers or 1027/1029/105E/108D cables, RK M3 on 1019 / 102A (AULA keeps 106C)
    PollDareu(ctx);
    PollPiao(ctx);       // IPI PIAO mouse on 372E:1014 receiver (and wired 1015/1028/1056)
    PollZenith(ctx);
    PollDarmoshark(ctx);
    PollDarmosharkNrf(ctx);
    PollWaizowlOgm(ctx);
    PollAtkSerial(ctx);  // before Kysona, which shares the ATK vendor id
    PollAtkMercury(ctx); // before Kysona, which must not send mouse queries to the Mercury receiver
    PollAtkKeyboard(ctx);
    PollRedragonEvision(ctx);
    PollPulsar(ctx);     // before Kysona, which also scans the 3710 vendor id
    PollAtkBitmouse(ctx);  // before Kysona, which would probe the NK dongle with the wrong protocol
    PollChimera(ctx);      // Chimera V2 mouse (3554:F512), before Kysona which shares the 3554 vendor id
    PollKysona(ctx);
    PollKeychron(ctx);
    PollCherry(ctx);
    PollNuphy(ctx);
    PollWobkey(ctx);
    PollCrociris(ctx);
    PollXiberia(ctx);
    PollArbiter(ctx);    // before Lamzu, which shares the 373E vendor id
    PollLamzu(ctx);
    PollEndgame(ctx);
    PollEndgameWe(ctx);
    PollVaxee(ctx);
    PollWlmouse(ctx);
    PollFinalmouse(ctx);
    PollScyrox(ctx);
    PollNinjutso(ctx);
    PollSprime(ctx);
    PollRawm(ctx);
    PollAkko(ctx);
    PollRongyuan(ctx);
    PollVgnClient(ctx);  // VGN: after the drivers that already claim VGN ids (320F ATK keyboards, 3554 Kysona/AULA, 3151 Rongyuan)
    PollSonix(ctx);
    PollViaDongle(ctx);
    PollSemico(ctx);
    PollAjazzAk992(ctx);
    PollPlayStationLink(ctx);
    PollFractal(ctx);
    PollJabra(ctx);
    PollJbl(ctx);
    PollRog(ctx);
    PollZowie(ctx);
    PollRoyalKludge(ctx);
    PollMchose(ctx);
    PollMchoseA5(ctx);
    PollRapoo(ctx);
    PollAreson(ctx);
    PollMchoseG3(ctx);
    PollMsi(ctx);
    PollMachenike(ctx);  // before Ajazz in PollMiscMice, which shares the L7's 248A vendor id
    PollNiceboy(ctx);    // exact 248A:FA02 match, also before the Ajazz / Delux pollers
    PollMchoseModern(ctx);
    PollMchoseHeadset(ctx);
    PollMchoseV9Pro(ctx);
    PollMchoseV9Turbo(ctx);  // V9 Turbo family: bare frame, not the MC one above
    PollVgn(ctx);
    PollMchoseKeyboard(ctx);  // 3837:3033 receiver, before the generic fallbacks
    PollMiscMice(ctx);
    PollFantech(ctx);
    PollRaigor(ctx);
    PollDexp(ctx);  // exact 32C2:0027 match
    PollSolakaka(ctx);  // exact ELAN 04F3:026E / 026F match
    PollRazerHeadsets(ctx);  // before the generic Razer driver, which shares the vendor id
    PollBarracudaPro(ctx);   // before the generic Razer driver as well
    PollHyperX(ctx);
    PollLogitechG435(ctx);  // before the HID++ driver, which shares the vendor id
    PollLogitechG735(ctx);  // likewise
    PollAstro(ctx);
    PollLogitech(ctx);
    PollRazer(ctx);
    PollSteelSeriesElite(ctx);
    PollSteelSeries(ctx);
    PollAudeze(ctx);
    PollEndorfy(ctx);
    PollTurtleBeach(ctx);
    PollRoccat(ctx);
    PollAkg(ctx);
    PollNzxt(ctx);
    PollPlantronics(ctx);
    PollCorsair(ctx);
    PollCoolerMaster(ctx);
    PollFinalmouse(ctx);     // UltralightX / Starlight X dongles
    PollLamzu(ctx);          // LAMZU wireless mice
    PollAula(ctx);           // AULA / MCHOSE wireless keyboards
    PollNinjutso(ctx);       // Sora V2 / Ten on their 1K receivers
    PollRapoo(ctx);          // Rapoo VT gaming mice (passive status reports)
    return DedupeByKey(std::move(ctx.out));
}

std::wstring DumpHidCollections() {
    std::wstring out = L"VID:PID    IF  UsagePg:Usage  In  Out Feat  Product\n";
    for (const auto& c : EnumHid()) {
        wchar_t line[256];
        swprintf(line, 256, L"%04X:%04X  %2d  %04X:%04X    %3u %3u %3u   ", c.vid, c.pid, c.iface,
                 c.page(), c.usage(), c.inLen(), c.outLen(), c.featLen());
        out += line + HidProduct(c) + L"\n";
    }
    out += DumpXentaFrames();
    out += DumpAstroFrames();
    out += DumpLinuxPower();
    return out;
}
