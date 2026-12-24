#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <setupapi.h>
#include <devguid.h>
#include <devpkey.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi1_4.h>

#include "system_monitor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>

namespace porttool {

namespace {

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::wstring TrimStr(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && std::iswspace(s[a])) ++a;
    size_t b = s.size();
    while (b > a && std::iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring AnsiToWide(const char* src, size_t maxLen = 256) {
    if (!src || !src[0]) return L"";
    size_t len = strnlen(src, maxLen);
    if (len == 0) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, src, static_cast<int>(len), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, src, static_cast<int>(len), out.data(), needed);
    return TrimStr(out);
}

const wchar_t* BusTypeToString(STORAGE_BUS_TYPE bus) {
    switch (bus) {
        case BusTypeNvme:  return L"NVMe SSD";
        case BusTypeSata:  return L"SATA";
        case BusTypeUsb:   return L"USB Storage";
        case BusTypeScsi:  return L"SCSI";
        case BusTypeSas:   return L"SAS";
        case BusTypeRAID:  return L"RAID";
        case BusTypeSd:    return L"SD Card";
        case BusTypeMmc:   return L"eMMC";
        case BusTypeAtapi: return L"ATAPI";
        default:           return L"Storage";
    }
}

std::wstring FormatUptime(uint64_t ms) {
    uint64_t totalSec = ms / 1000ULL;
    uint64_t days = totalSec / 86400ULL;
    uint64_t hrs  = (totalSec % 86400ULL) / 3600ULL;
    uint64_t mins = (totalSec % 3600ULL) / 60ULL;
    uint64_t secs = totalSec % 60ULL;
    wchar_t buf[64];
    swprintf_s(buf, L"%llu:%02llu:%02llu:%02llu", days, hrs, mins, secs);
    return buf;
}

std::wstring FormatCacheSize(uint64_t bytes) {
    if (bytes == 0) return L"N/A";
    wchar_t buf[32];
    if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        swprintf_s(buf, L"%llu KB", bytes / 1024ULL);
    }
    return buf;
}

std::wstring ToLowerStr(const std::wstring& s) {
    std::wstring r = s;
    std::transform(r.begin(), r.end(), r.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return r;
}

std::wstring ReadDevPropString(HDEVINFO hDev, PSP_DEVINFO_DATA did, const DEVPROPKEY& key) {
    DEVPROPTYPE type = 0;
    DWORD reqSize = 0;
    SetupDiGetDevicePropertyW(hDev, did, &key, &type, nullptr, 0, &reqSize, 0);
    if (reqSize <= sizeof(wchar_t) || type != DEVPROP_TYPE_STRING) return L"";
    std::vector<uint8_t> buf(reqSize, 0);
    if (!SetupDiGetDevicePropertyW(hDev, did, &key, &type, buf.data(), reqSize, nullptr, 0)) return L"";
    return TrimStr(reinterpret_cast<const wchar_t*>(buf.data()));
}

std::wstring ReadDevPropDate(HDEVINFO hDev, PSP_DEVINFO_DATA did, const DEVPROPKEY& key) {
    DEVPROPTYPE type = 0;
    FILETIME ft{};
    if (!SetupDiGetDevicePropertyW(hDev, did, &key, &type,
                                   reinterpret_cast<PBYTE>(&ft), sizeof(ft), nullptr, 0) ||
        type != DEVPROP_TYPE_FILETIME) {
        return L"";
    }
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st) || st.wYear < 1990) return L"";
    wchar_t buf[32];
    swprintf_s(buf, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

const wchar_t* SmbiosMemTypeToString(uint8_t t) {
    switch (t) {
        case 0x12: return L"DDR";
        case 0x13: return L"DDR2";
        case 0x18: return L"DDR3";
        case 0x1A: return L"DDR4";
        case 0x1B: return L"LPDDR";
        case 0x1C: return L"LPDDR2";
        case 0x1D: return L"LPDDR3";
        case 0x1E: return L"LPDDR4";
        case 0x22: return L"DDR5";
        case 0x23: return L"LPDDR5";
        default:   return L"DRAM";
    }
}

const wchar_t* SmbiosFormFactorToString(uint8_t f) {
    switch (f) {
        case 0x09: return L"DIMM";
        case 0x0D: return L"SODIMM";
        case 0x0B: return L"RIMM";
        case 0x0C: return L"Row of Chips";
        default:   return L"System Memory";
    }
}

void ParseSmbiosMemoryInfo(std::wstring& outType, std::wstring& outSpeed,
                           std::wstring& outForm, std::wstring& outSlots, std::wstring& outMfg) {
    DWORD sz = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (sz < 16 || sz > 1024 * 1024) return;

    std::vector<uint8_t> raw(sz, 0);
    if (GetSystemFirmwareTable('RSMB', 0, raw.data(), sz) != sz) return;

    // RawSMBIOSData header is 8 bytes: Used20CallingMethod(1), Major(1), Minor(1), DmiRev(1), Length(4)
    DWORD tableLen = *reinterpret_cast<const DWORD*>(raw.data() + 4);
    if (8 + tableLen > sz) tableLen = sz - 8;

    const uint8_t* ptr = raw.data() + 8;
    const uint8_t* end = ptr + tableLen;

    int totalSlots = 0;
    int usedSlots  = 0;
    uint32_t maxSpeed = 0;
    uint8_t  memType  = 0;
    uint8_t  formFac  = 0;
    std::wstring mfg;

    while (ptr + 4 <= end) {
        uint8_t type = ptr[0];
        uint8_t len  = ptr[1];
        if (len < 4 || ptr + len > end) break;

        // Collect trailing null-terminated strings for this SMBIOS structure
        const uint8_t* strStart = ptr + len;
        std::vector<std::string> strings;
        const uint8_t* sp = strStart;
        while (sp < end) {
            if (*sp == 0) {
                if (sp == strStart) { sp += 2; break; } // empty string list ends with \0\0
                ++sp;
                break;
            }
            const char* s = reinterpret_cast<const char*>(sp);
            size_t slen = strnlen(s, static_cast<size_t>(end - sp));
            strings.emplace_back(s, slen);
            sp += slen + 1;
            if (sp < end && *sp == 0) { ++sp; break; }
        }

        if (type == 17 && len >= 0x1B) { // Type 17: Memory Device
            ++totalSlots;
            uint16_t sizeField = *reinterpret_cast<const uint16_t*>(ptr + 0x0C);
            if (sizeField != 0 && sizeField != 0xFFFF) {
                ++usedSlots;
                if (formFac == 0) formFac = ptr[0x0E];
                if (memType == 0) memType = ptr[0x12];

                uint16_t speedMhz = *reinterpret_cast<const uint16_t*>(ptr + 0x15);
                uint32_t cfgSpeed = (len >= 0x22) ? *reinterpret_cast<const uint16_t*>(ptr + 0x20) : 0;
                uint32_t effSpeed = (cfgSpeed > 0 && cfgSpeed < 0xFFFF) ? cfgSpeed : speedMhz;
                if (effSpeed > maxSpeed && effSpeed < 0xFFFF) maxSpeed = effSpeed;

                if (mfg.empty() && len > 0x17) {
                    uint8_t mfgIdx = ptr[0x17];
                    if (mfgIdx > 0 && mfgIdx <= strings.size()) {
                        std::wstring cand = AnsiToWide(strings[mfgIdx - 1].c_str());
                        if (!cand.empty() && cand != L"Unknown" && cand != L"NO DIMM") mfg = cand;
                    }
                }
            }
        }

        ptr = sp;
        if (type == 127) break; // End-of-table
    }

    if (memType != 0) outType = SmbiosMemTypeToString(memType);
    if (formFac != 0) outForm = SmbiosFormFactorToString(formFac);
    if (maxSpeed > 0) outSpeed = std::to_wstring(maxSpeed) + L" MT/s";
    if (totalSlots > 0) outSlots = std::to_wstring(usedSlots) + L" of " + std::to_wstring(totalSlots);
    if (!mfg.empty()) outMfg = mfg;
}

void UpsertTrackSample(std::vector<MetricTrack>& tracks, const wchar_t* key,
                       const wchar_t* label, MetricUnit unit, double val, bool isValid) {
    for (auto& t : tracks) {
        if (t.key == key) {
            t.label = label;
            t.unit  = unit;
            t.Push(val, isValid);
            return;
        }
    }
    MetricTrack nt{};
    nt.key   = key;
    nt.label = label;
    nt.unit  = unit;
    nt.Push(val, isValid);
    tracks.push_back(std::move(nt));
}

// Minimal WDDM D3DKMT definitions (read-only QueryAdapterInfo from gdi32.dll, same as Task Manager)
using NTSTATUS_KMT = LONG;
constexpr UINT kKmtQaiAdapterPerfData = 62;

struct KmtOpenAdapterFromLuid {
    LUID AdapterLuid;
    UINT hAdapter;
};

struct KmtCloseAdapter {
    UINT hAdapter;
};

struct KmtQueryAdapterInfo {
    UINT  hAdapter;
    UINT  Type;
    void* pPrivateDriverData;
    UINT  PrivateDriverDataSize;
};

struct KmtAdapterPerfData {
    UINT32 PhysicalAdapterIndex;
    UINT64 MemoryFrequency;      // Hz
    UINT64 MaxMemoryFrequency;   // Hz
    UINT64 MaxMemoryFrequencyOC; // Hz
    UINT64 MemoryBandwidth;      // Bytes/s
    UINT64 PCIEBandwidth;        // Bytes/s
    UINT32 FanRPM;
    UINT32 Power;                // Tenths of a percent of TDP (1000 = 100%)
    UINT32 Temperature;          // Tenths of a degree Celsius (450 = 45.0 C)
    UCHAR  PowerStateOverride;
};

using FnD3DKMTOpenAdapterFromLuid = NTSTATUS_KMT(WINAPI*)(KmtOpenAdapterFromLuid*);
using FnD3DKMTQueryAdapterInfo    = NTSTATUS_KMT(WINAPI*)(const KmtQueryAdapterInfo*);
using FnD3DKMTCloseAdapter        = NTSTATUS_KMT(WINAPI*)(const KmtCloseAdapter*);

struct GpuPerfTelemetry {
    bool     hasTemp      = false;
    double   tempC        = 0.0;
    bool     hasPowerW    = false;
    double   powerWatts   = 0.0;
    bool     hasPowerPct  = false;
    double   powerPct     = 0.0;
    uint32_t fanRpm       = 0;
    uint64_t memFreqHz    = 0;
    std::wstring tempSource;
    std::wstring powerSource;
};

GpuPerfTelemetry QueryGpuPerfTelemetry(LUID luid, UINT vendorId, UINT deviceId) {
    GpuPerfTelemetry out{};

    // 1. WDDM D3DKMTQueryAdapterInfo (built-in gdi32.dll — works on AMD, NVIDIA, Intel WDDM 2.4+)
    static HMODULE hGdi = GetModuleHandleW(L"gdi32.dll");
    static auto fnOpen  = hGdi ? reinterpret_cast<FnD3DKMTOpenAdapterFromLuid>(GetProcAddress(hGdi, "D3DKMTOpenAdapterFromLuid")) : nullptr;
    static auto fnQuery = hGdi ? reinterpret_cast<FnD3DKMTQueryAdapterInfo>(GetProcAddress(hGdi, "D3DKMTQueryAdapterInfo"))       : nullptr;
    static auto fnClose = hGdi ? reinterpret_cast<FnD3DKMTCloseAdapter>(GetProcAddress(hGdi, "D3DKMTCloseAdapter"))               : nullptr;

    if (fnOpen && fnQuery && fnClose) {
        KmtOpenAdapterFromLuid openArg{};
        openArg.AdapterLuid = luid;
        if (fnOpen(&openArg) == 0 && openArg.hAdapter != 0) {
            KmtAdapterPerfData perf{};
            perf.PhysicalAdapterIndex = 0;
            KmtQueryAdapterInfo q{};
            q.hAdapter              = openArg.hAdapter;
            q.Type                  = kKmtQaiAdapterPerfData;
            q.pPrivateDriverData    = &perf;
            q.PrivateDriverDataSize = sizeof(perf);

            if (fnQuery(&q) == 0) {
                if (perf.Temperature > 0 && perf.Temperature < 1500) {
                    out.hasTemp    = true;
                    out.tempC      = static_cast<double>(perf.Temperature) / 10.0;
                    out.tempSource = L"WDDM D3DKMT GPU Thermal Sensor";
                }
                if (perf.Power > 0 && perf.Power <= 2000) {
                    out.hasPowerPct = true;
                    out.powerPct    = static_cast<double>(perf.Power) / 10.0;
                }
                out.fanRpm    = perf.FanRPM;
                out.memFreqHz = perf.MemoryFrequency;
            }

            KmtCloseAdapter closeArg{ openArg.hAdapter };
            fnClose(&closeArg);
        }
    }

    // 2. Optional read-only NVML query for NVIDIA GPUs (only if driver's nvml.dll is already on system)
    if (vendorId == 0x10DE) {
        static bool nvmlInitAttempted = false;
        static bool nvmlReady = false;
        using FnNvmlInit     = int(*)(void);
        using FnNvmlGetCount = int(*)(unsigned int*);
        using FnNvmlGetByIdx = int(*)(unsigned int, void**);
        using FnNvmlGetPci   = int(*)(void*, void*);
        using FnNvmlGetTemp  = int(*)(void*, int, unsigned int*);
        using FnNvmlGetPower = int(*)(void*, unsigned int*);

        static FnNvmlGetCount fnCount = nullptr;
        static FnNvmlGetByIdx fnByIdx = nullptr;
        static FnNvmlGetPci   fnPci   = nullptr;
        static FnNvmlGetTemp  fnTemp  = nullptr;
        static FnNvmlGetPower fnPower = nullptr;

        if (!nvmlInitAttempted) {
            nvmlInitAttempted = true;
            HMODULE hNvml = LoadLibraryW(L"nvml.dll");
            if (hNvml) {
                auto fnInit = reinterpret_cast<FnNvmlInit>(GetProcAddress(hNvml, "nvmlInit_v2"));
                fnCount = reinterpret_cast<FnNvmlGetCount>(GetProcAddress(hNvml, "nvmlDeviceGetCount_v2"));
                fnByIdx = reinterpret_cast<FnNvmlGetByIdx>(GetProcAddress(hNvml, "nvmlDeviceGetHandleByIndex_v2"));
                fnPci   = reinterpret_cast<FnNvmlGetPci>(GetProcAddress(hNvml, "nvmlDeviceGetPciInfo_v3"));
                fnTemp  = reinterpret_cast<FnNvmlGetTemp>(GetProcAddress(hNvml, "nvmlDeviceGetTemperature"));
                fnPower = reinterpret_cast<FnNvmlGetPower>(GetProcAddress(hNvml, "nvmlDeviceGetPowerUsage"));
                if (fnInit && fnCount && fnByIdx && fnTemp && fnPower && fnInit() == 0) {
                    nvmlReady = true;
                }
            }
        }

        if (nvmlReady) {
            unsigned int count = 0;
            if (fnCount(&count) == 0 && count > 0) {
                for (unsigned int i = 0; i < count; ++i) {
                    void* dev = nullptr;
                    if (fnByIdx(i, &dev) != 0 || !dev) continue;

                    // Match PCI deviceId if multiple NVIDIA GPUs exist
                    if (count > 1 && fnPci) {
                        struct NvmlPciInfo {
                            char busIdLegacy[16];
                            unsigned int domain, bus, device, pciDeviceId, pciSubSystemId;
                            char busId[32];
                        } pci{};
                        if (fnPci(dev, &pci) == 0) {
                            UINT nvDevId = (pci.pciDeviceId >> 16) & 0xFFFF;
                            if (nvDevId != 0 && nvDevId != deviceId) continue;
                        }
                    }

                    unsigned int tC = 0;
                    if (fnTemp(dev, 0 /* NVML_TEMPERATURE_GPU */, &tC) == 0 && tC > 0 && tC < 130) {
                        out.hasTemp    = true;
                        out.tempC      = static_cast<double>(tC);
                        out.tempSource = L"NVIDIA GPU Thermal Sensor (NVML)";
                    }
                    unsigned int mw = 0;
                    if (fnPower(dev, &mw) == 0 && mw > 0) {
                        out.hasPowerW   = true;
                        out.powerWatts  = static_cast<double>(mw) / 1000.0;
                        out.powerSource = L"NVIDIA GPU Power Sensor (NVML)";
                    }
                    break;
                }
            }
        }
    }

    return out;
}

} // namespace

SystemMonitor::SystemMonitor() {
    startTickMs_ = GetTickCount64();
    InitStaticHardwareInfo();
    InitPdhCounters();
}

SystemMonitor::~SystemMonitor() {
    ShutdownPdhCounters();
}

void SystemMonitor::InitStaticHardwareInfo() {
    // 1. CPU Name, Vendor, Identifier & Base Speed from Registry (strictly KEY_READ)
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        wchar_t buf[256]{};
        DWORD sz = sizeof(buf);
        if (RegQueryValueExW(hKey, L"ProcessorNameString", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS) {
            cpuName_ = TrimStr(buf);
        }
        sz = sizeof(buf);
        if (RegQueryValueExW(hKey, L"VendorIdentifier", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS) {
            cpuVendor_ = TrimStr(buf);
        }
        sz = sizeof(buf);
        if (RegQueryValueExW(hKey, L"Identifier", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS) {
            cpuIdentifier_ = TrimStr(buf);
        }
        DWORD mhz = 0;
        DWORD mhzSz = sizeof(mhz);
        if (RegQueryValueExW(hKey, L"~MHz", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(&mhz), &mhzSz) == ERROR_SUCCESS) {
            cpuBaseMhz_ = mhz;
        }
        RegCloseKey(hKey);
    }

    // 2. Logical / Physical Cores, Sockets, Caches via GetLogicalProcessorInformationEx
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len, 0);
        if (GetLogicalProcessorInformationEx(
                RelationAll,
                reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
                &len)) {
            uint32_t cores = 0, sockets = 0;
            uint64_t l1 = 0, l2 = 0, l3 = 0;
            DWORD offset = 0;
            while (offset < len) {
                auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
                if (info->Size == 0) break;
                if (info->Relationship == RelationProcessorCore) {
                    ++cores;
                } else if (info->Relationship == RelationProcessorPackage) {
                    ++sockets;
                } else if (info->Relationship == RelationCache) {
                    if (info->Cache.Level == 1)      l1 += info->Cache.CacheSize;
                    else if (info->Cache.Level == 2) l2 += info->Cache.CacheSize;
                    else if (info->Cache.Level == 3) l3 += info->Cache.CacheSize;
                }
                offset += info->Size;
            }
            if (cores > 0)   cpuPhysCores_ = cores;
            if (sockets > 0) cpuSockets_   = sockets;
            cpuL1Bytes_ = l1;
            cpuL2Bytes_ = l2;
            cpuL3Bytes_ = l3;
        }
    }

    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    cpuLogProcs_ = si.dwNumberOfProcessors;
    if (cpuPhysCores_ == 0) cpuPhysCores_ = cpuLogProcs_;
    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64)      cpuArch_ = L"x64 (AMD64)";
    else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) cpuArch_ = L"ARM64";
    else                                                                cpuArch_ = L"x86";

    cpuVirtEnabled_ = (IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) != FALSE);

    ULONGLONG installedKb = 0;
    if (GetPhysicallyInstalledSystemMemory(&installedKb)) {
        physInstalledKb_ = installedKb;
    }

    // 3. SMBIOS Type 17 RAM specs (DDR5/DDR4, MT/s, Form Factor, Slots Used)
    ParseSmbiosMemoryInfo(ramType_, ramSpeed_, ramFormFactor_, ramSlotsUsed_, ramManufacturer_);

    // 4. Read-only SetupAPI Driver metadata for CPU, GPUs, and Disks
    static const DEVPROPKEY kPropDeviceDesc     = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 2 };
    static const DEVPROPKEY kPropFriendlyName   = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
    static const DEVPROPKEY kPropLocationInfo   = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 15 };
    static const DEVPROPKEY kPropDriverDate     = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad, 0x97, 0xe5, 0x93, 0xa7, 0x0c, 0x75, 0xd6 } }, 2 };
    static const DEVPROPKEY kPropDriverVersion  = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad, 0x97, 0xe5, 0x93, 0xa7, 0x0c, 0x75, 0xd6 } }, 3 };
    static const DEVPROPKEY kPropDriverProvider = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad, 0x97, 0xe5, 0x93, 0xa7, 0x0c, 0x75, 0xd6 } }, 9 };

    auto collectDrivers = [&](const GUID& classGuid, std::vector<PnpDriverInfo>& dst) {
        HDEVINFO hDev = SetupDiGetClassDevsW(&classGuid, nullptr, nullptr, DIGCF_PRESENT);
        if (hDev == INVALID_HANDLE_VALUE) return;
        for (DWORD idx = 0; idx < 32; ++idx) {
            SP_DEVINFO_DATA did{};
            did.cbSize = sizeof(did);
            if (!SetupDiEnumDeviceInfo(hDev, idx, &did)) break;

            PnpDriverInfo info{};
            wchar_t instBuf[256]{};
            if (SetupDiGetDeviceInstanceIdW(hDev, &did, instBuf, 256, nullptr)) {
                info.instanceId = instBuf;
            }
            std::wstring desc = ReadDevPropString(hDev, &did, kPropDeviceDesc);
            std::wstring friendly = ReadDevPropString(hDev, &did, kPropFriendlyName);
            info.matchHint      = ToLowerStr(info.instanceId + L" " + friendly + L" " + desc);
            info.driverVersion  = ReadDevPropString(hDev, &did, kPropDriverVersion);
            info.driverDate     = ReadDevPropDate(hDev, &did, kPropDriverDate);
            info.driverProvider = ReadDevPropString(hDev, &did, kPropDriverProvider);
            info.locationInfo   = ReadDevPropString(hDev, &did, kPropLocationInfo);
            dst.push_back(std::move(info));
        }
        SetupDiDestroyDeviceInfoList(hDev);
    };

    std::vector<PnpDriverInfo> cpuDrvs;
    collectDrivers(GUID_DEVCLASS_PROCESSOR, cpuDrvs);
    if (!cpuDrvs.empty()) {
        if (!cpuDrvs[0].driverVersion.empty())  cpuDriverVer_  = cpuDrvs[0].driverVersion;
        if (!cpuDrvs[0].driverDate.empty())     cpuDriverDate_ = cpuDrvs[0].driverDate;
        if (!cpuDrvs[0].driverProvider.empty()) cpuDriverProv_ = cpuDrvs[0].driverProvider;
    }
    collectDrivers(GUID_DEVCLASS_DISPLAY,   gpuDrivers_);
    collectDrivers(GUID_DEVCLASS_DISKDRIVE, diskDrivers_);
}

