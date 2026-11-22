#pragma once

#include <cstdint>

namespace IpcUtils {

constexpr uint32_t kProtocolVersion = 1;

enum class Target : uint32_t {
    Window = 1,
    Process = 2
};
enum class Operation : uint32_t {
    Hide = 1,
    Unhide = 2
};

// This structure is copied into the target process and read back after the remote thread exits.
// Keep its layout independent of pointer size so the same request works in x86 and x64 targets.
struct OperationParams {
    uint32_t version;
    Target target;
    Operation operation;
    uint32_t hideTaskbarIcon;
    uint32_t processId;
    uint32_t succeeded;
    uint32_t failed;
    uint32_t errorCode;
    uint64_t windowHandle;
};

static_assert(sizeof(OperationParams) == 40, "Unexpected IPC structure layout");

}  // namespace IpcUtils
