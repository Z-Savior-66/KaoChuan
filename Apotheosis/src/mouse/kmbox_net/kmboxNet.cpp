#include <time.h>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>

#include "kmbox_net/kmboxNet.h"
#include "kmbox_net/HidTable.h"

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#define monitor_ok    2
#define monitor_exit  0
SOCKET sockClientfd = 0;
SOCKET sockMonitorfd = 0;
client_tx tx;
client_tx rx;
SOCKADDR_IN addrSrv;
soft_mouse_t    softmouse;
soft_keyboard_t softkeyboard;
static std::atomic<int> monitor_run{0};
static HANDLE monitor_thread_handle = nullptr;
static std::mutex monitor_state_mutex;
static bool monitor_has_report = false;
static void stopMonitor();
static int mask_keyboard_mouse_flag = 0;
static bool client_winsock_started = false;
static int last_socket_error = 0;
static std::atomic<long long> last_cmd_rx_ms{-1};
static std::atomic<long long> last_monitor_rx_ms{-1};
static std::atomic<unsigned long long> fast_tx_since_rx{0};

#pragma pack(1)
typedef struct {
	unsigned char report_id;
	unsigned char buttons;
	short x;
	short y;
	short wheel;
}standard_mouse_report_t;

typedef struct {
	unsigned char report_id;
	unsigned char buttons;
	unsigned char data[10];
} standard_keyboard_report_t;
#pragma pack()

standard_mouse_report_t     hw_mouse;
standard_keyboard_report_t  hw_keyboard;

namespace {

constexpr int kControlTimeoutMs = 200;
constexpr int kSocketBufBytes = 256 * 1024;
constexpr size_t kMaxKeyboardKeys = 6; // Five Box NetForwarder drops >6 keys.

long long monotonicMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool socketValid(SOCKET s)
{
	return s != 0 && s != INVALID_SOCKET;
}

void disableUdpConnReset(SOCKET s)
{
	if (!socketValid(s)) return;
	BOOL behavior = FALSE;
	DWORD bytes = 0;
	WSAIoctl(s, SIO_UDP_CONNRESET, &behavior, sizeof(behavior),
	         nullptr, 0, &bytes, nullptr, nullptr);
}

void configureUdpSocket(SOCKET s, int rcvTimeoutMs, bool setSendBuf)
{
	if (!socketValid(s)) return;
	disableUdpConnReset(s);
	int rcvBuf = kSocketBufBytes;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf), sizeof(rcvBuf));
	if (setSendBuf) {
		int sndBuf = kSocketBufBytes;
		setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndBuf), sizeof(sndBuf));
	}
	if (rcvTimeoutMs > 0) {
		DWORD timeout = static_cast<DWORD>(rcvTimeoutMs);
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
	}
}

bool fromExpectedServer(const sockaddr_in& peer)
{
	return peer.sin_addr.s_addr == addrSrv.sin_addr.s_addr &&
	       peer.sin_port == addrSrv.sin_port;
}

void recordAckLiveness(const cmd_head_t& head)
{
	if (head.mac == tx.head.mac) {
		last_cmd_rx_ms.store(monotonicMs(), std::memory_order_release);
		fast_tx_since_rx.store(0, std::memory_order_release);
	}
}

void drainAndRecordAcks(SOCKET s)
{
	if (!socketValid(s)) return;
	for (int i = 0; i < 128; ++i) {
		u_long avail = 0;
		if (ioctlsocket(s, FIONREAD, &avail) != 0 || avail == 0)
			break;
		char buf[1024];
		sockaddr_in peer{};
		int peerLen = sizeof(peer);
		const int n = recvfrom(s, buf, sizeof(buf), 0,
		                       reinterpret_cast<sockaddr*>(&peer), &peerLen);
		if (n == SOCKET_ERROR) {
			const int wsa = WSAGetLastError();
			if (wsa == WSAECONNRESET || wsa == WSAEMSGSIZE)
				continue;
			break;
		}
		if (n >= static_cast<int>(sizeof(cmd_head_t)) && fromExpectedServer(peer)) {
			cmd_head_t hdr{};
			std::memcpy(&hdr, buf, sizeof(hdr));
			recordAckLiveness(hdr);
		}
	}
}

