/*
 * ============================================================
 *  CHAT SERVER — socket-based multi-client
 *  C Projects Series — Project #12a
 *
 *  Concepts: TCP socket API (socket/bind/listen/accept),
 *            pthread per client, mutex-protected client list,
 *            length-prefixed message framing (no partial reads),
 *            graceful disconnect, username registration,
 *            broadcast + private messaging (/msg user text),
 *            /list command, /quit command
 *
 *  Compile:  gcc server.c -o server -lpthread -Wall
 *  Run:      ./server [port]   (default: 8080)
 * ============================================================
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <signal.h>
#include <time.h>

/* ──────────────────────────────────────────
   CONSTANTS
────────────────────────────────────────── */
#define DEFAULT_PORT    8080
#define MAX_CLIENTS     50
#define MAX_USERNAME    32
#define MSG_BUF         2048
#define FRAME_HDR       4        /* 4-byte length prefix per message */

/* ──────────────────────────────────────────
   CLIENT RECORD
────────────────────────────────────────── */
typedef struct {
    int    fd;                   /* socket file descriptor   */
    char   username[MAX_USERNAME];
    int    active;               /* 1 = connected            */
    struct sockaddr_in addr;
} Client;

/* ──────────────────────────────────────────
   GLOBALS
────────────────────────────────────────── */
Client          clients[MAX_CLIENTS];
int             client_count = 0;
pthread_mutex_t lock         = PTHREAD_MUTEX_INITIALIZER;
int             server_fd    = -1;

/* ──────────────────────────────────────────
   UTILITY — timestamp string
────────────────────────────────────────── */
void get_time(char *buf, int size) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    strftime(buf, size, "%H:%M:%S", t);
}

/* ──────────────────────────────────────────
   FRAMED I/O — send with 4-byte length prefix
   Prevents partial reads on the receiver side.
   Wire format: [4-byte len (network order)][payload]
────────────────────────────────────────── */
int send_framed(int fd, const char *msg, int len) {
    uint32_t nlen = htonl((uint32_t)len);   /* host → network byte order */

    if (send(fd, &nlen, FRAME_HDR, MSG_NOSIGNAL) != FRAME_HDR) return -1;
    if (send(fd, msg,  len,        MSG_NOSIGNAL) != len)        return -1;
    return 0;
}

/* ──────────────────────────────────────────
   FRAMED I/O — recv with 4-byte length prefix
   Returns bytes read, 0 on disconnect, -1 on error.
────────────────────────────────────────── */
int recv_framed(int fd, char *buf, int buf_size) {
    uint32_t nlen = 0;

    /* Read exactly 4 bytes for the length header */
    int got = 0;
    while (got < FRAME_HDR) {
        int n = recv(fd, (char*)&nlen + got, FRAME_HDR - got, 0);
        if (n <= 0) return n;
        got += n;
    }

    int len = (int)ntohl(nlen);   /* network → host byte order */

    if (len <= 0 || len >= buf_size) return -1;

    /* Read exactly 'len' bytes for the payload */
    got = 0;
    while (got < len) {
        int n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) return n;
        got += n;
    }

    buf[len] = '\0';
    return len;
}

/* ──────────────────────────────────────────
   BROADCAST — send message to all connected
   clients EXCEPT the sender (skip_fd = -1 to send all)
────────────────────────────────────────── */
void broadcast(const char *msg, int skip_fd) {
    int len = (int)strlen(msg);

    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active && clients[i].fd != skip_fd) {
            send_framed(clients[i].fd, msg, len);
        }
    }
    pthread_mutex_unlock(&lock);
}

/* ──────────────────────────────────────────
   PRIVATE MESSAGE — send to one named user
────────────────────────────────────────── */
int send_private(const char *to_user, const char *msg) {
    int found = 0;
    int len   = (int)strlen(msg);

    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active &&
            strcmp(clients[i].username, to_user) == 0) {
            send_framed(clients[i].fd, msg, len);
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

/* ──────────────────────────────────────────
   REMOVE CLIENT from the active list
────────────────────────────────────────── */
void remove_client(int fd) {
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd == fd) {
            clients[i].active = 0;
            clients[i].fd     = -1;
            memset(clients[i].username, 0, MAX_USERNAME);
            client_count--;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

/* ──────────────────────────────────────────
   USERNAME UNIQUENESS CHECK
────────────────────────────────────────── */
int username_taken(const char *name) {
    pthread_mutex_lock(&lock);
    int taken = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active &&
            strcmp(clients[i].username, name) == 0) {
            taken = 1;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return taken;
}

/* ──────────────────────────────────────────
   BUILD USER LIST STRING
────────────────────────────────────────── */
void build_user_list(char *out, int size) {
    snprintf(out, size, "[Server] Online users (%d): ", client_count);
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active) {
            strncat(out, clients[i].username,
                    size - strlen(out) - 2);
            if (strlen(out) + 2 < (size_t)size) strcat(out, " ");
        }
    }
    pthread_mutex_unlock(&lock);
}

