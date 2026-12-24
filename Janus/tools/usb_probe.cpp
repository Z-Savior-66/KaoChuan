// Read-only USB hub IOCTL probe. No windows, input injection or device changes.
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <usbiodef.h>
#include <usbioctl.h>
#include <setupapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <algorithm>
#include <vector>

static std::vector<unsigned char> descriptor(HANDLE hub, ULONG port, unsigned type,
                                           unsigned index, unsigned lang, unsigned length)
{
    std::vector<unsigned char> bytes(offsetof(USB_DESCRIPTOR_REQUEST, Data) + length);
    auto request = reinterpret_cast<USB_DESCRIPTOR_REQUEST*>(bytes.data());
    request->ConnectionIndex = port;
    request->SetupPacket.bmRequest = 0x80;
    request->SetupPacket.bRequest = 6;
    request->SetupPacket.wValue = static_cast<USHORT>((type << 8) | index);
    request->SetupPacket.wIndex = static_cast<USHORT>(lang);
    request->SetupPacket.wLength = static_cast<USHORT>(length);
    DWORD used = 0;
    if (!DeviceIoControl(hub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION,
                         request, static_cast<DWORD>(bytes.size()), request,
                         static_cast<DWORD>(bytes.size()), &used, nullptr) ||
        used < offsetof(USB_DESCRIPTOR_REQUEST, Data)) return {};
    const size_t count = std::min<size_t>(length, used - offsetof(USB_DESCRIPTOR_REQUEST, Data));
    return {request->Data, request->Data + count};
}

static void print_hex(const std::vector<unsigned char>& bytes)
{
    for (auto byte : bytes) std::printf("%02x", byte);
}

int main(int argc, char** argv)
{
    unsigned vid = 0x1189, pid = 0x8890;
    if (argc != 1 && argc != 3) {
        std::fprintf(stderr, "usage: janus_usb_probe [hex_vid hex_pid]\n"); return 2;
    }
    if (argc == 3) {
        char *vidEnd = nullptr, *pidEnd = nullptr;
        const auto parsedVid = std::strtoul(argv[1], &vidEnd, 16);
        const auto parsedPid = std::strtoul(argv[2], &pidEnd, 16);
        if (!*argv[1] || !*argv[2] || *vidEnd || *pidEnd || parsedVid > 65535 || parsedPid > 65535) return 2;
        vid = static_cast<unsigned>(parsedVid); pid = static_cast<unsigned>(parsedPid);
    }
    HDEVINFO list = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_HUB, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE) return 2;
    bool found = false;
    std::puts("[");
    for (DWORD i = 0;; ++i) {
        SP_DEVICE_INTERFACE_DATA iface{sizeof(iface)};
        if (!SetupDiEnumDeviceInterfaces(list, nullptr, &GUID_DEVINTERFACE_USB_HUB, i, &iface)) break;
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(list, &iface, nullptr, 0, &size, nullptr);
        std::vector<unsigned char> detailBytes(size);
        auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBytes.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(list, &iface, detail, size, nullptr, nullptr)) continue;
        HANDLE hub = CreateFileW(detail->DevicePath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (hub == INVALID_HANDLE_VALUE) continue;
        USB_NODE_INFORMATION info{};
        info.NodeType = UsbHub;
        DWORD used = 0;
        if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, &info, sizeof(info),
                             &info, sizeof(info), &used, nullptr)) {
            CloseHandle(hub); continue;
        }
        for (ULONG port = 1; port <= info.u.HubInformation.HubDescriptor.bNumberOfPorts; ++port) {
            std::vector<unsigned char> bytes(sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 32 * sizeof(USB_PIPE_INFO));
            auto connection = reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(bytes.data());
            connection->ConnectionIndex = port;
            if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, connection,
                                  static_cast<DWORD>(bytes.size()), connection,
                                  static_cast<DWORD>(bytes.size()), &used, nullptr)) continue;
            if (connection->ConnectionStatus != DeviceConnected) continue;
            const auto& desc = connection->DeviceDescriptor;
            // Default retains the legacy acceptance identities. Explicit IDs
            // also let this read-only probe observe an active hardware clone.
            if (!(desc.idVendor == vid && desc.idProduct == pid) &&
                !(argc == 1 && desc.idVendor == 0x1189 && desc.idProduct == 0x8891)) continue;
            if (found) std::puts(",");
            found = true;
            std::printf("{\"vid\":%u,\"pid\":%u,\"speed\":%u,\"address\":%u,\"port\":%lu,\"pipes\":[",
                        desc.idVendor, desc.idProduct, connection->Speed,
                        connection->DeviceAddress, port);
            for (ULONG pipe = 0; pipe < connection->NumberOfOpenPipes && pipe < 32; ++pipe) {
                const auto& endpoint = connection->PipeList[pipe].EndpointDescriptor;
                if (pipe) std::putchar(',');
                std::printf("{\"endpoint\":%u,\"type\":%u,\"max_packet\":%u,\"interval\":%u}",
                            endpoint.bEndpointAddress, endpoint.bmAttributes,
                            endpoint.wMaxPacketSize, endpoint.bInterval);
            }
            std::printf("],\"device_hex\":\"");
            const auto* deviceBytes = reinterpret_cast<const unsigned char*>(&desc);
            print_hex({deviceBytes, deviceBytes + sizeof(desc)});
            std::printf("\",\"configuration_hex\":\"");
            auto cfg = descriptor(hub, port, 2, 0, 0, 9);
            if (cfg.size() >= 9 && cfg[1] == 2) {
                const unsigned total = cfg[2] | (cfg[3] << 8);
                if (total >= 9 && total <= 4096) cfg = descriptor(hub, port, 2, 0, 0, total);
            }
            print_hex(cfg);
            std::printf("\",\"strings\":[");
            const auto langs = descriptor(hub, port, 3, 0, 0, 255);
            const unsigned lang = langs.size() >= 4 ? langs[2] | (langs[3] << 8) : 0x0409;
            bool firstString = true;
            for (unsigned index : {0u, unsigned(desc.iManufacturer), unsigned(desc.iProduct), unsigned(desc.iSerialNumber)}) {
                if (!firstString) std::putchar(',');
                firstString = false;
                std::printf("{\"index\":%u,\"language\":%u,\"hex\":\"", index, index ? lang : 0);
                print_hex(index ? descriptor(hub, port, 3, index, lang, 255) : langs);
                std::printf("\"}");
            }
            std::printf("]}");
        }
        CloseHandle(hub);
    }
    SetupDiDestroyDeviceInfoList(list);
    std::puts("\n]");
    return found ? 0 : 1;
}
