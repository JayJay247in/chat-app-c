/*
 * ============================================================
 *  CHAT CLIENT — socket-based
 *  C Projects Series — Project #12b
 *
 *  Concepts: connect() to TCP server, pthread for concurrent
 *            send + receive, length-prefixed message framing,
 *            graceful disconnect, SIGINT handler,
 *            non-blocking terminal input
 *
 *  Compile:  gcc client.c -o client -lpthread -Wall
 *  Run:      ./client [host] [port]
 *            ./client                  (127.0.0.1:8080)
 *            ./client 192.168.1.10 8080
 * ============================================================
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <signal.h>

/* ──────────────────────────────────────────
   CONSTANTS
────────────────────────────────────────── */
#define DEFAULT_HOST    "127.0.0.1"
#define DEFAULT_PORT    8080
#define MSG_BUF         2048
#define FRAME_HDR       4

/* ──────────────────────────────────────────
   GLOBALS
────────────────────────────────────────── */
int  sock         = -1;
int  running      = 1;

/* ──────────────────────────────────────────
   FRAMED I/O — identical to server side
   Both ends must use the same protocol.
────────────────────────────────────────── */
int send_framed(int fd, const char *msg, int len) {
    uint32_t nlen = htonl((uint32_t)len);
    if (send(fd, &nlen, FRAME_HDR, MSG_NOSIGNAL) != FRAME_HDR) return -1;
    if (send(fd, msg,  len,        MSG_NOSIGNAL) != len)        return -1;
    return 0;
}

int recv_framed(int fd, char *buf, int buf_size) {
    uint32_t nlen = 0;

    int got = 0;
    while (got < FRAME_HDR) {
        int n = recv(fd, (char*)&nlen + got, FRAME_HDR - got, 0);
        if (n <= 0) return n;
        got += n;
    }

    int len = (int)ntohl(nlen);
    if (len <= 0 || len >= buf_size) return -1;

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
   RECEIVER THREAD
   Runs independently of stdin.
   Without this, typing would block receiving
   and vice versa.
────────────────────────────────────────── */
void *receive_thread(void *arg) {
    (void)arg;
    char buf[MSG_BUF];

    while (running) {
        int n = recv_framed(sock, buf, sizeof(buf));

        if (n == 0) {
            printf("\n[Disconnected] Server closed the connection.\n");
            running = 0;
            break;
        }
        if (n < 0) {
            if (running)
                printf("\n[Error] Lost connection to server.\n");
            running = 0;
            break;
        }

        /* Print message on its own line, then re-print prompt */
        printf("\r%s\n> ", buf);
        fflush(stdout);
    }

    return NULL;
}

/* ──────────────────────────────────────────
   SIGNAL HANDLER — Ctrl+C clean exit
────────────────────────────────────────── */
void handle_signal(int sig) {
    (void)sig;
    running = 0;
    if (sock != -1) {
        send_framed(sock, "/quit", 5);
        close(sock);
    }
    printf("\n[Client] Disconnected.\n");
    exit(0);
}

/* ──────────────────────────────────────────
   MAIN
────────────────────────────────────────── */
int main(int argc, char *argv[]) {
    const char *host = (argc > 1) ? argv[1] : DEFAULT_HOST;
    int         port = (argc > 2) ? atoi(argv[2]) : DEFAULT_PORT;

    signal(SIGINT,  handle_signal);
    signal(SIGPIPE, SIG_IGN);

    printf("╔══════════════════════════════════════════╗\n");
    printf("║   CHAT CLIENT  (C Project #12)           ║\n");
    printf("╚══════════════════════════════════════════╝\n");
    printf("  Connecting to %s:%d...\n\n", host, port);

    /* Create socket */
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    /* Set server address */
    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port   = htons((uint16_t)port);

    if (inet_pton(AF_INET, host, &server.sin_addr) <= 0) {
        fprintf(stderr, "[Error] Invalid address: %s\n", host);
        return 1;
    }

    /* Connect */
    if (connect(sock, (struct sockaddr *)&server, sizeof(server)) < 0) {
        perror("connect");
        fprintf(stderr, "[Error] Could not connect to %s:%d\n", host, port);
        return 1;
    }

    printf("  Connected! Waiting for server...\n\n");

    /* Start receiver thread — runs concurrently with our send loop */
    pthread_t recv_tid;
    if (pthread_create(&recv_tid, NULL, receive_thread, NULL) != 0) {
        perror("pthread_create");
        return 1;
    }
    pthread_detach(recv_tid);

    /* ── Send loop (main thread) ── */
    char buf[MSG_BUF];

    printf("  Commands:\n");
    printf("  /list              — list online users\n");
    printf("  /msg <user> <text> — private message\n");
    printf("  /quit              — disconnect\n");
    printf("  Ctrl+C             — force quit\n\n");

    while (running) {
        printf("> ");
        fflush(stdout);

        if (!fgets(buf, sizeof(buf), stdin)) {
            /* EOF or error — disconnect */
            break;
        }

        /* Strip trailing newline */
        int len = (int)strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
            buf[--len] = '\0';

        if (len == 0) continue;

        /* Send to server */
        if (send_framed(sock, buf, len) < 0) {
            printf("[Error] Send failed.\n");
            break;
        }

        /* Local /quit handling — send it, then exit */
        if (strcmp(buf, "/quit") == 0) {
            running = 0;
            break;
        }
    }

    running = 0;
    close(sock);
    printf("\n[Client] Goodbye!\n");
    return 0;
}