/* ──────────────────────────────────────────
   CLIENT HANDLER THREAD
   Runs in a separate thread for each client.
   Handles: username registration, message
   commands (/list, /msg, /quit), broadcast.
────────────────────────────────────────── */
void *handle_client(void *arg) {
    /* arg was heap-allocated by accept loop — own it here */
    int fd = *(int *)arg;
    free(arg);

    char buf[MSG_BUF];
    char msg[MSG_BUF + MAX_USERNAME + 32];
    char ts[10];
    char username[MAX_USERNAME] = "";

    /* ── Step 1: Register username ── */
    send_framed(fd, "[Server] Enter username: ", 25);

    while (1) {
        int n = recv_framed(fd, buf, sizeof(buf));
        if (n <= 0) { close(fd); remove_client(fd); return NULL; }

        /* Strip trailing newline/whitespace */
        int len = (int)strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r' ||
                           buf[len-1] == ' '))
            buf[--len] = '\0';

        if (len == 0) {
            send_framed(fd, "[Server] Username cannot be empty.", 34);
            continue;
        }
        if (len >= MAX_USERNAME) {
            send_framed(fd, "[Server] Username too long (max 31 chars).", 42);
            continue;
        }
        if (username_taken(buf)) {
            send_framed(fd, "[Server] Username taken. Choose another.", 40);
            continue;
        }
        break;
    }

    strncpy(username, buf, MAX_USERNAME - 1);

    /* Register username in the client record */
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd == fd) {
            strncpy(clients[i].username, username, MAX_USERNAME - 1);
            break;
        }
    }
    pthread_mutex_unlock(&lock);

    /* Welcome this client */
    snprintf(msg, sizeof(msg),
             "[Server] Welcome, %s! Type /list for users, "
             "/msg <user> <text> for DMs, /quit to leave.",
             username);
    send_framed(fd, msg, (int)strlen(msg));

    /* Announce to everyone else */
    get_time(ts, sizeof(ts));
    snprintf(msg, sizeof(msg), "[%s] ** %s joined the chat **", ts, username);
    broadcast(msg, fd);
    printf("%s\n", msg);

    /* ── Step 2: Message loop ── */
    while (1) {
        int n = recv_framed(fd, buf, sizeof(buf));

        if (n == 0) {
            /* Graceful disconnect */
            printf("[Server] %s disconnected.\n", username);
            break;
        }
        if (n < 0) {
            printf("[Server] %s: read error.\n", username);
            break;
        }

        /* Strip trailing newline */
        int len = (int)strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
            buf[--len] = '\0';

        if (len == 0) continue;

        get_time(ts, sizeof(ts));

        /* ── Command: /quit ── */
        if (strcmp(buf, "/quit") == 0) {
            send_framed(fd, "[Server] Goodbye!", 17);
            break;
        }

        /* ── Command: /list ── */
        if (strcmp(buf, "/list") == 0) {
            char list[MSG_BUF];
            build_user_list(list, sizeof(list));
            send_framed(fd, list, (int)strlen(list));
            continue;
        }

        /* ── Command: /msg <user> <text> ── */
        if (strncmp(buf, "/msg ", 5) == 0) {
            char *rest = buf + 5;
            char *space = strchr(rest, ' ');

            if (!space) {
                send_framed(fd, "[Server] Usage: /msg <username> <message>", 41);
                continue;
            }

            *space = '\0';
            char *to_user = rest;
            char *text    = space + 1;

            if (strcmp(to_user, username) == 0) {
                send_framed(fd, "[Server] You can't message yourself.", 36);
                continue;
            }

            snprintf(msg, sizeof(msg), "[%s] [DM from %s]: %s", ts, username, text);

            if (!send_private(to_user, msg)) {
                snprintf(msg, sizeof(msg),
                         "[Server] User \"%s\" not found.", to_user);
                send_framed(fd, msg, (int)strlen(msg));
            } else {
                /* Confirm to sender */
                snprintf(msg, sizeof(msg),
                         "[%s] [DM to %s]: %s", ts, to_user, text);
                send_framed(fd, msg, (int)strlen(msg));
            }
            continue;
        }

        /* ── Regular broadcast message ── */
        snprintf(msg, sizeof(msg), "[%s] %s: %s", ts, username, buf);
        printf("%s\n", msg);

        /* Send to everyone including sender */
        broadcast(msg, -1);
    }

    /* ── Cleanup ── */
    get_time(ts, sizeof(ts));
    snprintf(msg, sizeof(msg), "[%s] ** %s left the chat **", ts, username);
    broadcast(msg, fd);
    printf("%s\n", msg);

    close(fd);
    remove_client(fd);
    return NULL;
}