void SystemMonitor::InitPdhCounters() {
    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS || !q) return;
    pdhQuery_ = q;

    auto addCounter = [&](const wchar_t* path, void*& outHandle) {
        PDH_HCOUNTER h = nullptr;
        if (PdhAddEnglishCounterW(q, path, 0, &h) == ERROR_SUCCESS) {
            outHandle = h;
        }
    };

    addCounter(L"\\Processor Information(_Total)\\% Processor Utility",     pdhCpuUtil_);
    addCounter(L"\\Processor Information(_Total)\\% Processor Performance", pdhCpuPerf_);
    addCounter(L"\\Processor Information(_Total)\\% Privileged Time",       pdhCpuPriv_);
    addCounter(L"\\Processor Information(_Total)\\% User Time",             pdhCpuUser_);
    addCounter(L"\\Processor Information(_Total)\\Interrupts/sec",          pdhCpuIntr_);
    addCounter(L"\\Processor Information(_Total)\\DPCs Queued/sec",         pdhCpuDpc_);
    addCounter(L"\\System\\Context Switches/sec",                           pdhSysCtxSw_);
    addCounter(L"\\System\\System Calls/sec",                               pdhSysCalls_);
    addCounter(L"\\Memory\\Page Faults/sec",                                pdhMemFaults_);
    addCounter(L"\\Memory\\Pages Input/sec",                                pdhMemHardF_);
    addCounter(L"\\Energy Meter(RAPL_Package0_PKG)\\Power",                 pdhRaplPkg_);
    addCounter(L"\\Thermal Zone Information(*)\\Temperature",               pdhThermals_);
    addCounter(L"\\GPU Engine(*)\\Utilization Percentage",                  pdhGpuEngine_);

    PdhCollectQueryData(q);
}