int waitMatchingAck(SOCKET s, int timeoutMs)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	for (;;) {
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline)
			return err_net_rx_timeout;
		const auto remainUs = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now).count();
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(s, &rfds);
		timeval tv{};
		tv.tv_sec = static_cast<long>(remainUs / 1000000);
		tv.tv_usec = static_cast<long>(remainUs % 1000000);
		const int ready = select(0, &rfds, nullptr, nullptr, &tv);
		if (ready == 0)
			return err_net_rx_timeout;
		if (ready == SOCKET_ERROR) {
			const int wsa = WSAGetLastError();
			if (wsa == WSAECONNRESET || wsa == WSAEMSGSIZE || wsa == WSAEINTR)
				continue;
			last_socket_error = wsa;
			return err_net_rx_timeout;
		}
		sockaddr_in peer{};
		int peerLen = sizeof(peer);
		const int n = recvfrom(s, reinterpret_cast<char*>(&rx), sizeof(rx), 0,
		                       reinterpret_cast<sockaddr*>(&peer), &peerLen);
		if (n == SOCKET_ERROR) {
			const int wsa = WSAGetLastError();
			if (wsa == WSAECONNRESET || wsa == WSAEMSGSIZE || wsa == WSAEWOULDBLOCK)
				continue;
			if (wsa == WSAETIMEDOUT)
				return err_net_rx_timeout;
			last_socket_error = wsa;
			return err_net_rx_timeout;
		}
		if (n < static_cast<int>(sizeof(cmd_head_t)) || !fromExpectedServer(peer))
			continue;
		recordAckLiveness(rx.head);
		if (rx.head.indexpts == tx.head.indexpts)
			return rx.head.cmd == tx.head.cmd ? 0 : err_net_cmd;
	}
}

int sendCommand(int length, int timeoutMs, bool waitAck)
{
	if (!socketValid(sockClientfd))
		return err_creat_socket;
	drainAndRecordAcks(sockClientfd);
	const int sent = sendto(sockClientfd, reinterpret_cast<const char*>(&tx), length, 0,
	                        reinterpret_cast<const sockaddr*>(&addrSrv), sizeof(addrSrv));
	if (sent != length) {
		last_socket_error = WSAGetLastError();
		return err_net_tx;
	}
	if (!waitAck) {
		fast_tx_since_rx.fetch_add(1, std::memory_order_relaxed);
		return 0;
	}
	return waitMatchingAck(sockClientfd, timeoutMs);
}

int sendMouseCommand(unsigned int cmd, int length, bool waitAck)
{
	if (!socketValid(sockClientfd))
		return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd;
	tx.head.rand = rand();
	std::memcpy(&tx.cmd_mouse, &softmouse, sizeof(soft_mouse_t));
	return sendCommand(length, kControlTimeoutMs, waitAck);
}

SOCKET createBoundMonitorSocket(unsigned short port, unsigned short* actualPortOut)
{
	SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s == INVALID_SOCKET) {
		last_socket_error = WSAGetLastError();
		return INVALID_SOCKET;
	}
	configureUdpSocket(s, 200, false);
	BOOL exclusive = TRUE;
	setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
	           reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
	sockaddr_in local{};
	local.sin_family = AF_INET;
	local.sin_addr.s_addr = INADDR_ANY;
	local.sin_port = htons(port);
	if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
		last_socket_error = WSAGetLastError();
		closesocket(s);
		return INVALID_SOCKET;
	}
	if (actualPortOut) {
		int len = sizeof(local);
		if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
			last_socket_error = WSAGetLastError();
			closesocket(s);
			return INVALID_SOCKET;
		}
		*actualPortOut = ntohs(local.sin_port);
	}
	return s;
}

} // namespace

int myrand(int a, int b)
{
	int min = a < b ? a : b;
	int max = a > b ? a : b;
	return ((rand() % (max - min)) + min);
}

unsigned int StrToHex(char* pbSrc, int nLen)
{
	char h1, h2;
	unsigned char s1, s2;
	int i;
	unsigned int pbDest[16] = { 0 };
	for (i = 0; i < nLen; i++) {
		h1 = pbSrc[2 * i];
		h2 = pbSrc[2 * i + 1];
		s1 = toupper(h1) - 0x30;
		if (s1 > 9)
			s1 -= 7;
		s2 = toupper(h2) - 0x30;
		if (s2 > 9)
			s2 -= 7;
		pbDest[i] = s1 * 16 + s2;
	}
	return pbDest[0] << 24 | pbDest[1] << 16 | pbDest[2] << 8 | pbDest[3];
}