/* ──────────────────────────────────────────
   SIGNAL HANDLER — clean shutdown on Ctrl+C
────────────────────────────────────────── */
void handle_signal(int sig) {
    (void)sig;
    printf("\n[Server] Shutting down...\n");

    /* Notify all clients */
    broadcast("[Server] Server shutting down. Goodbye!", -1);

    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active) close(clients[i].fd);
    }
    pthread_mutex_unlock(&lock);

    if (server_fd != -1) close(server_fd);
    exit(0);
}

/* ──────────────────────────────────────────
   MAIN
────────────────────────────────────────── */
int main(int argc, char *argv[]) {
    int port = (argc > 1) ? atoi(argv[1]) : DEFAULT_PORT;

    signal(SIGINT,  handle_signal);
    signal(SIGPIPE, SIG_IGN);       /* ignore broken pipe — don't crash on disconnect */

    /* Initialise client list */
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].active = 0;
        clients[i].fd     = -1;
    }

    /* Create TCP socket */
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); return 1; }

    /* Allow reuse of port immediately after restart */
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    /* Bind to port */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((uint16_t)port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); return 1;
    }

    /* Listen — backlog of 10 pending connections */
    if (listen(server_fd, 10) < 0) { perror("listen"); return 1; }

    printf("╔══════════════════════════════════════════╗\n");
    printf("║   CHAT SERVER  (C Project #12)           ║\n");
    printf("╚══════════════════════════════════════════╝\n");
    printf("  Listening on port %d\n", port);
    printf("  Max clients   : %d\n", MAX_CLIENTS);
    printf("  Ctrl+C to stop\n\n");

    /* ── Accept loop ── */
    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);

        int client_fd = accept(server_fd,
                               (struct sockaddr *)&client_addr,
                               &addr_len);
        if (client_fd < 0) { perror("accept"); continue; }

        /* Check capacity */
        pthread_mutex_lock(&lock);
        if (client_count >= MAX_CLIENTS) {
            pthread_mutex_unlock(&lock);
            send_framed(client_fd,
                        "[Server] Server full. Try again later.", 38);
            close(client_fd);
            continue;
        }

        /* Register in client list */
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].active) {
                clients[i].fd     = client_fd;
                clients[i].active = 1;
                clients[i].addr   = client_addr;
                memset(clients[i].username, 0, MAX_USERNAME);
                client_count++;
                break;
            }
        }
        pthread_mutex_unlock(&lock);

        printf("[Server] New connection from %s:%d (total: %d)\n",
               inet_ntoa(client_addr.sin_addr),
               ntohs(client_addr.sin_port),
               client_count);

        /*
         * CRITICAL: heap-allocate the fd before passing to thread.
         * If we pass &client_fd, the next loop iteration may overwrite
         * client_fd before the thread reads it — classic race condition.
         */
        int *pfd = malloc(sizeof(int));
        *pfd = client_fd;

        pthread_t tid;
        if (pthread_create(&tid, NULL, handle_client, pfd) != 0) {
            perror("pthread_create");
            free(pfd);
            close(client_fd);
            remove_client(client_fd);
            continue;
        }
        pthread_detach(tid);   /* auto-cleanup thread resources on exit */
    }

    return 0;
}