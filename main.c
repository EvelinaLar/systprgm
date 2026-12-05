#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ncurses.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_LINE 1024

enum {
    PAIR_NORMAL = 1,
    PAIR_CONNECTED = 2,
    PAIR_SCANNING = 3,
    PAIR_PULSE = 4
};

static volatile int g_running = 1;
static pthread_mutex_t g_ui_mtx = PTHREAD_MUTEX_INITIALIZER;

static WINDOW *g_log_win = NULL;
static WINDOW *g_status_win = NULL;
static WINDOW *g_input_win = NULL;

static int g_tcp_fd = -1;
static int g_udp_fd = -1;
static uint16_t g_udp_port = 5002;
static uint16_t g_my_tcp_port = 5001;
static char g_bcast_ip[INET_ADDRSTRLEN] = "255.255.255.255";
static char g_last_peer_ip[INET_ADDRSTRLEN] = "";
static uint16_t g_last_peer_tcp = 0;
static char g_status_text[256] = "Idle";
static char g_pulse_badge[16] = "IDLE";
static int g_pulse_ticks = 0;
static int g_scanning = 0;
static int g_connected = 0;
static int g_spin_idx = 0;
static int g_colors_ready = 0;

// Sets a short-lived TX or RX badge in the status bar so the user sees recent network activity.
static void trigger_pulse_locked(const char *badge) {
    snprintf(g_pulse_badge, sizeof(g_pulse_badge), "%s", badge);
    g_pulse_ticks = 4;
}
//Picks the next frame of the text progress bar shown while scanning for peers.
static void format_scan_bar(char *out, size_t cap, int step) {
    static const char *frames[] = {
        "[>-----]",
        "[->----]",
        "[-->---]",
        "[--->--]",
        "[---->]",
        "[---->-]"
    };
    snprintf(out, cap, "%s", frames[step % 6]);
}
//Redraws the status bar with current connection state, colors, spinner, and peer info.
static void draw_status_locked(void) {
    if (!g_status_win) return;
    static const char spin[] = "|/-\\";
    char bar[16];
    format_scan_bar(bar, sizeof(bar), g_spin_idx);

    short pair = PAIR_NORMAL;
    if (g_pulse_ticks > 0) {
        pair = PAIR_PULSE;
    } else if (g_scanning) {
        pair = PAIR_SCANNING;
    } else if (g_connected) {
        pair = PAIR_CONNECTED;
    }

    werase(g_status_win);
    box(g_status_win, 0, 0);

    if (g_colors_ready) {
        wattron(g_status_win, COLOR_PAIR(pair) | A_BOLD);
    }

    if (g_scanning) {
        mvwprintw(g_status_win, 1, 2, "[%c] %s [%s] %s | Peer: %s:%u",
                  spin[g_spin_idx % 4],
                  g_pulse_badge,
                  bar,
                  g_status_text,
                  g_last_peer_ip[0] ? g_last_peer_ip : "none",
                  g_last_peer_tcp);
    } else {
        mvwprintw(g_status_win, 1, 2, "[%c] [%s] %s | Peer: %s:%u | /scan /connect /quit",
                  spin[g_spin_idx % 4],
                  g_pulse_badge,
                  g_status_text,
                  g_last_peer_ip[0] ? g_last_peer_ip : "none",
                  g_last_peer_tcp);
    }

    if (g_colors_ready) {
        wattroff(g_status_win, COLOR_PAIR(pair) | A_BOLD);
    }

    wrefresh(g_status_win);
}
//Safely adds a status or event line to the top log window from any thread. 
static void append_log(const char *msg) {
    pthread_mutex_lock(&g_ui_mtx);
    if (g_log_win) {
        wprintw(g_log_win, "%s\n", msg);
        wrefresh(g_log_win);
    }
    if (g_input_win) {
        wrefresh(g_input_win);
    }
    pthread_mutex_unlock(&g_ui_mtx);
}
//Updates the status bar text and connection/scanning flags safely across threads.
static void set_status(const char *txt, int connected_state, int scanning_state) {
    pthread_mutex_lock(&g_ui_mtx);
    snprintf(g_status_text, sizeof(g_status_text), "%s", txt);
    if (connected_state >= 0) g_connected = connected_state;
    if (scanning_state >= 0) g_scanning = scanning_state;
    draw_status_locked();
    if (g_input_win) wrefresh(g_input_win);
    pthread_mutex_unlock(&g_ui_mtx);
}
//Advances the UI animation timer and returns the pulse badge to normal once it expires.
static void tick_animation(void) {
    pthread_mutex_lock(&g_ui_mtx);
    g_spin_idx++;
    if (g_pulse_ticks > 0) {
        g_pulse_ticks--;
        if (g_pulse_ticks == 0) {
            snprintf(g_pulse_badge, sizeof(g_pulse_badge), "%s",
                     g_connected ? "LINK" : (g_scanning ? "SCAN" : "RDY"));
        }
    }
    draw_status_locked();
    if (g_input_win) wrefresh(g_input_win);
    pthread_mutex_unlock(&g_ui_mtx);
}
//Broadcasts a UDP DISCOVER packet on the local network so other peers can announce themselves.
static void send_udp_discover(void) {
    if (g_udp_fd < 0) return;
    struct sockaddr_in bcast;
    memset(&bcast, 0, sizeof(bcast));
    bcast.sin_family = AF_INET;
    bcast.sin_port = htons(g_udp_port);
    if (inet_pton(AF_INET, g_bcast_ip, &bcast.sin_addr) <= 0) {
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    }

    char msg[64];
    int n = snprintf(msg, sizeof(msg), "DISCOVER %u", g_my_tcp_port);
    sendto(g_udp_fd, msg, (size_t)n, 0, (struct sockaddr *)&bcast, sizeof(bcast));

    pthread_mutex_lock(&g_ui_mtx);
    g_scanning = 1;
    snprintf(g_status_text, sizeof(g_status_text), "Broadcasting DISCOVER...");
    trigger_pulse_locked("TX-SCAN");
    draw_status_locked();
    if (g_input_win) wrefresh(g_input_win);
    pthread_mutex_unlock(&g_ui_mtx);

    append_log("[Discovery] Sent UDP DISCOVER broadcast.");
}
// Opens an outgoing TCP connection to a peer's IP address and chat port.
static int connect_tcp(const char *ip, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        append_log("[Error] TCP socket() failed.");
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) <= 0) {
        append_log("[Error] Invalid IPv4 address.");
        close(fd);
        return -1;
    }

    char info[160];
    snprintf(info, sizeof(info), "[TCP] Connecting to %s:%u...", ip, port);
    append_log(info);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        append_log("[Error] TCP connect() failed.");
        set_status("Connect failed", 0, 0);
        close(fd);
        return -1;
    }

    snprintf(info, sizeof(info), "[TCP] Connected to %s:%u!", ip, port);
    append_log(info);
    set_status("TCP connected", 1, 0);
    return fd;
}
//Creates and binds a listening TCP socket so other peers can connect to this node.
static int start_tcp_listener(uint16_t port) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return -1;

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(srv, 4) < 0) {
        close(srv);
        return -1;
    }
    return srv;
}
//Background thread that continuously receives incoming TCP frames and displays chat messages.
static void *tcp_recv_thread(void *arg) {
    int fd = *(int *)arg;
    while (g_running) {
        uint8_t type = 0;
        char *payload = NULL;
        uint32_t len = 0;

        int r = recv_frame(fd, &type, &payload, &len);
        if (r == 0) {
            append_log("[TCP] Peer disconnected.");
            set_status("Peer disconnected", 0, 0);
            break;
        }
        if (r < 0) {
            if (g_running) append_log("[TCP] Receive error.");
            set_status("TCP error", 0, 0);
            break;
        }
        if (type == MSG_CHAT) {
            pthread_mutex_lock(&g_ui_mtx);
            trigger_pulse_locked("RX-MSG");
            draw_status_locked();
            if (g_log_win) {
                wprintw(g_log_win, "Peer: %s\n", payload);
                wrefresh(g_log_win);
            }
            if (g_input_win) wrefresh(g_input_win);
            pthread_mutex_unlock(&g_ui_mtx);
        }
        free(payload);
    }
    return NULL;
}
// Background network loop handling UDP discovery packets, incoming TCP connections, and UI ticks.
static void *net_loop_thread(void *arg) {
    int srv_fd = *(int *)arg;
    pthread_t rx_tid;
    int rx_started = 0;

    while (g_running) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int max_fd = -1;

        if (g_udp_fd >= 0) {
            FD_SET(g_udp_fd, &rfds);
            if (g_udp_fd > max_fd) max_fd = g_udp_fd;
        }
        if (srv_fd >= 0) {
            FD_SET(srv_fd, &rfds);
            if (srv_fd > max_fd) max_fd = srv_fd;
        }

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 250000;

        int ready = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) {
            tick_animation();
            continue;
        }

        if (g_udp_fd >= 0 && FD_ISSET(g_udp_fd, &rfds)) {
            char buf[256];
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            ssize_t n = recvfrom(g_udp_fd, buf, sizeof(buf) - 1, 0,
                                 (struct sockaddr *)&from, &flen);
            if (n > 0) {
                buf[n] = '\0';
                char ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                unsigned int p = 0;

                if (sscanf(buf, "DISCOVER %u", &p) == 1) {
                    char rep[64];
                    int rlen = snprintf(rep, sizeof(rep), "HERE %u", g_my_tcp_port);
                    sendto(g_udp_fd, rep, (size_t)rlen, 0,
                           (struct sockaddr *)&from, flen);

                    pthread_mutex_lock(&g_ui_mtx);
                    trigger_pulse_locked("RX-DISC");
                    draw_status_locked();
                    if (g_log_win) {
                        wprintw(g_log_win, "[Discovery] %s (TCP %u) scanned -> sent HERE %u\n",
                                ip, p, g_my_tcp_port);
                        wrefresh(g_log_win);
                    }
                    if (g_input_win) wrefresh(g_input_win);
                    pthread_mutex_unlock(&g_ui_mtx);
                } else if (sscanf(buf, "HERE %u", &p) == 1) {
                    pthread_mutex_lock(&g_ui_mtx);
                    snprintf(g_last_peer_ip, sizeof(g_last_peer_ip), "%s", ip);
                    g_last_peer_tcp = (uint16_t)p;
                    g_scanning = 0;
                    snprintf(g_status_text, sizeof(g_status_text), "Found %s:%u", ip, g_last_peer_tcp);
                    trigger_pulse_locked("RX-HERE");
                    draw_status_locked();
                    if (g_log_win) {
                        wprintw(g_log_win, "[Discovery] Found peer at %s on TCP port %u! Use /connect %s %u\n",
                                ip, p, ip, p);
                        wrefresh(g_log_win);
                    }
                    if (g_input_win) wrefresh(g_input_win);
                    pthread_mutex_unlock(&g_ui_mtx);
                }
            }
        }

        if (srv_fd >= 0 && FD_ISSET(srv_fd, &rfds)) {
            int accepted = accept(srv_fd, NULL, NULL);
            if (accepted >= 0) {
                if (g_tcp_fd >= 0) {
                    close(g_tcp_fd);
                    if (rx_started) pthread_join(rx_tid, NULL);
                }
                g_tcp_fd = accepted;
                append_log("[TCP] Incoming peer connected!");
                set_status("TCP connected (incoming)", 1, 0);
                if (pthread_create(&rx_tid, NULL, tcp_recv_thread, &g_tcp_fd) == 0) {
                    rx_started = 1;
                }
            }
        }
    }

    if (rx_started) {
        pthread_join(rx_tid, NULL);
    }
    return NULL;
}
// Initializes network sockets and ncurses UI, runs the user input loop, and cleans up on exit.
int main(int argc, char **argv) {
    if (argc >= 3) {
        g_udp_port = (uint16_t)atoi(argv[1]);
        g_my_tcp_port = (uint16_t)atoi(argv[2]);
    }
    if (argc >= 4) {
        snprintf(g_bcast_ip, sizeof(g_bcast_ip), "%s", argv[3]);
    }

    g_udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp_fd >= 0) {
        int opt = 1, bcast = 1;
        setsockopt(g_udp_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
        setsockopt(g_udp_fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
        setsockopt(g_udp_fd, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));

        struct sockaddr_in uaddr;
        memset(&uaddr, 0, sizeof(uaddr));
        uaddr.sin_family = AF_INET;
        uaddr.sin_addr.s_addr = htonl(INADDR_ANY);
        uaddr.sin_port = htons(g_udp_port);
        if (bind(g_udp_fd, (struct sockaddr *)&uaddr, sizeof(uaddr)) < 0) {
            close(g_udp_fd);
            g_udp_fd = -1;
        }
    }

    int srv_fd = start_tcp_listener(g_my_tcp_port);

    initscr();
    if (has_colors()) {
        start_color();
        init_pair(PAIR_NORMAL, COLOR_WHITE, COLOR_BLACK);
        init_pair(PAIR_CONNECTED, COLOR_GREEN, COLOR_BLACK);
        init_pair(PAIR_SCANNING, COLOR_YELLOW, COLOR_BLACK);
        init_pair(PAIR_PULSE, COLOR_CYAN, COLOR_BLACK);
        g_colors_ready = 1;
    }
    cbreak();
    echo();

    int rows = 0, cols = 0;
    getmaxyx(stdscr, rows, cols);
    int status_h = 3;
    int input_h = 3;
    int log_h = (rows - status_h - input_h > 4) ? (rows - status_h - input_h) : 4;

    g_log_win = newwin(log_h, cols, 0, 0);
    scrollok(g_log_win, TRUE);
    g_status_win = newwin(status_h, cols, log_h, 0);
    g_input_win = newwin(input_h, cols, log_h + status_h, 0);
    box(g_input_win, 0, 0);

    pthread_mutex_lock(&g_ui_mtx);
    snprintf(g_status_text, sizeof(g_status_text),
             "TCP %u & UDP %u (%s)",
             g_my_tcp_port, g_udp_port, g_bcast_ip);
    draw_status_locked();
    pthread_mutex_unlock(&g_ui_mtx);

    append_log("P2P Chat + UDP Discovery + Animations ready. Type /scan, /connect <ip> <port> or chat.");

    pthread_t net_tid;
    pthread_create(&net_tid, NULL, net_loop_thread, &srv_fd);
    pthread_t rx_tid;
    int rx_started = 0;

    char input[MAX_LINE];
    while (g_running) {
        pthread_mutex_lock(&g_ui_mtx);
        werase(g_input_win);
        box(g_input_win, 0, 0);
        mvwprintw(g_input_win, 1, 2, "> ");
        wrefresh(g_input_win);
        pthread_mutex_unlock(&g_ui_mtx);

        echo();
        if (wgetnstr(g_input_win, input, MAX_LINE - 1) == ERR) {
            g_running = 0;
            break;
        }

        if (strcmp(input, "/quit") == 0) {
            g_running = 0;
            break;
        } else if (strcmp(input, "/scan") == 0) {
            send_udp_discover();
        } else if (strncmp(input, "/connect ", 9) == 0) {
            char ip[INET_ADDRSTRLEN] = "";
            unsigned int port = 0;
            if (sscanf(input + 9, "%15s %u", ip, &port) == 2) {
                int new_fd = connect_tcp(ip, (uint16_t)port);
                if (new_fd >= 0) {
                    if (g_tcp_fd >= 0) {
                        close(g_tcp_fd);
                        if (rx_started) pthread_join(rx_tid, NULL);
                    }
                    g_tcp_fd = new_fd;
                    if (pthread_create(&rx_tid, NULL, tcp_recv_thread, &g_tcp_fd) == 0) {
                        rx_started = 1;
                    }
                }
            } else {
                append_log("Usage: /connect <ip> <port>");
            }
        } else if (input[0] != '\0') {
            if (g_tcp_fd >= 0) {
                send_frame(g_tcp_fd, MSG_CHAT, input, (uint32_t)strlen(input));
                pthread_mutex_lock(&g_ui_mtx);
                trigger_pulse_locked("TX-MSG");
                draw_status_locked();
                if (g_log_win) {
                    wprintw(g_log_win, "Me: %s\n", input);
                    wrefresh(g_log_win);
                }
                if (g_input_win) wrefresh(g_input_win);
                pthread_mutex_unlock(&g_ui_mtx);
            } else {
                append_log("[Info] Not connected over TCP yet. Use /scan and /connect <ip> <port>.");
            }
        }
    }

    g_running = 0;
    if (g_tcp_fd >= 0) {
        shutdown(g_tcp_fd, SHUT_RDWR);
        close(g_tcp_fd);
    }
    if (srv_fd >= 0) close(srv_fd);
    if (g_udp_fd >= 0) close(g_udp_fd);

    pthread_join(net_tid, NULL);
    if (rx_started) pthread_join(rx_tid, NULL);

    endwin();
    return 0;
}
