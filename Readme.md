# Socket-Based Chat Application in C

> **C Projects Series — Project #12 (Advanced / Systems Programming)**  
> A fully functional multi-client real-time chat system built in C using TCP sockets and POSIX threads. Covers the complete socket API, length-prefixed message framing, mutex-protected shared state, concurrent send/receive threads, private messaging, user listing, and graceful disconnect.

---

## What This Project Covers

| Concept | Where It's Used |
|---|---|
| TCP socket API | `socket()`, `bind()`, `listen()`, `accept()`, `connect()` |
| `send()` / `recv()` | All message transmission |
| Length-prefixed framing | 4-byte header prevents partial reads |
| `htonl()` / `ntohl()` | Network byte order conversion |
| `pthread_create()` | One thread per client (server); separate recv thread (client) |
| `pthread_mutex_t` | Protects shared `clients[]` array from race conditions |
| `pthread_detach()` | Auto-cleanup thread resources on exit |
| Heap-allocated fd | Fixes the classic `&client_fd` race condition bug |
| `SO_REUSEADDR` | Server restarts without "address already in use" |
| `SIGPIPE` ignored | Prevents crash on write to disconnected client |
| `SIGINT` handler | Clean shutdown — notifies clients, closes all sockets |
| Broadcast + DM | `/msg user text` private, otherwise everyone |
| `/list` command | Shows all online users with count |
| Username registration | Unique, non-empty, max 31 chars, validated on connect |
| Graceful disconnect | `recv` returning 0 detected and cleaned up |

---

## Features

### Server (`server.c`)
- Up to 50 simultaneous clients, one `pthread` each
- `pthread_mutex_t` guards the shared client list
- Broadcasts every message to all connected users
- `/msg user text` private messaging routed server-side
- `/list` shows all online users
- Join/leave announcements broadcast to everyone
- `SO_REUSEADDR` for instant restart after stop
- `SIGINT` clean shutdown notifies all clients first
- Configurable port: `./server 9090`

### Client (`client.c`)
- Two threads: main sends (reads stdin), second receives
- Without the receiver thread, typing would block incoming messages
- Length-prefixed framing matches server protocol
- `SIGINT` sends `/quit` before disconnecting
- Configurable: `./client 192.168.1.10 9090`

### Commands
| Command | Action |
|---|---|
| Any text | Broadcast to all users |
| `/list` | Show online users |
| `/msg alice hello` | Private message to alice |
| `/quit` | Disconnect cleanly |
| Ctrl+C | Force quit |

---

## Project Structure

```
chat-app-c/
├── server.c      # Multi-client TCP server with pthreads
├── client.c      # Chat client with send + receive threads
└── README.md     # This file
```

---

## How to Compile and Run

```bash
gcc server.c -o server -lpthread -Wall
gcc client.c -o client -lpthread -Wall
```

**Terminal 1:**
```bash
./server          # default port 8080
./server 9090     # custom port
```

**Terminals 2, 3, 4...:**
```bash
./client                      # localhost:8080
./client 192.168.1.10 9090    # remote host + custom port
```

---

## Example Session

**Server log:**
```
[Server] New connection from 127.0.0.1:54321 (total: 1)
[14:22:01] ** Alice joined the chat **
[14:22:05] ** Bob joined the chat **
[14:22:10] Alice: Hey Bob!
[14:22:14] Bob: Hey Alice!
```

**Client (Alice):**
```
> Hey Bob!
[14:22:05] ** Bob joined the chat **
[14:22:14] Bob: Hey Alice!
> /msg Bob just us now
[14:22:19] [DM to Bob]: just us now
> /list
[Server] Online users (2): Alice Bob
```

---

## Key Concepts Explained

### TCP Socket Lifecycle
```
SERVER              CLIENT
------              ------
socket()            socket()
bind()
listen()
accept()  ←───────  connect()
recv()/send() ←──→  send()/recv()
close()             close()
```
`bind()` assigns the port. `listen()` marks it ready to accept. `accept()` blocks until a client calls `connect()` — it then returns a new dedicated fd for that client while the original server fd stays open for more connections.

### Length-Prefixed Message Framing
```c
// Send: 4-byte length + payload
uint32_t nlen = htonl(len);
send(fd, &nlen, 4, 0);
send(fd, msg, len, 0);

// Receive: read 4 bytes, then exactly that many bytes
recv(fd, &nlen, 4, 0);
int len = ntohl(nlen);
recv(fd, buf, len, 0);
```
`recv()` can return partial data — it delivers however many bytes are available. Without framing, messages get merged or split unpredictably. The 4-byte header tells the receiver exactly how many bytes belong to this message. The inner loop `while (got < len)` keeps reading until all bytes arrive.