int NetRxReturnHandle(client_tx* rxPtr, client_tx* txPtr)
{
	if (rxPtr->head.cmd != txPtr->head.cmd)
		return err_net_cmd;
	if (rxPtr->head.indexpts != txPtr->head.indexpts)
		return err_net_pts;
	return 0;
}

int kmNet_init(char* ip, char* port, char* mac)
{
	last_socket_error = 0;
	if (!ip || !port || !mac || std::strlen(mac) != 8)
		return err_net_invalid_config;
	for (int i = 0; i < 8; ++i)
		if (!std::isxdigit(static_cast<unsigned char>(mac[i])))
			return err_net_invalid_config;
	char* port_end = nullptr;
	const long parsed_port = std::strtol(port, &port_end, 10);
	if (port_end == port || *port_end != '\0' || parsed_port <= 0 || parsed_port > 65535)
		return err_net_invalid_config;

	WSADATA wsaData{};
	int err = WSAStartup(MAKEWORD(2, 2), &wsaData);
	if (err != 0) { last_socket_error = err; return err_creat_socket; }
	client_winsock_started = true;
	if (inet_addr(ip) == INADDR_NONE) {
		kmNet_close();
		return err_net_invalid_config;
	}

	srand((unsigned)time(NULL));
	sockClientfd = socket(AF_INET, SOCK_DGRAM, 0);
	if (sockClientfd == INVALID_SOCKET) {
		last_socket_error = WSAGetLastError();
		kmNet_close();
		return err_creat_socket;
	}
	configureUdpSocket(sockClientfd, kControlTimeoutMs, true);
	addrSrv.sin_addr.S_un.S_addr = inet_addr(ip);
	addrSrv.sin_family = AF_INET;
	addrSrv.sin_port = htons(static_cast<unsigned short>(parsed_port));
	tx.head.mac = StrToHex(mac, 4);
	tx.head.rand = rand();
	tx.head.indexpts = 0;
	tx.head.cmd = cmd_connect;
	std::memset(&softmouse, 0, sizeof(softmouse));
	std::memset(&softkeyboard, 0, sizeof(softkeyboard));
	mask_keyboard_mouse_flag = 0;
	last_cmd_rx_ms.store(-1, std::memory_order_release);
	last_monitor_rx_ms.store(-1, std::memory_order_release);
	fast_tx_since_rx.store(0, std::memory_order_release);

	int result = err_net_rx_timeout;
	last_socket_error = 0;
	// 8 * 500 ms = 4000 ms clears Five Box's 3000 ms different-port lockout
	// while returning immediately (<1 ms) when the forwarder responds.
	for (int attempt = 0; attempt < 8; ++attempt) {
		result = sendCommand(sizeof(cmd_head_t), 500, true);
		if (result == 0)
			return 0;
		if (result == err_net_tx)
			break;
	}
	kmNet_close();
	return result;
}

int kmNet_reconnect(int timeout_ms)
{
	if (!socketValid(sockClientfd))
		return err_creat_socket;
	const int effectiveTimeout = timeout_ms > 0 ? timeout_ms : 250;
	tx.head.indexpts = 0;
	tx.head.cmd = cmd_connect;
	tx.head.rand = rand();
	return sendCommand(sizeof(cmd_head_t), effectiveTimeout, true);
}

void kmNet_close()
{
	stopMonitor();
	if (socketValid(sockClientfd))
		closesocket(sockClientfd);
	sockClientfd = 0;
	last_cmd_rx_ms.store(-1, std::memory_order_release);
	fast_tx_since_rx.store(0, std::memory_order_release);
	if (client_winsock_started) {
		WSACleanup();
		client_winsock_started = false;
	}
}

int kmNet_last_socket_error()
{
	return last_socket_error;
}

int kmNet_mouse_move(short x, short y)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.x = x;
	softmouse.y = y;
	const int length = sizeof(cmd_head_t) + sizeof(soft_mouse_t);
	const int res = sendMouseCommand(cmd_mouse_move, length, true);
	softmouse.x = 0;
	softmouse.y = 0;
	return res;
}

int kmNet_mouse_move_fast(short x, short y)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.x = x;
	softmouse.y = y;
	const int length = sizeof(cmd_head_t) + sizeof(soft_mouse_t);
	const int res = sendMouseCommand(cmd_mouse_move, length, false);
	softmouse.x = 0;
	softmouse.y = 0;
	return res;
}

