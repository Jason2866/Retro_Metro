// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// hal_net_* for the launcher preview: a pretend AirLift, so the Network
// settings screens can be tried on a computer. Networks appear after a
// second; joining takes two; the password "wrong" is refused. The sockets
// are real: the web file manager answers on http://localhost:8080.

#include "hal/rm_hal_net.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <netdb.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <map>

extern char **environ;

#include <chrono>
#include <string>
#include <thread>

namespace {

bool s_on = false;
std::string s_ssid, s_pass;
std::chrono::steady_clock::time_point s_join_at;
bool s_joining = false;

struct Fake {
  const char *ssid;
  int rssi;
  bool open;
};
const Fake NETS[] = {
  {"HomeNetwork", -48, false},     {"HomeNetwork_Guest", -51, false}, {"Coffee Shop", -67, true},
  {"Neighbor 5G", -74, false},     {"Printer-Direct", -80, true},     {"FarAwayNet", -91, false},
};

double since_join() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - s_join_at).count();
}

}  // namespace

bool hal_net_init(void) {
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  s_on = true;
  return true;
}
const char *hal_net_last_error(void) { return s_on ? "ok" : "off"; }
void hal_net_off(void) { s_on = s_joining = false; s_ssid.clear(); }
const char *hal_net_firmware(void) { return s_on ? "preview" : ""; }

int hal_net_scan(hal_net_ap_t *out, int max) {
  if (!s_on) return -1;
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  int n = 0;
  for (const Fake &f : NETS) {
    if (n >= max) break;
    snprintf(out[n].ssid, sizeof(out[n].ssid), "%s", f.ssid);
    out[n].rssi = (int8_t)f.rssi;
    out[n].channel = 6;
    out[n].open = f.open;
    out[n].auth = f.open ? HAL_NET_AUTH_OPEN : HAL_NET_AUTH_UNKNOWN;
    n++;
  }
  return n;
}

bool hal_net_connect(const char *ssid, const char *password, hal_net_auth_t auth) {
  (void)auth;
  if (!s_on) return false;
  s_ssid = ssid;
  s_pass = password ? password : "";
  s_join_at = std::chrono::steady_clock::now();
  s_joining = true;
  return true;
}

void hal_net_disconnect(void) { s_ssid.clear(); s_joining = false; }

hal_net_status_t hal_net_status(void) {
  if (!s_on) return HAL_NET_NO_MODULE;
  if (s_ssid.empty()) return HAL_NET_IDLE;
  bool known = false;
  for (const Fake &f : NETS) known |= s_ssid == f.ssid;
  if (since_join() < 2.0) return HAL_NET_CONNECTING;
  if (!known) return HAL_NET_NO_SSID;
  if (s_pass == "wrong") return HAL_NET_FAILED;
  return HAL_NET_CONNECTED;
}

bool hal_net_ip(char *out, size_t cap) {
  snprintf(out, cap, "192.168.1.50");
  return true;
}
bool hal_net_ssid(char *out, size_t cap) {
  snprintf(out, cap, "%s", s_ssid.c_str());
  return true;
}
int hal_net_rssi(void) { return -52; }
int64_t hal_net_time(void) { return since_join() > 3.0 ? (int64_t)time(nullptr) : 0; }

// ---- Sockets: the computer's own (port 80 asked for becomes 8080) ----

int hal_net_listen(uint16_t port) {
  if (!s_on) return -1;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port == 80 ? 8080 : port);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, (sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 4) != 0) {
    close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, O_NONBLOCK);
  printf("web: http://localhost:%d\n", port == 80 ? 8080 : port);
  return fd;
}

bool hal_net_unlisten(int server) {
  close(server);
  return true;
}

int hal_net_accept(int server) {
  int c = accept(server, nullptr, nullptr);
  if (c < 0) return -1;
  fcntl(c, F_SETFL, O_NONBLOCK);
  int one = 1;
  setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  return c;
}

int hal_net_read(int sock, void *buf, size_t max) {
  if (max > 2048) max = 2048;  // as the AirLift
  ssize_t n = recv(sock, buf, max, 0);
  if (n > 0) return (int)n;
  if (n == 0) return -1;
  return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
}

int hal_net_available(int sock) {
  char b;
  ssize_t n = recv(sock, &b, 1, MSG_PEEK);
  if (n > 0) return 1;
  if (n == 0) return -1;
  return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
}

bool hal_net_connected(int sock) { return hal_net_available(sock) >= 0; }

int hal_net_write(int sock, const void *buf, size_t n) {
  const char *d = (const char *)buf;
  size_t done = 0;
  while (done < n) {
    ssize_t k = send(sock, d + done, n - done, 0);
    if (k > 0) done += (size_t)k;
    else if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    else return -1;
  }
  return (int)n;
}

std::map<int, pid_t> s_tls;  // our end of a socketpair -> its openssl s_client

void hal_net_close(int sock) {
  close(sock);
  auto it = s_tls.find(sock);
  if (it != s_tls.end()) {
    kill(it->second, SIGTERM);
    waitpid(it->second, nullptr, 0);
    s_tls.erase(it);
  }
}

// Plain: a socket. TLS: openssl s_client on the far end of a socketpair (the
// preview has no TLS of its own), so reads and writes look the same.
int hal_net_open(const char *host, uint16_t port, bool tls) {
  if (!s_on) return -1;
  if (tls) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    char target[300];
    snprintf(target, sizeof(target), "%s:%u", host, port);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, sv[0]);
    char *argv[] = {(char *)"openssl", (char *)"s_client", (char *)"-quiet", (char *)"-verify_return_error",
                    (char *)"-connect", target, (char *)"-servername", (char *)host, nullptr};
    pid_t pid;
    int rc = posix_spawnp(&pid, "openssl", &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    if (rc != 0) {
      close(sv[0]);
      return -1;
    }
    fcntl(sv[0], F_SETFL, O_NONBLOCK);
    int one = 1;
    setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    s_tls[sv[0]] = pid;
    return sv[0];
  }
  addrinfo hints = {}, *res = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  char ps[8];
  snprintf(ps, sizeof(ps), "%u", port);
  if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return -1;
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
    if (fd >= 0) close(fd);
    freeaddrinfo(res);
    return -1;
  }
  freeaddrinfo(res);
  fcntl(fd, F_SETFL, O_NONBLOCK);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  return fd;
}