void SystemMonitor::ShutdownPdhCounters() {
    if (pdhQuery_) {
        PdhCloseQuery(static_cast<PDH_HQUERY>(pdhQuery_));
        pdhQuery_     = nullptr;
        pdhCpuUtil_   = nullptr;
        pdhCpuPerf_   = nullptr;
        pdhCpuPriv_   = nullptr;
        pdhCpuUser_   = nullptr;
        pdhCpuIntr_   = nullptr;
        pdhCpuDpc_    = nullptr;
        pdhSysCtxSw_  = nullptr;
        pdhSysCalls_  = nullptr;
        pdhMemFaults_ = nullptr;
        pdhMemHardF_  = nullptr;
        pdhRaplPkg_   = nullptr;
        pdhThermals_  = nullptr;
        pdhGpuEngine_ = nullptr;
    }
}

void SystemMonitor::PollOnce() {
    uint64_t nowMs = GetTickCount64();
    if (pdhQuery_) {
        PdhCollectQueryData(static_cast<PDH_HQUERY>(pdhQuery_));
    }

    std::vector<SysCompInfo> polled;
    polled.reserve(16);

    PollCpu(polled, nowMs);
    PollGpus(polled, nowMs);
    PollDisks(polled, nowMs);
    PollMemory(polled, nowMs);

    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::wstring> newOrder;
    newOrder.reserve(polled.size());

    for (auto& c : polled) {
        newOrder.push_back(c.id);
        auto it = comps_.find(c.id);
        if (it == comps_.end()) {
            c.history.push_back(c.current);
            comps_.emplace(c.id, std::move(c));
        } else {
            auto& ex = it->second;
            ex.name               = c.name;
            ex.shortSubtitle      = c.shortSubtitle;
            ex.type               = c.type;
            ex.utilSummary        = c.utilSummary;
            ex.dataSummary        = c.dataSummary;
            ex.powerSummary       = c.powerSummary;
            ex.tempSummary        = c.tempSummary;
            ex.utilTitle          = c.utilTitle;
            ex.utilSeries1Name    = c.utilSeries1Name;
            ex.utilSeries2Name    = c.utilSeries2Name;
            ex.dataTitle          = c.dataTitle;
            ex.dataSeries1Name    = c.dataSeries1Name;
            ex.dataSeries2Name    = c.dataSeries2Name;
            ex.dataIsBytesNotRate = c.dataIsBytesNotRate;
            ex.powerNote          = c.powerNote;
            ex.tempNote           = c.tempNote;
            ex.details            = std::move(c.details);
            ex.current            = c.current;
            ex.history.push_back(c.current);
            if (ex.history.size() > kMaxHistorySamples) {
                ex.history.erase(ex.history.begin(),
                                 ex.history.begin() + (ex.history.size() - kMaxHistorySamples));
            }
            // Append each incoming single-sample metric track into ex.metricTracks
            for (const auto& mt : c.metricTracks) {
                if (!mt.values.empty()) {
                    UpsertTrackSample(ex.metricTracks, mt.key.c_str(), mt.label.c_str(), mt.unit,
                                      mt.values.back(), mt.valid.back());
                }
            }
        }
    }

    compOrder_ = std::move(newOrder);
}