int kmNet_mouse_left(int isdown)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.button = (isdown ? (softmouse.button | 0x01) : (softmouse.button & (~0x01)));
	return sendMouseCommand(cmd_mouse_left, sizeof(cmd_head_t) + sizeof(soft_mouse_t), true);
}

int kmNet_mouse_middle(int isdown)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.button = (isdown ? (softmouse.button | 0x04) : (softmouse.button & (~0x04)));
	return sendMouseCommand(cmd_mouse_middle, sizeof(cmd_head_t) + sizeof(soft_mouse_t), true);
}

int kmNet_mouse_right(int isdown)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.button = (isdown ? (softmouse.button | 0x02) : (softmouse.button & (~0x02)));
	return sendMouseCommand(cmd_mouse_right, sizeof(cmd_head_t) + sizeof(soft_mouse_t), true);
}

int kmNet_mouse_wheel(int wheel)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.wheel = wheel;
	const int res = sendMouseCommand(cmd_mouse_wheel, sizeof(cmd_head_t) + sizeof(soft_mouse_t), true);
	softmouse.wheel = 0;
	return res;
}

int kmNet_mouse_all(int button, int x, int y, int wheel)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	softmouse.button = button;
	softmouse.x = x;
	softmouse.y = y;
	softmouse.wheel = wheel;
	const int res = sendMouseCommand(cmd_mouse_wheel, sizeof(cmd_head_t) + sizeof(soft_mouse_t), true);
	softmouse.x = 0;
	softmouse.y = 0;
	softmouse.wheel = 0;
	return res;
}

int kmNet_mouse_move_auto(int x, int y, int ms)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_mouse_automove;
	tx.head.rand = ms;
	softmouse.x = x;
	softmouse.y = y;
	std::memcpy(&tx.cmd_mouse, &softmouse, sizeof(soft_mouse_t));
	softmouse.x = 0;
	softmouse.y = 0;
	return sendCommand(sizeof(cmd_head_t) + sizeof(soft_mouse_t), kControlTimeoutMs, true);
}

int kmNet_mouse_move_beizer(int x, int y, int ms, int x1, int y1, int x2, int y2)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_bazerMove;
	tx.head.rand = ms;
	softmouse.x = x;
	softmouse.y = y;
	softmouse.point[0] = x1;
	softmouse.point[1] = y1;
	softmouse.point[2] = x2;
	softmouse.point[3] = y2;
	std::memcpy(&tx.cmd_mouse, &softmouse, sizeof(soft_mouse_t));
	softmouse.x = 0;
	softmouse.y = 0;
	return sendCommand(sizeof(cmd_head_t) + sizeof(soft_mouse_t), kControlTimeoutMs, true);
}

int kmNet_keydown(int vk_key)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	if (vk_key >= KEY_LEFTCONTROL && vk_key <= KEY_RIGHT_GUI) {
		switch (vk_key) {
		case KEY_LEFTCONTROL:  softkeyboard.ctrl |= BIT0; break;
		case KEY_LEFTSHIFT:    softkeyboard.ctrl |= BIT1; break;
		case KEY_LEFTALT:      softkeyboard.ctrl |= BIT2; break;
		case KEY_LEFT_GUI:     softkeyboard.ctrl |= BIT3; break;
		case KEY_RIGHTCONTROL: softkeyboard.ctrl |= BIT4; break;
		case KEY_RIGHTSHIFT:   softkeyboard.ctrl |= BIT5; break;
		case KEY_RIGHTALT:     softkeyboard.ctrl |= BIT6; break;
		case KEY_RIGHT_GUI:    softkeyboard.ctrl |= BIT7; break;
		}
	} else {
		bool stored = false;
		for (size_t i = 0; i < kMaxKeyboardKeys; ++i) {
			if (softkeyboard.button[i] == vk_key) {
				stored = true;
				break;
			}
		}
		if (!stored) {
			for (size_t i = 0; i < kMaxKeyboardKeys; ++i) {
				if (softkeyboard.button[i] == 0) {
					softkeyboard.button[i] = static_cast<char>(vk_key);
					stored = true;
					break;
				}
			}
		}
		if (!stored) {
			std::memmove(&softkeyboard.button[0], &softkeyboard.button[1], kMaxKeyboardKeys - 1);
			softkeyboard.button[kMaxKeyboardKeys - 1] = static_cast<char>(vk_key);
		}
		for (size_t i = kMaxKeyboardKeys; i < sizeof(softkeyboard.button); ++i)
			softkeyboard.button[i] = 0;
	}
	tx.head.indexpts++;
	tx.head.cmd = cmd_keyboard_all;
	tx.head.rand = rand();
	std::memcpy(&tx.cmd_keyboard, &softkeyboard, sizeof(soft_keyboard_t));
	return sendCommand(sizeof(cmd_head_t) + sizeof(soft_keyboard_t), kControlTimeoutMs, true);
}

