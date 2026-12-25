// Host stand-in for lwIP, as far as AsyncTCP uses it: connections and packets are
// plain objects that a suite makes and looks at.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>

using err_t = int8_t;
using esp_err_t = int;
enum : int { ESP_OK = 0, ESP_FAIL = -1 };
enum : err_t { ERR_OK = 0, ERR_MEM = -1, ERR_TIMEOUT = -3, ERR_RTE = -4, ERR_INPROGRESS = -5,
               ERR_VAL = -6, ERR_WOULDBLOCK = -7, ERR_USE = -8, ERR_ALREADY = -9, ERR_ISCONN = -10,
               ERR_CONN = -11, ERR_IF = -12, ERR_ABRT = -13, ERR_RST = -14, ERR_CLSD = -15,
               ERR_ARG = -16, ERR_BUF = -2 };
enum tcp_state { CLOSED = 0, LISTEN = 1, ESTABLISHED = 4, TIME_WAIT = 10 };

struct ip4_addr_t { uint32_t addr = 0; };
using ip_addr_t = ip4_addr_t;
constexpr uint32_t INADDR_ANY = 0;
constexpr int IPADDR_TYPE_ANY = 0, IPADDR_TYPE_V4 = 0;
inline void ip4_addr_set_zero(ip4_addr_t* a) { a->addr = 0; }

inline int g_livePackets = 0;
struct pbuf {
  pbuf* next = nullptr;
  void* payload = nullptr;
  uint16_t len = 0;
  std::string bytes;
};
inline pbuf* makePacket(const std::string& bytes, pbuf* next = nullptr) {
  ++g_livePackets;
  auto* p = new pbuf{next, nullptr, static_cast<uint16_t>(bytes.size()), bytes};
  p->payload = &p->bytes[0];
  return p;
}
inline void pbuf_free(pbuf* p) {
  while (p != nullptr) {
    pbuf* const next = p->next;
    delete p;
    --g_livePackets;
    p = next;
  }
}

struct tcp_pcb {
  void* arg = nullptr;
  err_t (*recv)(void*, tcp_pcb*, pbuf*, err_t) = nullptr;
  err_t (*sent)(void*, tcp_pcb*, uint16_t) = nullptr;
  err_t (*poll)(void*, tcp_pcb*) = nullptr;
  void (*error)(void*, err_t) = nullptr;
  err_t (*accept)(void*, tcp_pcb*, err_t) = nullptr;
  tcp_state state = ESTABLISHED;
  ip_addr_t remote_ip, local_ip;
  uint16_t remote_port = 0, local_port = 0;
  uint32_t so_options = 0, keep_idle = 0, keep_intvl = 0, keep_cnt = 0;
  bool closed = false, aborted = false;
  size_t acknowledged = 0;
};
using tcp_connected_fn = err_t (*)(void*, tcp_pcb*, err_t);
inline tcp_pcb* g_listening = nullptr;

inline void tcp_arg(tcp_pcb* p, void* arg) { p->arg = arg; }
inline void tcp_recv(tcp_pcb* p, decltype(tcp_pcb::recv) fn) { p->recv = fn; }
inline void tcp_sent(tcp_pcb* p, decltype(tcp_pcb::sent) fn) { p->sent = fn; }
inline void tcp_err(tcp_pcb* p, decltype(tcp_pcb::error) fn) { p->error = fn; }
inline void tcp_poll(tcp_pcb* p, decltype(tcp_pcb::poll) fn, uint8_t) { p->poll = fn; }
inline void tcp_accept(tcp_pcb* p, decltype(tcp_pcb::accept) fn) { p->accept = fn; }
inline err_t tcp_close(tcp_pcb* p) { p->closed = true; return ERR_OK; }
inline void tcp_abort(tcp_pcb* p) { p->aborted = true; }
inline void tcp_recved(tcp_pcb* p, size_t n) { p->acknowledged += n; }
inline err_t tcp_output(tcp_pcb*) { return ERR_OK; }
inline err_t tcp_write(tcp_pcb*, const void*, size_t, uint8_t) { return ERR_OK; }
inline err_t tcp_connect(tcp_pcb*, const ip_addr_t*, uint16_t, tcp_connected_fn) { return ERR_OK; }
inline err_t tcp_bind(tcp_pcb*, const ip_addr_t*, uint16_t) { return ERR_OK; }
inline tcp_pcb* tcp_new_ip_type(int) { return g_listening = new tcp_pcb; }
inline tcp_pcb* tcp_listen_with_backlog(tcp_pcb* p, uint8_t) { return p; }
inline size_t tcp_sndbuf(const tcp_pcb*) { return 5000; }
inline uint16_t tcp_mss(const tcp_pcb*) { return 1436; }
inline void tcp_nagle_disable(tcp_pcb*) {}
inline void tcp_nagle_enable(tcp_pcb*) {}
inline bool tcp_nagle_disabled(const tcp_pcb*) { return false; }
constexpr uint32_t SOF_KEEPALIVE = 8;

using dns_found_callback = void (*)(const char*, const ip_addr_t*, void*);
inline err_t dns_gethostbyname(const char*, ip_addr_t*, dns_found_callback, void*) {
  return ERR_VAL;
}

struct tcpip_api_call_data {};
inline err_t tcpip_api_call(err_t (*fn)(tcpip_api_call_data*), tcpip_api_call_data* call) {
  return fn(call);
}
