#include "device.h"
#include "wintypes.h"

#include <algorithm>
#include <cstring>
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "advapi32.lib")


const wchar_t* const kPciEnum = L"SYSTEM\\CurrentControlSet\\Enum\\PCI";
const wchar_t* const kMsiSub =
    L"Device Parameters\\Interrupt Management\\MessageSignaledInterruptProperties";
const wchar_t* const kAffinitySub =
    L"Device Parameters\\Interrupt Management\\Affinity Policy";

constexpr DWORD kIrqDesMinSize = 16;
constexpr size_t kIrqAllocNumOff = 12;

static std::wstring readString(HKEY key, const wchar_t* name)
{
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS)
        return {};
    if ((type != REG_SZ && type != REG_EXPAND_SZ) || size == 0)
        return {};
    std::wstring out(size / sizeof(wchar_t) + 1, L'\0');
    DWORD sz = size;
    if (RegQueryValueExW(key, name, nullptr, &type,
        reinterpret_cast<LPBYTE>(out.data()), &sz) != ERROR_SUCCESS)
        return {};
    out.resize(wcslen(out.c_str()));
    return out;
}

static DWORD readDword(HKEY key, const wchar_t* name, DWORD fallback = 0)
{
    DWORD v = 0, sz = sizeof(v), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type,
        reinterpret_cast<LPBYTE>(&v), &sz) != ERROR_SUCCESS)
        return fallback;
    return type == REG_DWORD ? v : fallback;
}

static std::vector<std::wstring> subkeyNames(HKEY key)
{
    std::vector<std::wstring> out;
    for (DWORD i = 0;; ++i) {
        wchar_t name[512] = {};
        DWORD len = DWORD(std::size(name));
        const LSTATUS s = RegEnumKeyExW(key, i, name, &len,
            nullptr, nullptr, nullptr, nullptr);
        if (s == ERROR_NO_MORE_ITEMS) break;
        if (s != ERROR_SUCCESS) continue;
        out.emplace_back(name, len);
    }
    return out;
}