int kmNet_keyup(int vk_key)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	if (vk_key >= KEY_LEFTCONTROL && vk_key <= KEY_RIGHT_GUI) {
		switch (vk_key) {
		case KEY_LEFTCONTROL:  softkeyboard.ctrl &= ~BIT0; break;
		case KEY_LEFTSHIFT:    softkeyboard.ctrl &= ~BIT1; break;
		case KEY_LEFTALT:      softkeyboard.ctrl &= ~BIT2; break;
		case KEY_LEFT_GUI:     softkeyboard.ctrl &= ~BIT3; break;
		case KEY_RIGHTCONTROL: softkeyboard.ctrl &= ~BIT4; break;
		case KEY_RIGHTSHIFT:   softkeyboard.ctrl &= ~BIT5; break;
		case KEY_RIGHTALT:     softkeyboard.ctrl &= ~BIT6; break;
		case KEY_RIGHT_GUI:    softkeyboard.ctrl &= ~BIT7; break;
		}
	} else {
		for (size_t i = 0; i < kMaxKeyboardKeys; ++i) {
			if (softkeyboard.button[i] == vk_key) {
				if (i + 1 < kMaxKeyboardKeys)
					std::memmove(&softkeyboard.button[i], &softkeyboard.button[i + 1], kMaxKeyboardKeys - 1 - i);
				softkeyboard.button[kMaxKeyboardKeys - 1] = 0;
				break;
			}
		}
		for (size_t i = kMaxKeyboardKeys; i < sizeof(softkeyboard.button); ++i)
			softkeyboard.button[i] = 0;
	}
	tx.head.indexpts++;
	tx.head.cmd = cmd_keyboard_all;
	tx.head.rand = rand();
	std::memcpy(&tx.cmd_keyboard, &softkeyboard, sizeof(soft_keyboard_t));
	return sendCommand(sizeof(cmd_head_t) + sizeof(soft_keyboard_t), kControlTimeoutMs, true);
}

int kmNet_reboot(void)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_reboot;
	tx.head.rand = rand();
	const int res = sendCommand(sizeof(cmd_head_t), 300, true);
	kmNet_close();
	return res;
}

static void stopMonitor()
{
	monitor_run.store(monitor_exit);
	if (monitor_thread_handle) {
		WaitForSingleObject(monitor_thread_handle, INFINITE);
		CloseHandle(monitor_thread_handle);
		monitor_thread_handle = nullptr;
	}
	if (socketValid(sockMonitorfd)) closesocket(sockMonitorfd);
	sockMonitorfd = 0;
	last_monitor_rx_ms.store(-1, std::memory_order_release);
	std::lock_guard<std::mutex> lock(monitor_state_mutex);
	hw_mouse = {};
	hw_keyboard = {};
	monitor_has_report = false;
}

DWORD WINAPI ThreadListenProcess(LPVOID)
{
	const SOCKET socket = sockMonitorfd;
	while (monitor_run.load() == monitor_ok) {
		sockaddr_in peer{};
		int peerSize = sizeof(peer);
		char buffer[1024];
		const int count = recvfrom(socket, buffer, sizeof(buffer), 0,
			reinterpret_cast<sockaddr*>(&peer), &peerSize);
		if (count >= static_cast<int>(sizeof(hw_mouse) + sizeof(hw_keyboard)) &&
			peer.sin_addr.s_addr == addrSrv.sin_addr.s_addr) {
			last_monitor_rx_ms.store(monotonicMs(), std::memory_order_release);
			std::lock_guard<std::mutex> lock(monitor_state_mutex);
			std::memcpy(&hw_mouse, buffer, sizeof(hw_mouse));
			std::memcpy(&hw_keyboard, buffer + sizeof(hw_mouse), sizeof(hw_keyboard));
			monitor_has_report = true;
		} else if (count == SOCKET_ERROR) {
			const int wsa = WSAGetLastError();
			if (wsa == WSAETIMEDOUT || wsa == WSAEWOULDBLOCK ||
			    wsa == WSAECONNRESET || wsa == WSAEMSGSIZE || wsa == WSAENETRESET) {
				continue;
			}
			break;
		}
	}
	monitor_run.store(monitor_exit);
	return 0;
}