std::vector<SysCompInfo> SystemMonitor::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SysCompInfo> res;
    res.reserve(compOrder_.size());
    for (const auto& id : compOrder_) {
        auto it = comps_.find(id);
        if (it != comps_.end()) res.push_back(it->second);
    }
    return res;
}

// ============================================================================
// 1. PROCESSOR (CPU)
// ============================================================================
void SystemMonitor::PollCpu(std::vector<SysCompInfo>& out, uint64_t nowMs) {
    SysCompInfo c{};
    c.id   = L"sys:cpu";
    c.name = cpuName_;
    c.type = SysCompType::CPU;
    c.shortSubtitle = std::to_wstring(cpuPhysCores_) + L" Cores / " + std::to_wstring(cpuLogProcs_) + L" Logical";
    c.current.timestampMs = nowMs;

    // Utilization (prefer PDH % Processor Utility, fallback to GetSystemTimes)
    double cpuPct = 0.0;
    bool hasCpuPct = false;
    if (pdhCpuUtil_) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhCpuUtil_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS) {
            cpuPct = std::clamp(v.doubleValue, 0.0, 100.0);
            hasCpuPct = true;
        }
    }

    FILETIME ftIdle{}, ftKernel{}, ftUser{};
    if (GetSystemTimes(&ftIdle, &ftKernel, &ftUser)) {
        uint64_t idle   = FileTimeToU64(ftIdle);
        uint64_t kernel = FileTimeToU64(ftKernel);
        uint64_t user   = FileTimeToU64(ftUser);
        if (hasPrevCpu_) {
            uint64_t dIdle   = idle - prevIdle_;
            uint64_t dKernel = kernel - prevKernel_;
            uint64_t dUser   = user - prevUser_;
            uint64_t total   = dKernel + dUser;
            if (!hasCpuPct && total > 0) {
                cpuPct = std::clamp(static_cast<double>(total - dIdle) * 100.0 / static_cast<double>(total), 0.0, 100.0);
                hasCpuPct = true;
            }
        }
        prevIdle_ = idle; prevKernel_ = kernel; prevUser_ = user;
        hasPrevCpu_ = true;
    }

    double kernelPct = 0.0;
    bool hasKernel = false;
    if (pdhCpuPriv_) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhCpuPriv_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS) {
            kernelPct = std::clamp(v.doubleValue, 0.0, 100.0);
            hasKernel = true;
        }
    }

    // Live Clock Speed via % Processor Performance * Base MHz
    double curGhz = (cpuBaseMhz_ > 0) ? (static_cast<double>(cpuBaseMhz_) / 1000.0) : 0.0;
    if (pdhCpuPerf_ && cpuBaseMhz_ > 0) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhCpuPerf_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS && v.doubleValue > 0.0) {
            curGhz = (static_cast<double>(cpuBaseMhz_) * (v.doubleValue / 100.0)) / 1000.0;
        }
    }

    // Power (RAPL Package Power in mW -> W)
    if (pdhRaplPkg_) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhRaplPkg_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS && v.doubleValue > 0.0) {
            c.current.hasPower   = true;
            c.current.powerWatts = v.doubleValue / 1000.0;
            c.powerNote = L"Hardware Energy Meter (RAPL Package)";
        }
    }

    // Temperature (ACPI Thermal Zone in Kelvin -> Celsius)
    if (pdhThermals_) {
        DWORD bufSize = 0, itemCount = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(
            static_cast<PDH_HCOUNTER>(pdhThermals_), PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
        if (st == PDH_MORE_DATA && bufSize > 0) {
            std::vector<uint8_t> buf(bufSize, 0);
            auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buf.data());
            if (PdhGetFormattedCounterArrayW(
                    static_cast<PDH_HCOUNTER>(pdhThermals_), PDH_FMT_DOUBLE, &bufSize, &itemCount, items) == ERROR_SUCCESS) {
                double maxTempC = -999.0;
                for (DWORD i = 0; i < itemCount; ++i) {
                    if (items[i].FmtValue.CStatus == ERROR_SUCCESS) {
                        double val = items[i].FmtValue.doubleValue;
                        // Windows Thermal Zone Information reports Kelvin (e.g. 308 K = 34.85 C)
                        double tc = (val > 200.0) ? (val - 273.15) : val;
                        if (tc > 0.0 && tc < 130.0) {
                            maxTempC = std::max(maxTempC, tc);
                        }
                    }
                }
                if (maxTempC > 0.0) {
                    c.current.hasTemp = true;
                    c.current.tempC   = maxTempC;
                    c.tempNote = L"ACPI Thermal Zone Sensor";
                }
            }
        }
    }

    c.current.hasUtil  = hasCpuPct;
    c.current.utilPct  = cpuPct;
    c.current.hasUtil2 = hasKernel;
    c.current.util2Pct = kernelPct;

    auto readPdhDouble = [](void* h, double& outV) -> bool {
        if (!h) return false;
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(h), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS) {
            outV = v.doubleValue;
            return true;
        }
        return false;
    };

    double userPct = 0.0, intrSec = 0.0, dpcSec = 0.0, ctxSwSec = 0.0, sysCallsSec = 0.0;
    bool hasUser  = readPdhDouble(pdhCpuUser_, userPct);
    bool hasIntr  = readPdhDouble(pdhCpuIntr_, intrSec);
    bool hasDpc   = readPdhDouble(pdhCpuDpc_,  dpcSec);
    bool hasCtxSw = readPdhDouble(pdhSysCtxSw_, ctxSwSec);
    bool hasCalls = readPdhDouble(pdhSysCalls_, sysCallsSec);
    if (hasUser) userPct = std::clamp(userPct, 0.0, 100.0);

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    GetPerformanceInfo(&pi, sizeof(pi));

    wchar_t spdBuf[48];
    if (curGhz > 0.0) swprintf_s(spdBuf, L"%.2f GHz", curGhz);
    else              swprintf_s(spdBuf, L"N/A");

    wchar_t baseBuf[48];
    if (cpuBaseMhz_ > 0) swprintf_s(baseBuf, L"%.2f GHz", static_cast<double>(cpuBaseMhz_) / 1000.0);
    else                 swprintf_s(baseBuf, L"N/A");

    c.utilSummary  = FormatPercent(cpuPct, hasCpuPct);
    c.dataSummary  = spdBuf;
    c.powerSummary = FormatPowerPlain(c.current.powerWatts, c.current.hasPower);
    c.tempSummary  = FormatTempC(c.current.tempC, c.current.hasTemp);

    c.utilTitle       = L"CPU Utilization vs Time (%)";
    c.utilSeries1Name = L"Total CPU";
    c.utilSeries2Name = L"Kernel Time";

    // Populate on-demand live metric tracks (clickable from spec sheet!)
    UpsertTrackSample(c.metricTracks, L"cpu.util",    L"CPU Utilization",      MetricUnit::Percent,     cpuPct,                              hasCpuPct);
    UpsertTrackSample(c.metricTracks, L"cpu.kernel",  L"Kernel Time",          MetricUnit::Percent,     kernelPct,                           hasKernel);
    UpsertTrackSample(c.metricTracks, L"cpu.user",    L"User Time",            MetricUnit::Percent,     userPct,                             hasUser);
    UpsertTrackSample(c.metricTracks, L"cpu.clock",   L"CPU Clock Speed",      MetricUnit::GHz,         curGhz,                              curGhz > 0.0);
    UpsertTrackSample(c.metricTracks, L"cpu.power",   L"Package Power",        MetricUnit::Watts,       c.current.powerWatts,                c.current.hasPower);
    UpsertTrackSample(c.metricTracks, L"cpu.temp",    L"CPU Temperature",      MetricUnit::TempC,       c.current.tempC,                     c.current.hasTemp);
    UpsertTrackSample(c.metricTracks, L"cpu.procs",   L"Processes",            MetricUnit::Count,       static_cast<double>(pi.ProcessCount), true);
    UpsertTrackSample(c.metricTracks, L"cpu.threads", L"Threads",              MetricUnit::Count,       static_cast<double>(pi.ThreadCount),  true);
    UpsertTrackSample(c.metricTracks, L"cpu.handles", L"Handles",              MetricUnit::Count,       static_cast<double>(pi.HandleCount),  true);
    UpsertTrackSample(c.metricTracks, L"cpu.ctxsw",   L"Context Switches / s", MetricUnit::CountPerSec, ctxSwSec,                            hasCtxSw);
    UpsertTrackSample(c.metricTracks, L"cpu.syscalls",L"System Calls / s",     MetricUnit::CountPerSec, sysCallsSec,                         hasCalls);
    UpsertTrackSample(c.metricTracks, L"cpu.intr",    L"Interrupts / s",       MetricUnit::CountPerSec, intrSec,                             hasIntr);
    UpsertTrackSample(c.metricTracks, L"cpu.dpc",     L"DPCs Queued / s",      MetricUnit::CountPerSec, dpcSec,                              hasDpc);

    c.details = {
        { L"Utilization",        c.utilSummary,                                              L"cpu.util" },
        { L"Clock Speed",        spdBuf,                                                     L"cpu.clock" },
        { L"Kernel Time",        FormatPercent(kernelPct, hasKernel),                        L"cpu.kernel" },
        { L"User Time",          FormatPercent(userPct, hasUser),                            L"cpu.user" },
        { L"Package Power",      c.powerSummary,                                             L"cpu.power" },
        { L"Temperature",        c.tempSummary,                                              L"cpu.temp" },
        { L"Processes",          std::to_wstring(pi.ProcessCount),                           L"cpu.procs" },
        { L"Threads",            std::to_wstring(pi.ThreadCount),                            L"cpu.threads" },
        { L"Handles",            std::to_wstring(pi.HandleCount),                            L"cpu.handles" },
        { L"Context Switches/s", FormatMetricValue(ctxSwSec, MetricUnit::CountPerSec, hasCtxSw), L"cpu.ctxsw" },
        { L"System Calls/s",     FormatMetricValue(sysCallsSec, MetricUnit::CountPerSec, hasCalls), L"cpu.syscalls" },
        { L"Interrupts/s",       FormatMetricValue(intrSec, MetricUnit::CountPerSec, hasIntr), L"cpu.intr" },
        { L"DPC Rate/s",         FormatMetricValue(dpcSec, MetricUnit::CountPerSec, hasDpc), L"cpu.dpc" },
        { L"Base Speed",         baseBuf,                                                    L"" },
        { L"Cores / Logical",    std::to_wstring(cpuPhysCores_) + L" / " + std::to_wstring(cpuLogProcs_), L"" },
        { L"Sockets",            std::to_wstring(cpuSockets_),                               L"" },
        { L"Architecture",       cpuArch_,                                                   L"" },
        { L"Virtualization",     cpuVirtEnabled_ ? L"Enabled" : L"Disabled",                 L"" },
        { L"L1 / L2 / L3 Cache", FormatCacheSize(cpuL1Bytes_) + L" / " + FormatCacheSize(cpuL2Bytes_) + L" / " + FormatCacheSize(cpuL3Bytes_), L"" },
        { L"Vendor",             cpuVendor_,                                                 L"" },
        { L"Driver Version",     cpuDriverVer_,                                              L"" },
        { L"Driver Date",        cpuDriverDate_,                                             L"" },
        { L"Driver Provider",    cpuDriverProv_,                                             L"" },
        { L"Up Time",            FormatUptime(nowMs),                                        L"" }
    };

    out.push_back(std::move(c));
}