static bool devicePresent(const std::wstring& instancePath)
{
    DEVINST inst = 0;
    return CM_Locate_DevNodeW(&inst,
        const_cast<DEVINSTID_W>(instancePath.c_str()),
        CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
}

static bool irqFromLogConf(LOG_CONF conf, std::int64_t& out)
{
    RES_DES res = 0;
    RESOURCEID resId = 0;
    if (CM_Get_Next_Res_Des(&res, conf, ResType_IRQ, &resId, 0) != CR_SUCCESS)
        return false;

    bool found = false;
    ULONG size = 0;
    if (CM_Get_Res_Des_Data_Size(&size, res, 0) == CR_SUCCESS
        && size >= kIrqDesMinSize) {
        std::vector<BYTE> buf(size);
        if (CM_Get_Res_Des_Data(res, buf.data(), size, 0) == CR_SUCCESS) {
            std::int32_t alloc = 0;
            std::memcpy(&alloc, buf.data() + kIrqAllocNumOff, sizeof(alloc));
            out = alloc;
            found = true;
        }
    }
    CM_Free_Res_Des_Handle(res);
    return found;
}

static bool readIrq(const std::wstring& instancePath, std::int64_t& out)
{
    DEVINST inst = 0;
    if (CM_Locate_DevNodeW(&inst,
        const_cast<DEVINSTID_W>(instancePath.c_str()),
        CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return false;

    for (ULONG type : { ULONG(ALLOC_LOG_CONF), ULONG(BOOT_LOG_CONF) }) {
        LOG_CONF conf = 0;
        if (CM_Get_First_Log_Conf(&conf, inst, type) != CR_SUCCESS)
            continue;
        const bool ok = irqFromLogConf(conf, out);
        CM_Free_Log_Conf_Handle(conf);
        if (ok) return true;
    }
    return false;
}

std::wstring DeviceError::systemMessage() const
{
    if (code == ERROR_SUCCESS) return {};
    LPWSTR buf = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
        | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring out = (n && buf) ? std::wstring(buf, n) : std::wstring();
    if (buf) LocalFree(buf);
    while (!out.empty() && (out.back() == L'\r' || out.back() == L'\n'))
        out.pop_back();
    return out;
}

std::wstring DeviceError::describe() const
{
    std::wstring out = operation + L" failed (" + std::to_wstring(code)
        + L": " + systemMessage() + L")";
    if (!context.empty()) out += L" [" + context + L"]";
    return out;
}

DeviceError makeError(DWORD code, std::wstring operation, std::wstring context)
{
    DeviceError e;
    e.code = code;
    e.operation = std::move(operation);
    e.context = std::move(context);
    return e;
}

const wchar_t* priorityLabel(Priority p)
{
    switch (p) {
    case Priority::Low:    return L"Low";
    case Priority::Normal: return L"Normal";
    case Priority::High:   return L"High";
    case Priority::Undefined: break;
    }
    return L"Undefined";
}

std::wstring PciDevice::irqText() const
{
    if (!irqKnown) return L"-";
    wchar_t buf[64] = {};
    swprintf_s(buf, L"0x%08X (%lld)",
        static_cast<unsigned>(static_cast<std::int32_t>(irq)),
        static_cast<long long>(irq));
    return buf;
}

const wchar_t* PciDevice::modeText() const
{
    if (!irqKnown) return L"-";
    return irq < 0 ? L"MSI" : L"Line";
}

std::vector<PciDevice> enumerateDevices()
{
    std::vector<PciDevice> out;

    HKEY pci = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPciEnum, 0,
        KEY_READ | KEY_ENUMERATE_SUB_KEYS, &pci) != ERROR_SUCCESS)
        return out;

    for (const std::wstring& deviceId : subkeyNames(pci)) {
        HKEY devKey = nullptr;
        if (RegOpenKeyExW(pci, deviceId.c_str(), 0,
            KEY_READ | KEY_ENUMERATE_SUB_KEYS, &devKey) != ERROR_SUCCESS)
            continue;

        for (const std::wstring& instanceId : subkeyNames(devKey)) {
            HKEY inst = nullptr;
            if (RegOpenKeyExW(devKey, instanceId.c_str(), 0, KEY_READ, &inst)
                != ERROR_SUCCESS)
                continue;

            PciDevice d;
            d.deviceId = deviceId;
            d.instancePath = L"PCI\\" + deviceId + L"\\" + instanceId;

            d.name = readString(inst, L"FriendlyName");
            if (d.name.empty()) d.name = readString(inst, L"DeviceDesc");

            if (const size_t semi = d.name.rfind(L';'); semi != std::wstring::npos)
                d.name = d.name.substr(semi + 1);
            if (d.name.empty()) d.name = deviceId;

            d.deviceClass = readString(inst, L"Class");
            d.location = readString(inst, L"LocationInformation");
            d.present = devicePresent(d.instancePath);
            d.irqKnown = readIrq(d.instancePath, d.irq);

            HKEY msiKey = nullptr;
            if (RegOpenKeyExW(inst, kMsiSub, 0, KEY_READ, &msiKey) == ERROR_SUCCESS) {
                d.hasMsiKey = true;
                d.msiSupported = readDword(msiKey, L"MSISupported") != 0;
                d.messageLimit = int(readDword(msiKey, L"MessageNumberLimit"));
                RegCloseKey(msiKey);
            }
            d.origMsiSupported = d.msiSupported;
            d.origMessageLimit = d.messageLimit;

            HKEY affKey = nullptr;
            if (RegOpenKeyExW(inst, kAffinitySub, 0, KEY_READ, &affKey)
                == ERROR_SUCCESS) {
                const DWORD p = readDword(affKey, L"DevicePriority");
                if (p <= 3) d.priority = static_cast<Priority>(p);
                RegCloseKey(affKey);
            }
            d.origPriority = d.priority;

            RegCloseKey(inst);
            out.push_back(std::move(d));
        }
        RegCloseKey(devKey);
    }
    RegCloseKey(pci);

    std::sort(out.begin(), out.end(),
        [](const PciDevice& a, const PciDevice& b) {
            if (a.present != b.present) return a.present;
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        });
    return out;
}

DeviceResult<int> applyChanges(const std::vector<PciDevice>& devices)
{
    int written = 0;

    for (const PciDevice& d : devices) {
        if (!d.dirty())
            continue;

        const std::wstring instPath = std::wstring(kPciEnum) + L"\\"
            + d.instancePath.substr(4);

        if (d.msiSupported != d.origMsiSupported
            || d.messageLimit != d.origMessageLimit) {
            HKEY key = nullptr;
            DWORD disp = 0;
            const std::wstring full = instPath + L"\\" + kMsiSub;
            LSTATUS st = RegCreateKeyExW(HKEY_LOCAL_MACHINE, full.c_str(), 0,
                nullptr, REG_OPTION_NON_VOLATILE,
                KEY_SET_VALUE, nullptr, &key, &disp);
            if (st != ERROR_SUCCESS)
                return errResult(DWORD(st), L"RegCreateKeyExW", d.name);

            const DWORD supported = d.msiSupported ? 1u : 0u;
            st = RegSetValueExW(key, L"MSISupported", 0, REG_DWORD,
                reinterpret_cast<const BYTE*>(&supported),
                sizeof(supported));
            if (st != ERROR_SUCCESS) {
                RegCloseKey(key);
                return errResult(DWORD(st), L"RegSetValueExW(MSISupported)", d.name);
            }

            if (d.messageLimit > 0) {
                const DWORD limit = DWORD(d.messageLimit);
                st = RegSetValueExW(key, L"MessageNumberLimit", 0, REG_DWORD,
                    reinterpret_cast<const BYTE*>(&limit),
                    sizeof(limit));
                if (st != ERROR_SUCCESS) {
                    RegCloseKey(key);
                    return errResult(DWORD(st), L"RegSetValueExW(MessageNumberLimit)",
                        d.name);
                }
            }
            else if (d.origMessageLimit > 0) {
                RegDeleteValueW(key, L"MessageNumberLimit");
            }
            RegCloseKey(key);
        }

        if (d.priority != d.origPriority) {
            HKEY key = nullptr;
            DWORD disp = 0;
            const std::wstring full = instPath + L"\\" + kAffinitySub;
            LSTATUS st = RegCreateKeyExW(HKEY_LOCAL_MACHINE, full.c_str(), 0,
                nullptr, REG_OPTION_NON_VOLATILE,
                KEY_SET_VALUE, nullptr, &key, &disp);
            if (st != ERROR_SUCCESS)
                return errResult(DWORD(st), L"RegCreateKeyExW", d.name);

            if (d.priority == Priority::Undefined) {
                RegDeleteValueW(key, L"DevicePriority");
            }
            else {
                const DWORD p = DWORD(d.priority);
                st = RegSetValueExW(key, L"DevicePriority", 0, REG_DWORD,
                    reinterpret_cast<const BYTE*>(&p), sizeof(p));
                if (st != ERROR_SUCCESS) {
                    RegCloseKey(key);
                    return errResult(DWORD(st), L"RegSetValueExW(DevicePriority)",
                        d.name);
                }
            }
            RegCloseKey(key);
        }

        ++written;
    }
    return written;
}