static int startMonitorWithSocket(unsigned short actualPort)
{
	tx.head.indexpts++;
	tx.head.cmd = cmd_monitor;
	tx.head.rand = actualPort ? static_cast<unsigned int>(actualPort) | 0xaa550000u : 0;
	const int result = sendCommand(sizeof(cmd_head_t), 250, true);
	if (result != 0) {
		stopMonitor();
		return result;
	}
	if (actualPort != 0) {
		monitor_run.store(monitor_ok);
		monitor_thread_handle = CreateThread(nullptr, 0, ThreadListenProcess, nullptr, 0, nullptr);
		if (!monitor_thread_handle) {
			stopMonitor();
			return err_creat_socket;
		}
	}
	return 0;
}

int kmNet_monitor(short port)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	stopMonitor();
	const auto unsignedPort = static_cast<unsigned short>(port);
	unsigned short actualPort = 0;
	if (unsignedPort != 0) {
		sockMonitorfd = createBoundMonitorSocket(unsignedPort, &actualPort);
		if (sockMonitorfd == INVALID_SOCKET) {
			sockMonitorfd = 0;
			return err_net_monitor_bind;
		}
	}
	return startMonitorWithSocket(actualPort);
}

int kmNet_monitor_auto(unsigned short preferredPort, unsigned short* boundPortOut)
{
	if (boundPortOut) *boundPortOut = 0;
	if (!socketValid(sockClientfd)) return err_creat_socket;
	stopMonitor();
	unsigned short actualPort = 0;
	if (preferredPort != 0) {
		sockMonitorfd = createBoundMonitorSocket(preferredPort, &actualPort);
		if (sockMonitorfd == INVALID_SOCKET)
			sockMonitorfd = 0;
	}
	if (!socketValid(sockMonitorfd)) {
		sockMonitorfd = createBoundMonitorSocket(0, &actualPort);
		if (sockMonitorfd == INVALID_SOCKET) {
			sockMonitorfd = 0;
			return err_net_monitor_bind;
		}
	}
	const int res = startMonitorWithSocket(actualPort);
	if (res == 0 && boundPortOut)
		*boundPortOut = actualPort;
	return res;
}

int kmNet_monitor_active()
{
	return monitor_run.load() == monitor_ok ? 1 : 0;
}

int kmNet_monitor_has_report()
{
	std::lock_guard<std::mutex> lock(monitor_state_mutex);
	return (monitor_run.load() == monitor_ok && monitor_has_report) ? 1 : 0;
}

long long kmNet_monitor_age_ms()
{
	const long long last = last_monitor_rx_ms.load(std::memory_order_acquire);
	if (last < 0) return -1;
	const long long now = monotonicMs();
	return now >= last ? (now - last) : 0;
}

long long kmNet_last_rx_age_ms()
{
	const long long last = last_cmd_rx_ms.load(std::memory_order_acquire);
	if (last < 0) return -1;
	const long long now = monotonicMs();
	return now >= last ? (now - last) : 0;
}

unsigned long long kmNet_tx_without_rx_count()
{
	return fast_tx_since_rx.load(std::memory_order_acquire);
}

static int monitorMouse(unsigned char mask)
{
	std::lock_guard<std::mutex> lock(monitor_state_mutex);
	if (monitor_run.load() != monitor_ok || !monitor_has_report) return -1;
	return (hw_mouse.buttons & mask) ? 1 : 0;
}
int kmNet_monitor_mouse_left() { return monitorMouse(0x01); }
int kmNet_monitor_mouse_middle() { return monitorMouse(0x04); }
int kmNet_monitor_mouse_right() { return monitorMouse(0x02); }
int kmNet_monitor_mouse_side1() { return monitorMouse(0x08); }
int kmNet_monitor_mouse_side2() { return monitorMouse(0x10); }