// ============================================================================
// 2. GPU(s) (DXGI 1.4 Adapters + PDH GPU Engine Utilization)
// ============================================================================
void SystemMonitor::PollGpus(std::vector<SysCompInfo>& out, uint64_t nowMs) {
    // Collect GPU Engine utilization per LUID from PDH
    std::unordered_map<std::wstring, double> gpuUtilByLuid;
    std::unordered_map<std::wstring, double> gpu3dByLuid;
    std::unordered_map<std::wstring, double> gpuCopyByLuid;
    std::unordered_map<std::wstring, double> gpuVidDecByLuid;
    std::unordered_map<std::wstring, double> gpuVidEncByLuid;
    std::unordered_map<std::wstring, double> gpuComputeByLuid;

    if (pdhGpuEngine_) {
        DWORD bufSize = 0, itemCount = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(
            static_cast<PDH_HCOUNTER>(pdhGpuEngine_), PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
        if (st == PDH_MORE_DATA && bufSize > 0) {
            std::vector<uint8_t> buf(bufSize, 0);
            auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buf.data());
            if (PdhGetFormattedCounterArrayW(
                    static_cast<PDH_HCOUNTER>(pdhGpuEngine_), PDH_FMT_DOUBLE, &bufSize, &itemCount, items) == ERROR_SUCCESS) {
                for (DWORD i = 0; i < itemCount; ++i) {
                    if (items[i].FmtValue.CStatus != ERROR_SUCCESS || !items[i].szName) continue;
                    double val = items[i].FmtValue.doubleValue;
                    if (val <= 0.0) continue;

                    std::wstring inst = items[i].szName;
                    size_t pos = inst.find(L"luid_");
                    if (pos == std::wstring::npos) continue;
                    size_t physPos = inst.find(L"_phys_", pos);
                    if (physPos == std::wstring::npos) continue;
                    std::wstring luidKey = inst.substr(pos, physPos - pos);
                    std::transform(luidKey.begin(), luidKey.end(), luidKey.begin(), ::towlower);

                    if (inst.find(L"engtype_3D") != std::wstring::npos) {
                        gpu3dByLuid[luidKey] += val;
                    } else if (inst.find(L"engtype_Copy") != std::wstring::npos) {
                        gpuCopyByLuid[luidKey] += val;
                    } else if (inst.find(L"engtype_VideoDecode") != std::wstring::npos) {
                        gpuVidDecByLuid[luidKey] += val;
                    } else if (inst.find(L"engtype_VideoEncode") != std::wstring::npos) {
                        gpuVidEncByLuid[luidKey] += val;
                    } else if (inst.find(L"engtype_Compute") != std::wstring::npos ||
                               inst.find(L"engtype_Cuda") != std::wstring::npos) {
                        gpuComputeByLuid[luidKey] += val;
                    }
                    gpuUtilByLuid[luidKey] = std::max({gpuUtilByLuid[luidKey],
                                                       gpu3dByLuid[luidKey],
                                                       gpuCopyByLuid[luidKey],
                                                       gpuVidDecByLuid[luidKey],
                                                       gpuVidEncByLuid[luidKey],
                                                       gpuComputeByLuid[luidKey]});
                }
            }
        }
    }

    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory))) || !factory) {
        return;
    }

    UINT gpuDisplayIdx = 0;
    for (UINT idx = 0; ; ++idx) {
        IDXGIAdapter1* adapter1 = nullptr;
        if (factory->EnumAdapters1(idx, &adapter1) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter1) continue;

        DXGI_ADAPTER_DESC1 desc{};
        adapter1->GetDesc1(&desc);

        // Skip software WARP adapter (Microsoft Basic Render Driver)
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            adapter1->Release();
            continue;
        }

        uint64_t dedUsed = 0, dedBudget = desc.DedicatedVideoMemory;
        uint64_t shrUsed = 0, shrBudget = desc.SharedSystemMemory;

        IDXGIAdapter3* adapter3 = nullptr;
        if (SUCCEEDED(adapter1->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO locInfo{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &locInfo))) {
                dedUsed = locInfo.CurrentUsage;
            }
            DXGI_QUERY_VIDEO_MEMORY_INFO nonLocInfo{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocInfo))) {
                shrUsed = nonLocInfo.CurrentUsage;
            }
            adapter3->Release();
        }
        adapter1->Release();

        wchar_t luidKeyBuf[64];
        swprintf_s(luidKeyBuf, L"luid_0x%08lx_0x%08lx",
                   static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                   static_cast<unsigned long>(desc.AdapterLuid.LowPart));
        std::wstring luidKey = luidKeyBuf;

        double utilPct    = std::clamp(gpuUtilByLuid[luidKey],    0.0, 100.0);
        double d3dPct     = std::clamp(gpu3dByLuid[luidKey],      0.0, 100.0);
        double copyPct    = std::clamp(gpuCopyByLuid[luidKey],    0.0, 100.0);
        double vidDecPct  = std::clamp(gpuVidDecByLuid[luidKey],  0.0, 100.0);
        double vidEncPct  = std::clamp(gpuVidEncByLuid[luidKey],  0.0, 100.0);
        double computePct = std::clamp(gpuComputeByLuid[luidKey], 0.0, 100.0);

        double vramPct = (dedBudget > 0) ? std::clamp(static_cast<double>(dedUsed) * 100.0 / static_cast<double>(dedBudget), 0.0, 100.0) : 0.0;

        SysCompInfo c{};
        c.id   = L"sys:gpu:" + luidKey;
        c.name = L"GPU " + std::to_wstring(gpuDisplayIdx++) + L" - " + std::wstring(desc.Description);
        c.type = SysCompType::GPU;
        c.shortSubtitle = L"Dedicated VRAM: " + FormatBytesSize(static_cast<double>(dedBudget));
        c.current.timestampMs = nowMs;

        c.current.hasUtil  = true;
        c.current.utilPct  = utilPct;
        c.current.hasUtil2 = (dedBudget > 0);
        c.current.util2Pct = vramPct;

        c.current.hasDataFro = true;
        c.current.dataFroVal = static_cast<double>(dedUsed);
        c.current.hasDataTo  = true;
        c.current.dataToVal  = static_cast<double>(shrUsed);
        c.dataIsBytesNotRate = true;

        GpuPerfTelemetry perf = QueryGpuPerfTelemetry(desc.AdapterLuid, desc.VendorId, desc.DeviceId);

        c.current.hasPower   = perf.hasPowerW;
        c.current.powerWatts = perf.powerWatts;
        c.current.hasTemp    = perf.hasTemp;
        c.current.tempC      = perf.tempC;
        c.powerNote = perf.hasPowerW ? perf.powerSource : L"Power wattage not exposed by GPU driver";
        c.tempNote  = perf.hasTemp   ? perf.tempSource  : L"GPU thermal sensor sleeping or not exposed";

        c.utilSummary  = FormatPercent(utilPct, true);
        c.dataSummary  = FormatBytesSize(static_cast<double>(dedUsed)) + L" / " + FormatBytesSize(static_cast<double>(dedBudget));
        c.powerSummary = FormatPowerPlain(perf.powerWatts, perf.hasPowerW);
        c.tempSummary  = FormatTempC(perf.tempC, perf.hasTemp);

        c.utilTitle       = L"GPU Utilization & VRAM vs Time (%)";
        c.utilSeries1Name = L"GPU Engine %";
        c.utilSeries2Name = L"Dedicated VRAM %";
        c.dataTitle       = L"GPU Memory Usage vs Time";
        c.dataSeries1Name = L"Shared GPU Mem";
        c.dataSeries2Name = L"Dedicated VRAM";

        wchar_t pciBuf[64];
        swprintf_s(pciBuf, L"VEN_%04X&DEV_%04X", desc.VendorId, desc.DeviceId);
        std::wstring pciLower = ToLowerStr(pciBuf);

        std::wstring drvVer = L"N/A", drvDate = L"N/A", drvProv = L"N/A", pciLoc = L"N/A";
        for (const auto& drv : gpuDrivers_) {
            if (drv.matchHint.find(pciLower) != std::wstring::npos) {
                if (!drv.driverVersion.empty())  drvVer  = drv.driverVersion;
                if (!drv.driverDate.empty())     drvDate = drv.driverDate;
                if (!drv.driverProvider.empty()) drvProv = drv.driverProvider;
                if (!drv.locationInfo.empty())   pciLoc  = drv.locationInfo;
                break;
            }
        }

        double memClkMhz = static_cast<double>(perf.memFreqHz) / 1e6;
        wchar_t memClkBuf[48];
        if (perf.memFreqHz > 0) swprintf_s(memClkBuf, L"%.0f MHz", memClkMhz);
        else                    swprintf_s(memClkBuf, L"N/A");

        wchar_t subsysBuf[32], revBuf[16];
        swprintf_s(subsysBuf, L"0x%08X", desc.SubSysId);
        swprintf_s(revBuf,    L"0x%02X", desc.Revision);

        // On-demand click-to-graph tracks for EVERY GPU engine & sensor!
        UpsertTrackSample(c.metricTracks, L"gpu.3d",      L"GPU 3D Engine",        MetricUnit::Percent,   d3dPct,                       true);
        UpsertTrackSample(c.metricTracks, L"gpu.copy",    L"GPU Copy Engine",      MetricUnit::Percent,   copyPct,                      true);
        UpsertTrackSample(c.metricTracks, L"gpu.viddec",  L"Video Decode Engine",  MetricUnit::Percent,   vidDecPct,                    true);
        UpsertTrackSample(c.metricTracks, L"gpu.videnc",  L"Video Encode Engine",  MetricUnit::Percent,   vidEncPct,                    true);
        UpsertTrackSample(c.metricTracks, L"gpu.compute", L"Compute / CUDA Engine",MetricUnit::Percent,   computePct,                   true);
        UpsertTrackSample(c.metricTracks, L"gpu.vram",    L"Dedicated VRAM Used",  MetricUnit::BytesSize, static_cast<double>(dedUsed), true);
        UpsertTrackSample(c.metricTracks, L"gpu.shared",  L"Shared GPU Memory",    MetricUnit::BytesSize, static_cast<double>(shrUsed), true);
        UpsertTrackSample(c.metricTracks, L"gpu.temp",    L"GPU Temperature",      MetricUnit::TempC,     perf.tempC,                   perf.hasTemp);
        UpsertTrackSample(c.metricTracks, L"gpu.power",   L"GPU Power",            MetricUnit::Watts,     perf.powerWatts,              perf.hasPowerW);
        UpsertTrackSample(c.metricTracks, L"gpu.memclk",  L"GPU Memory Clock",     MetricUnit::MHz,       memClkMhz,                    perf.memFreqHz > 0);
        UpsertTrackSample(c.metricTracks, L"gpu.fan",     L"GPU Fan Speed (RPM)",  MetricUnit::Count,     static_cast<double>(perf.fanRpm), perf.fanRpm > 0);

        c.details = {
            { L"3D Engine",             FormatPercent(d3dPct, true),                                                                L"gpu.3d" },
            { L"Copy Engine",           FormatPercent(copyPct, true),                                                               L"gpu.copy" },
            { L"Video Decode",          FormatPercent(vidDecPct, true),                                                             L"gpu.viddec" },
            { L"Video Encode",          FormatPercent(vidEncPct, true),                                                             L"gpu.videnc" },
            { L"Compute / CUDA",        FormatPercent(computePct, true),                                                            L"gpu.compute" },
            { L"Dedicated VRAM",        FormatBytesSize(static_cast<double>(dedUsed)) + L" / " + FormatBytesSize(static_cast<double>(dedBudget)), L"gpu.vram" },
            { L"Shared GPU Memory",     FormatBytesSize(static_cast<double>(shrUsed)) + L" / " + FormatBytesSize(static_cast<double>(shrBudget)), L"gpu.shared" },
            { L"GPU Temperature",       c.tempSummary,                                                                              L"gpu.temp" },
            { L"GPU Power",             perf.hasPowerW ? c.powerSummary : (perf.hasPowerPct ? FormatPercent(perf.powerPct, true) + L" TDP" : L"N/A"), L"gpu.power" },
            { L"Memory Clock",          memClkBuf,                                                                                  L"gpu.memclk" },
            { L"Fan Speed",             perf.fanRpm > 0 ? (std::to_wstring(perf.fanRpm) + L" RPM") : L"N/A",                        L"gpu.fan" },
            { L"Driver Version",        drvVer,                                                                                     L"" },
            { L"Driver Date",           drvDate,                                                                                    L"" },
            { L"Driver Provider",       drvProv,                                                                                    L"" },
            { L"PCI Location",          pciLoc,                                                                                     L"" },
            { L"Hardware ID",           pciBuf,                                                                                     L"" },
            { L"Subsystem / Rev",       std::wstring(subsysBuf) + L" / " + revBuf,                                                  L"" },
            { L"Adapter LUID",          luidKey,                                                                                    L"" }
        };

        out.push_back(std::move(c));
    }

    factory->Release();
}

