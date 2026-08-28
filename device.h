#pragma once

#include "expected.h"
#include "wintypes.h"

#include <cstdint>
#include <string>
#include <vector>

struct DeviceError {
    DWORD       code = ERROR_SUCCESS;
    std::wstring operation;
    std::wstring context;

    std::wstring systemMessage() const;
    std::wstring describe() const;

    bool isAccessDenied() const { return code == ERROR_ACCESS_DENIED; }
};

DeviceError makeError(DWORD code, std::wstring operation, std::wstring context = {});

inline Unexpected<DeviceError> errResult(DWORD code, std::wstring operation,
    std::wstring context = {}) {
    return Unexpected<DeviceError>{makeError(code, std::move(operation),
        std::move(context))};
}

template <typename T> using DeviceResult = Expected<T, DeviceError>;

enum class Priority : int {
    Undefined = 0,
    Low = 1,
    Normal = 2,
    High = 3,
};

const wchar_t* priorityLabel(Priority p);

struct PciDevice {
    std::wstring deviceId;
    std::wstring instancePath;
    std::wstring name;
    std::wstring deviceClass;
    std::wstring location;

    bool     present = false;

    std::int64_t irq = 0;
    bool         irqKnown = false;

    bool hasMsiKey = false;
    bool msiSupported = false;
    bool origMsiSupported = false;

    int  messageLimit = 0;
    int  origMessageLimit = 0;

    Priority priority = Priority::Undefined;
    Priority origPriority = Priority::Undefined;

    bool dirty() const {
        return msiSupported != origMsiSupported
            || messageLimit != origMessageLimit
            || priority != origPriority;
    }

    std::wstring irqText() const;
    const wchar_t* modeText() const;
};

std::vector<PciDevice> enumerateDevices();

DeviceResult<int> applyChanges(const std::vector<PciDevice>& devices);