### Network Byte Order
```c
htonl(value)   // host to network — use when SENDING
ntohl(value)   // network to host — use when RECEIVING
```
CPUs store integers differently (little-endian vs big-endian). `htonl`/`ntohl` convert to/from the standard big-endian wire format so any two machines can communicate correctly.

### The `&client_fd` Race Condition
```c
// WRONG — classic bug
pthread_create(&tid, NULL, handle_client, &client_fd);
// The next loop iteration overwrites client_fd before the thread reads it.

// CORRECT — heap-allocate per thread
int *pfd = malloc(sizeof(int));
*pfd = client_fd;
pthread_create(&tid, NULL, handle_client, pfd);
// Thread owns this memory and calls free(pfd) when done.
```
This is the most common mistake in beginner socket servers. Every thread needs its own independent copy of the fd.

### Mutex for Thread Safety
```c
pthread_mutex_lock(&lock);
clients[i].active = 1;   // shared state — only one thread at a time
client_count++;
pthread_mutex_unlock(&lock);
```
Without the mutex, two threads accepting clients simultaneously could write to the same array slot, causing corruption or crashes.

### Two Threads on the Client
```
Main thread            Receiver thread
-----------            ---------------
fgets() → send()       recv() → printf()
fgets() → send()       recv() → printf()
```
`fgets()` blocks until Enter. Without the receiver thread, incoming messages couldn't be displayed while the user is typing. The receiver runs concurrently, printing messages the instant they arrive.

### `SIGPIPE` — Why Ignore It
```c
signal(SIGPIPE, SIG_IGN);
```
Writing to a socket whose remote end has disconnected delivers `SIGPIPE`, which by default kills the program. Ignoring it means `send()` returns `-1` with `errno = EPIPE` instead, and your code handles it cleanly.

---

## Concepts Practiced (Roadmap Reference)

1. ✅ `socket()` / `bind()` / `listen()` / `accept()` — server lifecycle
2. ✅ `connect()` — client connection
3. ✅ `send()` / `recv()` — bidirectional data transfer
4. ✅ Length-prefixed framing — exact message boundary guarantee
5. ✅ `htonl()` / `ntohl()` — network byte order
6. ✅ `pthread_create()` — one thread per client
7. ✅ `pthread_mutex_t` — shared client list protection
8. ✅ `pthread_detach()` — automatic thread cleanup
9. ✅ Heap-allocated fd — fix for the `&client_fd` race condition
10. ✅ `SO_REUSEADDR` — instant server restart
11. ✅ `SIGPIPE` ignored — survive write to closed socket
12. ✅ `SIGINT` handler — clean shutdown with notifications
13. ✅ Concurrent send + receive threads on client side
14. ✅ Username registration, broadcast, private messaging, /list

---

## What's New Compared to Project #11

| Feature | Project #11 (Encryption) | Project #12 (Chat) |
|---|---|---|
| Core paradigm | File transformation | Network I/O |
| Concurrency | Single-threaded | Multi-threaded (pthreads) |
| Shared state | None | `clients[]` guarded by mutex |
| I/O type | `fread`/`fwrite` on files | `send`/`recv` on sockets |
| Race conditions | None | Heap fd fix + mutex required |
| Protocol design | None | Length-prefix framing |
| New API | `argc`/`argv` | Full POSIX socket API |

---

## How to Push to GitHub

```bash
mkdir ~/projects/chat-app-c
cd ~/projects/chat-app-c
cp ~/Downloads/server.c .
cp ~/Downloads/client.c .
cp ~/Downloads/README.md .

echo "server" > .gitignore
echo "client" >> .gitignore

git init
git add server.c client.c README.md .gitignore
git commit -m "Initial commit: Socket-Based Chat Application in C"
git remote add origin https://github.com/yourusername/chat-app-c.git
git branch -M main
git push -u origin main
```

---

## Next Project in the Series

**Project #13 — Compiler / Syntax Checker**  
Introduces: lexical analysis (tokenizer/lexer), recursive descent parsing, abstract syntax tree (AST) nodes, symbol table using a hash map, semantic analysis, and error reporting with line and column numbers.

---

## Author

Built as part of a hands-on C programming learning series.  
Focus: system-level thinking, memory awareness, and real-world problem solving.