// ============================================================================
// 3. PHYSICAL DISKS (Read-Only access=0 IOCTLs + NVMe/Storage Temperature)
// ============================================================================
void SystemMonitor::PollDisks(std::vector<SysCompInfo>& out, uint64_t nowMs) {
    for (int driveIdx = 0; driveIdx < 16; ++driveIdx) {
        wchar_t path[64];
        swprintf_s(path, L"\\\\.\\PhysicalDrive%d", driveIdx);

        // Strictly read-only metadata/perf access = 0 (works without admin!)
        HANDLE hDrive = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
        if (hDrive == INVALID_HANDLE_VALUE) continue;

        // 1. Model, Firmware, Serial & Bus Type
        std::wstring model    = L"Physical Disk " + std::to_wstring(driveIdx);
        std::wstring busStr   = L"Storage";
        std::wstring fwRev    = L"N/A";
        std::wstring serialNo = L"N/A";
        bool         removable = false;
        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType  = PropertyStandardQuery;
        std::vector<uint8_t> propBuf(1024, 0);
        DWORD bytesRet = 0;
        if (DeviceIoControl(hDrive, IOCTL_STORAGE_QUERY_PROPERTY,
                            &q, sizeof(q), propBuf.data(), static_cast<DWORD>(propBuf.size()),
                            &bytesRet, nullptr)) {
            auto* desc = reinterpret_cast<PSTORAGE_DEVICE_DESCRIPTOR>(propBuf.data());
            busStr    = BusTypeToString(desc->BusType);
            removable = (desc->RemovableMedia != FALSE);
            if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < propBuf.size()) {
                std::wstring prod = AnsiToWide(reinterpret_cast<const char*>(propBuf.data() + desc->ProductIdOffset));
                if (!prod.empty()) model = prod;
            }
            if (desc->ProductRevisionOffset > 0 && desc->ProductRevisionOffset < propBuf.size()) {
                std::wstring rev = AnsiToWide(reinterpret_cast<const char*>(propBuf.data() + desc->ProductRevisionOffset));
                if (!rev.empty()) fwRev = rev;
            }
            if (desc->SerialNumberOffset > 0 && desc->SerialNumberOffset < propBuf.size()) {
                std::wstring sn = AnsiToWide(reinterpret_cast<const char*>(propBuf.data() + desc->SerialNumberOffset));
                if (!sn.empty()) serialNo = sn;
            }
        }

        // 2. Capacity & Sector Geometry
        GET_LENGTH_INFORMATION lenInfo{};
        uint64_t capBytes = 0;
        if (DeviceIoControl(hDrive, IOCTL_DISK_GET_LENGTH_INFO,
                            nullptr, 0, &lenInfo, sizeof(lenInfo), &bytesRet, nullptr)) {
            capBytes = static_cast<uint64_t>(lenInfo.Length.QuadPart);
        }
        DWORD bytesPerSector = 0;
        DISK_GEOMETRY_EX geom{};
        if (DeviceIoControl(hDrive, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                            nullptr, 0, &geom, sizeof(geom), &bytesRet, nullptr)) {
            bytesPerSector = geom.Geometry.BytesPerSector;
        }

        // 3. Live Disk Performance (Active %, Read/Write Speed, Response Time, IOPS)
        double readBps = 0.0, writeBps = 0.0, activePct = 0.0, avgRespMs = 0.0;
        double readIops = 0.0, writeIops = 0.0;
        DWORD queueDepth = 0;
        bool hasPerf = false;

        DISK_PERFORMANCE dp{};
        if (DeviceIoControl(hDrive, IOCTL_DISK_PERFORMANCE,
                            nullptr, 0, &dp, sizeof(dp), &bytesRet, nullptr)) {
            hasPerf = true;
            queueDepth = dp.QueueDepth;
            uint64_t rBytes = static_cast<uint64_t>(dp.BytesRead.QuadPart);
            uint64_t wBytes = static_cast<uint64_t>(dp.BytesWritten.QuadPart);
            uint64_t rCnt   = dp.ReadCount;
            uint64_t wCnt   = dp.WriteCount;
            int64_t  rTime  = dp.ReadTime.QuadPart;
            int64_t  wTime  = dp.WriteTime.QuadPart;
            int64_t  iTime  = dp.IdleTime.QuadPart;

            auto& prev = prevDisks_[driveIdx];
            if (prev.valid && nowMs > prev.tickMs) {
                double dt = static_cast<double>(nowMs - prev.tickMs) / 1000.0;
                if (rBytes >= prev.bytesRead)    readBps   = static_cast<double>(rBytes - prev.bytesRead) / dt;
                if (wBytes >= prev.bytesWritten) writeBps  = static_cast<double>(wBytes - prev.bytesWritten) / dt;
                if (rCnt   >= prev.readCount)    readIops  = static_cast<double>(rCnt - prev.readCount) / dt;
                if (wCnt   >= prev.writeCount)   writeIops = static_cast<double>(wCnt - prev.writeCount) / dt;

                // IdleTime is in 100ns units (1e7 ticks/sec)
                int64_t dIdle = iTime - prev.idleTime;
                double elapsed100ns = dt * 1e7;
                if (elapsed100ns > 0.0 && dIdle >= 0) {
                    double idleFrac = std::clamp(static_cast<double>(dIdle) / elapsed100ns, 0.0, 1.0);
                    activePct = (1.0 - idleFrac) * 100.0;
                }
                uint64_t totalOps = (rCnt >= prev.readCount ? rCnt - prev.readCount : 0) +
                                    (wCnt >= prev.writeCount ? wCnt - prev.writeCount : 0);
                int64_t totalIoTime100ns = std::max<int64_t>(0, (rTime - prev.readTime) + (wTime - prev.writeTime));
                if (totalOps > 0) {
                    avgRespMs = (static_cast<double>(totalIoTime100ns) / 10000.0) / static_cast<double>(totalOps);
                }
            }
            prev.bytesRead    = rBytes;
            prev.bytesWritten = wBytes;
            prev.readCount    = rCnt;
            prev.writeCount   = wCnt;
            prev.readTime     = rTime;
            prev.writeTime    = wTime;
            prev.idleTime     = iTime;
            prev.tickMs       = nowMs;
            prev.valid        = true;
        }

        // 4. Live Drive Temperature (NVMe / StorageDeviceTemperatureProperty)
        bool hasTemp = false;
        double tempC = 0.0;
        STORAGE_PROPERTY_QUERY tq{};
        tq.PropertyId = StorageDeviceTemperatureProperty;
        tq.QueryType  = PropertyStandardQuery;
        std::vector<uint8_t> tempBuf(512, 0);
        if (DeviceIoControl(hDrive, IOCTL_STORAGE_QUERY_PROPERTY,
                            &tq, sizeof(tq), tempBuf.data(), static_cast<DWORD>(tempBuf.size()),
                            &bytesRet, nullptr) &&
            bytesRet >= sizeof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR)) {
            auto* td = reinterpret_cast<PSTORAGE_TEMPERATURE_DATA_DESCRIPTOR>(tempBuf.data());
            if (td->InfoCount > 0) {
                SHORT tVal = td->TemperatureInfo[0].Temperature;
                if (tVal > 0 && tVal < 120) {
                    hasTemp = true;
                    tempC   = static_cast<double>(tVal);
                }
            }
        }

        CloseHandle(hDrive);

        SysCompInfo c{};
        c.id   = L"sys:disk:" + std::to_wstring(driveIdx);
        c.name = L"Disk " + std::to_wstring(driveIdx) + L" - " + model;
        c.type = SysCompType::Disk;
        c.shortSubtitle = busStr + (capBytes > 0 ? (L"  |  " + FormatBytesSize(static_cast<double>(capBytes))) : L"");
        c.current.timestampMs = nowMs;

        c.current.hasUtil    = hasPerf;
        c.current.utilPct    = activePct;
        c.current.hasDataTo  = hasPerf;
        c.current.dataToVal  = writeBps;
        c.current.hasDataFro = hasPerf;
        c.current.dataFroVal = readBps;
        c.dataIsBytesNotRate = false;
        c.current.hasPower   = false;
        c.current.hasTemp    = hasTemp;
        c.current.tempC      = tempC;

        c.powerNote = L"Not exposed by storage controller";
        c.tempNote  = hasTemp ? L"Live Drive SMART / NVMe Thermal Sensor" : L"Temperature sensor not exposed";

        c.utilSummary  = FormatPercent(activePct, hasPerf);
        c.dataSummary  = L"R: " + FormatBytesPerSec(readBps, hasPerf) + L"  W: " + FormatBytesPerSec(writeBps, hasPerf);
        c.powerSummary = L"N/A";
        c.tempSummary  = FormatTempC(tempC, hasTemp);

        c.utilTitle       = L"Disk Active Time vs Time (%)";
        c.utilSeries1Name = L"Active Time";
        c.dataTitle       = L"Disk Read / Write Speed vs Time";
        c.dataSeries1Name = L"Write (To)";
        c.dataSeries2Name = L"Read (Fro)";

        wchar_t respBuf[32], rIopsBuf[32], wIopsBuf[32];
        swprintf_s(respBuf,  L"%.2f ms", avgRespMs);
        swprintf_s(rIopsBuf, L"%.0f /s", readIops);
        swprintf_s(wIopsBuf, L"%.0f /s", writeIops);

        std::wstring drvVer = L"N/A", drvDate = L"N/A", drvProv = L"N/A";
        std::wstring modelLower = ToLowerStr(model);
        for (const auto& drv : diskDrivers_) {
            if (!modelLower.empty() && drv.matchHint.find(modelLower.substr(0, std::min<size_t>(10, modelLower.size()))) != std::wstring::npos) {
                if (!drv.driverVersion.empty())  drvVer  = drv.driverVersion;
                if (!drv.driverDate.empty())     drvDate = drv.driverDate;
                if (!drv.driverProvider.empty()) drvProv = drv.driverProvider;
                break;
            }
        }
        if (drvVer == L"N/A" && driveIdx < static_cast<int>(diskDrivers_.size())) {
            const auto& drv = diskDrivers_[static_cast<size_t>(driveIdx)];
            if (!drv.driverVersion.empty())  drvVer  = drv.driverVersion;
            if (!drv.driverDate.empty())     drvDate = drv.driverDate;
            if (!drv.driverProvider.empty()) drvProv = drv.driverProvider;
        }

        UpsertTrackSample(c.metricTracks, L"disk.active", L"Disk Active Time",  MetricUnit::Percent,      activePct,                    hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.read",   L"Disk Read Speed",   MetricUnit::BytesPerSec,  readBps,                      hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.write",  L"Disk Write Speed",  MetricUnit::BytesPerSec,  writeBps,                     hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.resp",   L"Avg Response Time", MetricUnit::Milliseconds, avgRespMs,                    hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.riops",  L"Read IOPS",         MetricUnit::CountPerSec,  readIops,                     hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.wiops",  L"Write IOPS",        MetricUnit::CountPerSec,  writeIops,                    hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.queue",  L"Queue Depth",       MetricUnit::Count,        static_cast<double>(queueDepth), hasPerf);
        UpsertTrackSample(c.metricTracks, L"disk.temp",   L"Drive Temperature", MetricUnit::TempC,        tempC,                        hasTemp);

        c.details = {
            { L"Active Time",       c.utilSummary,                                               L"disk.active" },
            { L"Read Speed",        FormatBytesPerSec(readBps, hasPerf),                         L"disk.read" },
            { L"Write Speed",       FormatBytesPerSec(writeBps, hasPerf),                        L"disk.write" },
            { L"Avg Response Time", respBuf,                                                     L"disk.resp" },
            { L"Read IOPS",         rIopsBuf,                                                    L"disk.riops" },
            { L"Write IOPS",        wIopsBuf,                                                    L"disk.wiops" },
            { L"Queue Depth",       std::to_wstring(queueDepth),                                 L"disk.queue" },
            { L"Temperature",       c.tempSummary,                                               L"disk.temp" },
            { L"Capacity",          capBytes > 0 ? FormatBytesSize(static_cast<double>(capBytes)) : L"N/A", L"" },
            { L"Bus Type",          busStr,                                                      L"" },
            { L"Firmware Revision", fwRev,                                                       L"" },
            { L"Serial Number",     serialNo,                                                    L"" },
            { L"Sector Size",       bytesPerSector > 0 ? (std::to_wstring(bytesPerSector) + L" B") : L"N/A", L"" },
            { L"Removable",         removable ? L"Yes" : L"No",                                  L"" },
            { L"Driver Version",    drvVer,                                                      L"" },
            { L"Driver Date",       drvDate,                                                     L"" },
            { L"Driver Provider",   drvProv,                                                     L"" }
        };

        out.push_back(std::move(c));
    }
}

