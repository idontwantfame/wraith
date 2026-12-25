// test_async_tcp.cpp: the TCP library as changed by tools/library_fixes.py. Running
// out of memory in a callback, or a callback that ends its own connection, must cost
// that connection only. ASan notices any use of it afterwards.
#include <cstdlib>
#include <new>
#include <string>

#include "check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "AsyncTCP/src/AsyncTCP.h"  // needs FreeRTOS first

// Counts what is on the heap, to notice a connection that nobody frees.
static int g_liveAllocations = 0;
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  void* p = std::malloc(n);
  if (p != nullptr) ++g_liveAllocations;
  return p;
}
void* operator new(size_t n) {
  void* p = operator new(n, std::nothrow);
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept {
  if (p != nullptr) --g_liveAllocations;
  std::free(p);
}
[[gnu::noinline]] void operator delete(void* p, size_t) noexcept { operator delete(p); }

namespace {

// What the web server does with a connection: it owns it until it ends.
struct Session {
  std::string received;
  int ended = 0;
  bool runsOut = false;
  bool aborts = false;
  bool letsGo = false;  // gives the connection up first, as a WebSocket upgrade does
};

void step(Session* s, AsyncClient* c) {
  if (s->letsGo) c->onDisconnect({}, nullptr);
  if (s->runsOut) throw std::bad_alloc();
  if (s->aborts) c->abort();
}

void adopt(AsyncClient* c, Session* s) {
  c->onData([](void* arg, AsyncClient* client, void* data, size_t len) {
    auto* session = static_cast<Session*>(arg);
    session->received.append(static_cast<char*>(data), len);
    step(session, client);
  }, s);
  c->onPoll([](void* arg, AsyncClient* client) { step(static_cast<Session*>(arg), client); }, s);
  c->onAck([](void* arg, AsyncClient* client, size_t, uint32_t) {
    step(static_cast<Session*>(arg), client);
  }, s);
  c->onDisconnect([](void* arg, AsyncClient* client) {
    ++static_cast<Session*>(arg)->ended;
    delete client;
  }, s);
}

Session* g_next = nullptr;  // for the connection being accepted; null: out of memory
tcp_pcb* g_resetNow = nullptr;  // the other side ends this one while it is accepted

void runEvents() {
  try {
    g_taskBody();
  } catch (const FakeTaskEnd&) {  // the queue is empty
  }
}

void startServer() {
  static AsyncServer server(80);
  server.onClient([](void*, AsyncClient* c) {
    if (g_resetNow != nullptr) g_resetNow->error(g_resetNow->arg, ERR_RST);
    if (g_next == nullptr) throw std::bad_alloc();
    adopt(c, g_next);
  }, nullptr);
  server.begin();
}

void connect(tcp_pcb& pcb, Session* s) {
  g_next = s;
  CHECK(g_listening->accept(g_listening->arg, &pcb, ERR_OK) == ERR_OK);
  runEvents();
}

void send(tcp_pcb& pcb, pbuf* packets) {
  CHECK(pcb.recv(pcb.arg, &pcb, packets, ERR_OK) == ERR_OK);
}

void testDataArrives() {
  tcp_pcb pcb;
  Session s;
  connect(pcb, &s);
  send(pcb, makePacket("GET ", makePacket("/")));
  runEvents();
  CHECK(s.received == "GET /" && s.ended == 0);
  CHECK(pcb.acknowledged == 5 && g_livePackets == 0);
  CHECK(pcb.recv(pcb.arg, &pcb, nullptr, ERR_OK) == ERR_OK);  // the browser hangs up
  runEvents();
  CHECK(s.ended == 1 && pcb.closed);
}

// Runs one of the ways a callback can end while other connections carry on.
void testOnlyThatConnectionEnds(bool runsOut, void (*event)(tcp_pcb&)) {
  tcp_pcb bad, good;
  Session failing, working;
  connect(bad, &failing);
  connect(good, &working);
  failing.runsOut = runsOut;
  failing.aborts = !runsOut;
  event(bad);
  event(bad);  // already waiting when the first one ends the connection
  send(good, makePacket("still here"));
  runEvents();
  CHECK(failing.ended == 1 && bad.aborted);
  CHECK(working.ended == 0 && working.received == "still here");
  CHECK(g_livePackets == 0);
  CHECK(good.recv(good.arg, &good, nullptr, ERR_OK) == ERR_OK);
  runEvents();
  CHECK(working.ended == 1);
}

void testCallbacksThatEndTheConnection() {
  for (const bool runsOut : {true, false}) {
    testOnlyThatConnectionEnds(runsOut, [](tcp_pcb& p) {
      send(p, makePacket("a", makePacket("b", makePacket("c"))));
    });
    testOnlyThatConnectionEnds(runsOut, [](tcp_pcb& p) { p.poll(p.arg, &p); });
    testOnlyThatConnectionEnds(runsOut, [](tcp_pcb& p) { p.sent(p.arg, &p, 1); });
  }
}

void testOnlyTheFirstPacketIsRead() {
  tcp_pcb pcb;
  Session s;
  connect(pcb, &s);
  s.aborts = true;
  send(pcb, makePacket("a", makePacket("b")));
  runEvents();
  CHECK(s.received == "a" && s.ended == 1 && g_livePackets == 0);
}

void testNoMemoryToAccept() {
  tcp_pcb refused, next;
  connect(refused, nullptr);
  CHECK(refused.closed && refused.arg == nullptr);
  Session s;
  connect(next, &s);
  send(next, makePacket("x"));
  runEvents();
  CHECK(s.received == "x");
  CHECK(next.recv(next.arg, &next, nullptr, ERR_OK) == ERR_OK);
  runEvents();
}

void testResetWhileThereIsNoMemoryToAccept() {
  tcp_pcb pcb;
  const int before = g_liveAllocations;
  g_resetNow = &pcb;
  connect(pcb, nullptr);
  g_resetNow = nullptr;
  runEvents();
  CHECK(g_liveAllocations == before);
}

// Between its request and its WebSocket a connection belongs to nobody.
void testNoMemoryDuringAnUpgrade() {
  const auto endsWithNothingLeft = [](void (*event)(tcp_pcb&)) {
    const int before = g_liveAllocations;
    tcp_pcb pcb;
    Session s;
    connect(pcb, &s);
    s.letsGo = s.runsOut = true;
    event(pcb);
    runEvents();
    CHECK(pcb.aborted && s.ended == 0 && g_livePackets == 0);
    CHECK(g_liveAllocations == before);
  };
  endsWithNothingLeft([](tcp_pcb& p) { send(p, makePacket("a")); });
  endsWithNothingLeft([](tcp_pcb& p) { p.sent(p.arg, &p, 1); });
}

}  // namespace

int main() {
  startServer();
  testDataArrives();
  testCallbacksThatEndTheConnection();
  testOnlyTheFirstPacketIsRead();
  testNoMemoryToAccept();
  testResetWhileThereIsNoMemoryToAccept();
  testNoMemoryDuringAnUpgrade();
  return finishSuite("TCP library");
}
