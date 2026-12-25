"""PlatformIO pre-script: make AsyncTCP survive running out of memory.

The firmware is built with C++ exceptions, and std::bad_alloc that leaves a task
aborts the chip; a restart mid-fog leaves the machine spraying for about a minute.
Neither AsyncTCP nor ESPAsyncWebServer catches it, and a single request with some
hundred parameters is enough to cause it, long before any of Wraith's code runs. So
this changes the downloaded copy of AsyncTCP (in .pio/libdeps):

- a callback that runs out of memory costs its own connection, not the controller;
- a connection that is deleted by its own callback (an aborted request) isn't
  touched afterwards.

The texts to replace must match exactly, or the build stops: after raising the
AsyncTCP version, check whether the changes are still needed and still right.
test/test_async_tcp runs the changed library.
"""

import hashlib
from pathlib import Path

Import("env")  # noqa: F821 (injected by PlatformIO / SCons)

CHANGED = "// Changed by Wraith, see tools/library_fixes.py"

HEADER = [
    ("  tcp_pcb *_pcb;\n\n  AcConnectHandler _connect_cb;\n",
     "  tcp_pcb *_pcb;\n"
     "  bool *_gone = nullptr;  // set to true when this object is deleted\n\n"
     "  AcConnectHandler _connect_cb;\n"),
]

SOURCE = [
    ("AsyncClient::~AsyncClient() {\n",
     "AsyncClient::~AsyncClient() {\n"
     "  if (_gone) {\n"
     "    *_gone = true;\n"
     "  }\n"),
    # Every callback runs below this function.
    ("void AsyncTCP_detail::handle_async_event(lwip_tcp_event_packet_t *e) {\n"
     "  if (e->client == NULL) {\n",
     "void AsyncTCP_detail::handle_async_event(lwip_tcp_event_packet_t *e) {\n"
     "  AsyncClient *const client = e->client;\n"
     "  bool gone = false;\n"
     "  if (client) {\n"
     "    client->_gone = &gone;\n"
     "  }\n"
     "  try {\n"
     "  if (e->client == NULL) {\n"),
    ("    e->client->_recv(e->recv.pcb, e->recv.pb, e->recv.err);\n"
     "    e->recv.pb = nullptr;  // given to client\n",
     "    pbuf *const pb = e->recv.pb;\n"
     "    e->recv.pb = nullptr;  // given to client\n"
     "    e->client->_recv(e->recv.pcb, pb, e->recv.err);\n"),
    ("    e->client->_dns_found(&e->dns.addr);\n  }\n  _free_event(e);\n}\n",
     "    e->client->_dns_found(&e->dns.addr);\n  }\n"
     "  } catch (const std::bad_alloc &) {\n"
     "    async_tcp_log_e(\"out of memory: dropping the connection\");\n"
     "    if (client && !gone) {\n"
     "      if (e->event == LWIP_TCP_ACCEPT) {\n"
     "        client->_discard_cb = nullptr;  // nobody took it over\n"
     "      } else {\n"
     "        client->abort();\n"
     "      }\n"
     # Still there without an owner: a new connection, or one that was being handed
     # from its request to the WebSocket. close() first: it also takes back an error
     # event that is already waiting for this client.
     "      if (!gone && !client->_discard_cb) {\n"
     "        client->close();\n"
     "        delete client;\n"
     "      }\n"
     "    }\n"
     "  }\n"
     "  if (client && !gone) {\n"
     "    client->_gone = nullptr;\n"
     "  }\n"
     "  _free_event(e);\n}\n"),
    ("int8_t AsyncClient::_recv(tcp_pcb *pcb, pbuf *pb, int8_t err) {\n",
     "int8_t AsyncClient::_recv(tcp_pcb *pcb, pbuf *pb, int8_t err) {\n"
     "  const bool *const gone = _gone;\n"),
    ("        async_tcp_log_elapsed(\"onData\", _recv_cb(_recv_cb_arg, this, b->payload, b->len));\n"
     "      }\n",
     "        try {\n"
     "          _recv_cb(_recv_cb_arg, this, b->payload, b->len);\n"
     "        } catch (const std::bad_alloc &) {\n"
     "          pbuf_free(b);\n"
     "          if (pb) {\n"
     "            pbuf_free(pb);\n"
     "          }\n"
     "          throw;  // to handle_async_event()\n"
     "        }\n"
     "      }\n"
     "      if (gone && *gone) {\n"
     "        pbuf_free(b);\n"
     "        if (pb) {\n"
     "          pbuf_free(pb);\n"
     "        }\n"
     "        return ERR_OK;\n"
     "      }\n"),
]


# Names these very changes, so that a library changed by an older version of this
# script isn't taken for finished.
MARK = f"{CHANGED} ({hashlib.sha256(repr((HEADER, SOURCE)).encode()).hexdigest()[:12]})\n"


def changed(text: str, replacements: list) -> str:
    """The text with every replacement made; ValueError if one doesn't fit exactly."""
    if text.startswith(MARK):
        return text
    if text.startswith(CHANGED):
        raise ValueError("it has the changes of another version of this script. Delete .pio/libdeps "
                         "and build again")
    for old, new in replacements:
        if text.count(old) != 1:
            raise ValueError(f"found {text.count(old)} times: {old.splitlines()[0]!r}")
        text = text.replace(old, new)
    return MARK + text


def library_folder(libraries: Path) -> Path:
    """Where the one copy of AsyncTCP is; ValueError if there are more."""
    found = sorted(path.parent.name for path in libraries.glob("AsyncTCP*/library.json"))
    if len(found) != 1:
        raise ValueError(f"expected one copy in {libraries}, found {found or 'none'}. After a "
                         "change of versions, delete that folder and build again")
    return libraries / found[0]


def fix_library(folder: Path) -> None:
    files = [(folder / "AsyncTCP.h", HEADER), (folder / "AsyncTCP.cpp", SOURCE)]
    texts = [changed(path.read_text(), replacements) for path, replacements in files]
    for (path, _), text in zip(files, texts):
        if path.read_text() != text:
            path.write_text(text)


try:
    libraries = Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV"))  # noqa: F821
    fix_library(library_folder(libraries) / "src")
except (OSError, ValueError) as error:
    print(f"Error: library_fixes.py can't change AsyncTCP: {error}")
    env.Exit(1)  # noqa: F821