// ============================================================================
// 4. MEMORY (RAM)
// ============================================================================
void SystemMonitor::PollMemory(std::vector<SysCompInfo>& out, uint64_t nowMs) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    GetPerformanceInfo(&pi, sizeof(pi));

    double pageBytes   = static_cast<double>(pi.PageSize > 0 ? pi.PageSize : 4096);
    double totalPhys   = static_cast<double>(ms.ullTotalPhys);
    double availPhys   = static_cast<double>(ms.ullAvailPhys);
    double inUsePhys   = std::max(0.0, totalPhys - availPhys);
    double commitTotal = static_cast<double>(pi.CommitTotal) * pageBytes;
    double commitLimit = static_cast<double>(pi.CommitLimit) * pageBytes;
    double cachedBytes = static_cast<double>(pi.SystemCache) * pageBytes;
    double pagedPool   = static_cast<double>(pi.KernelPaged) * pageBytes;
    double nonPaged    = static_cast<double>(pi.KernelNonpaged) * pageBytes;
    double memPct      = (totalPhys > 0.0) ? std::clamp(inUsePhys * 100.0 / totalPhys, 0.0, 100.0) : 0.0;
    double commitPct   = (commitLimit > 0.0) ? std::clamp(commitTotal * 100.0 / commitLimit, 0.0, 100.0) : 0.0;

    SysCompInfo c{};
    c.id   = L"sys:mem";
    c.name = L"System Memory (RAM)";
    c.type = SysCompType::Memory;
    double installedBytes = (physInstalledKb_ > 0) ? (static_cast<double>(physInstalledKb_) * 1024.0) : totalPhys;
    c.shortSubtitle = FormatBytesSize(installedBytes) + L" Installed";
    c.current.timestampMs = nowMs;

    c.current.hasUtil    = true;
    c.current.utilPct    = memPct;
    c.current.hasUtil2   = true;
    c.current.util2Pct   = commitPct;
    c.current.hasDataFro = true;
    c.current.dataFroVal = inUsePhys;
    c.current.hasDataTo  = true;
    c.current.dataToVal  = commitTotal;
    c.dataIsBytesNotRate = true;
    c.current.hasPower   = false;
    c.current.hasTemp    = false;

    c.powerNote = L"Not exposed by standard Windows APIs";
    c.tempNote  = L"Not exposed by standard Windows APIs";

    c.utilSummary  = FormatPercent(memPct, true);
    c.dataSummary  = FormatBytesSize(inUsePhys) + L" / " + FormatBytesSize(totalPhys);
    c.powerSummary = L"N/A";
    c.tempSummary  = L"N/A";

    c.utilTitle       = L"Memory & Commit Utilization vs Time (%)";
    c.utilSeries1Name = L"Physical RAM %";
    c.utilSeries2Name = L"Committed %";
    c.dataTitle       = L"Memory Usage vs Time";
    c.dataSeries1Name = L"Committed";
    c.dataSeries2Name = L"In Use";

    double pageFaults = 0.0, hardFaults = 0.0;
    bool hasPF = false, hasHF = false;
    if (pdhMemFaults_) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhMemFaults_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS) { pageFaults = v.doubleValue; hasPF = true; }
    }
    if (pdhMemHardF_) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(pdhMemHardF_), PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            v.CStatus == ERROR_SUCCESS) { hardFaults = v.doubleValue; hasHF = true; }
    }

    double hwReserved = std::max(0.0, installedBytes - totalPhys);

    UpsertTrackSample(c.metricTracks, L"mem.load",     L"Physical RAM Load %", MetricUnit::Percent,     memPct,      true);
    UpsertTrackSample(c.metricTracks, L"mem.inuse",    L"Memory In Use",       MetricUnit::BytesSize,   inUsePhys,   true);
    UpsertTrackSample(c.metricTracks, L"mem.avail",    L"Available Memory",    MetricUnit::BytesSize,   availPhys,   true);
    UpsertTrackSample(c.metricTracks, L"mem.commit",   L"Committed Memory",    MetricUnit::BytesSize,   commitTotal, true);
    UpsertTrackSample(c.metricTracks, L"mem.cached",   L"Cached Memory",       MetricUnit::BytesSize,   cachedBytes, true);
    UpsertTrackSample(c.metricTracks, L"mem.paged",    L"Paged Pool",          MetricUnit::BytesSize,   pagedPool,   true);
    UpsertTrackSample(c.metricTracks, L"mem.nonpaged", L"Non-Paged Pool",      MetricUnit::BytesSize,   nonPaged,    true);
    UpsertTrackSample(c.metricTracks, L"mem.pfaults",  L"Page Faults / s",     MetricUnit::CountPerSec, pageFaults,  hasPF);
    UpsertTrackSample(c.metricTracks, L"mem.hfaults",  L"Hard Faults / s",     MetricUnit::CountPerSec, hardFaults,  hasHF);

    c.shortSubtitle = FormatBytesSize(installedBytes) +
                      (ramType_ != L"N/A" ? (L" " + ramType_) : L"") +
                      (ramSpeed_ != L"N/A" ? (L" @ " + ramSpeed_) : L"");

    c.details = {
        { L"In Use",            FormatBytesSize(inUsePhys) + L" (" + FormatPercent(memPct, true) + L")", L"mem.inuse" },
        { L"Available",         FormatBytesSize(availPhys),                                              L"mem.avail" },
        { L"Committed",         FormatBytesSize(commitTotal) + L" / " + FormatBytesSize(commitLimit),    L"mem.commit" },
        { L"Cached",            FormatBytesSize(cachedBytes),                                            L"mem.cached" },
        { L"Paged Pool",        FormatBytesSize(pagedPool),                                              L"mem.paged" },
        { L"Non-Paged Pool",    FormatBytesSize(nonPaged),                                               L"mem.nonpaged" },
        { L"Page Faults/s",     FormatMetricValue(pageFaults, MetricUnit::CountPerSec, hasPF),           L"mem.pfaults" },
        { L"Hard Faults/s",     FormatMetricValue(hardFaults, MetricUnit::CountPerSec, hasHF),           L"mem.hfaults" },
        { L"Memory Type",       ramType_,                                                                L"" },
        { L"Memory Speed",      ramSpeed_,                                                               L"" },
        { L"Form Factor",       ramFormFactor_,                                                          L"" },
        { L"Slots Used",        ramSlotsUsed_,                                                           L"" },
        { L"Manufacturer",      ramManufacturer_,                                                        L"" },
        { L"Installed RAM",     FormatBytesSize(installedBytes),                                         L"" },
        { L"Hardware Reserved", FormatBytesSize(hwReserved),                                             L"" },
        { L"Page Size",         std::to_wstring(static_cast<uint64_t>(pageBytes)) + L" B",               L"" }
    };

    out.push_back(std::move(c));
}

} // namespace porttool