int kmNet_monitor_keyboard(short vkey)
{
	std::lock_guard<std::mutex> lock(monitor_state_mutex);
	if (monitor_run.load() != monitor_ok || !monitor_has_report) return -1;
	const unsigned char key = static_cast<unsigned char>(vkey);
	if (key == 0) return 0;
	if (key >= KEY_LEFTCONTROL && key <= KEY_RIGHT_GUI)
		return (hw_keyboard.buttons & (1u << (key - KEY_LEFTCONTROL))) ? 1 : 0;
	for (const auto down : hw_keyboard.data) if (down == key) return 1;
	return 0;
}

int kmNet_debug(short port, char enable)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_debug;
	tx.head.rand = port | enable << 16;
	return sendCommand(sizeof(cmd_head_t), kControlTimeoutMs, true);
}

static int sendMaskMouseBit(int bit, int enable)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_mask_mouse;
	tx.head.rand = enable ? (mask_keyboard_mouse_flag |= bit) : (mask_keyboard_mouse_flag &= ~bit);
	return sendCommand(sizeof(cmd_head_t), kControlTimeoutMs, true);
}

int kmNet_mask_mouse_left(int enable)   { return sendMaskMouseBit(BIT0, enable); }
int kmNet_mask_mouse_right(int enable)  { return sendMaskMouseBit(BIT1, enable); }
int kmNet_mask_mouse_middle(int enable) { return sendMaskMouseBit(BIT2, enable); }
int kmNet_mask_mouse_side1(int enable)  { return sendMaskMouseBit(BIT3, enable); }
int kmNet_mask_mouse_side2(int enable)  { return sendMaskMouseBit(BIT4, enable); }
int kmNet_mask_mouse_x(int enable)      { return sendMaskMouseBit(BIT5, enable); }
int kmNet_mask_mouse_y(int enable)      { return sendMaskMouseBit(BIT6, enable); }
int kmNet_mask_mouse_wheel(int enable)  { return sendMaskMouseBit(BIT7, enable); }

int kmNet_mask_keyboard(short vkey)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	BYTE v_key = vkey & 0xff;
	tx.head.indexpts++;
	tx.head.cmd = cmd_mask_mouse;
	tx.head.rand = (mask_keyboard_mouse_flag & 0xff) | (v_key << 8);
	return sendCommand(sizeof(cmd_head_t), kControlTimeoutMs, true);
}

int kmNet_unmask_keyboard(short vkey)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	BYTE v_key = vkey & 0xff;
	tx.head.indexpts++;
	tx.head.cmd = cmd_unmask_all;
	tx.head.rand = (mask_keyboard_mouse_flag & 0xff) | (v_key << 8);
	return sendCommand(sizeof(cmd_head_t), kControlTimeoutMs, true);
}

int kmNet_unmask_all()
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_unmask_all;
	mask_keyboard_mouse_flag = 0;
	tx.head.rand = mask_keyboard_mouse_flag;
	return sendCommand(sizeof(cmd_head_t), kControlTimeoutMs, true);
}

int kmNet_setconfig(char* ip, unsigned short port)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	tx.head.indexpts++;
	tx.head.cmd = cmd_setconfig;
	tx.head.rand = inet_addr(ip);
	tx.u8buff.buff[0] = port >> 8;
	tx.u8buff.buff[1] = port >> 0;
	return sendCommand(sizeof(cmd_head_t) + 2, kControlTimeoutMs, true);
}

static int sendLcdChunks(int startY, int count, unsigned char* buff, unsigned short fillColor, bool useFill)
{
	if (!socketValid(sockClientfd)) return err_creat_socket;
	int res = 0;
	for (int y = 0; y < count; ++y) {
		tx.head.indexpts++;
		tx.head.cmd = cmd_showpic;
		tx.head.rand = startY + y * 4;
		if (useFill) {
			for (int c = 0; c < 512; ++c)
				tx.u16buff.buff[c] = fillColor;
		} else {
			std::memcpy(tx.u8buff.buff, &buff[y * 1024], 1024);
		}
		res = sendCommand(sizeof(cmd_head_t) + 1024, kControlTimeoutMs, true);
		if (res != 0)
			return res;
	}
	return res;
}

int kmNet_lcd_color(unsigned short rgb565)
{
	return sendLcdChunks(0, 40, nullptr, rgb565, true);
}

int kmNet_lcd_picture_bottom(unsigned char* buff_128_80)
{
	return sendLcdChunks(80, 20, buff_128_80, 0, false);
}

int kmNet_lcd_picture(unsigned char* buff_128_160)
{
	return sendLcdChunks(0, 40, buff_128_160, 0, false);
}
