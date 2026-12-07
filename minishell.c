/*
 * minishell.c - Oddiy Unix shell (Operatsion tizimlar, 4-topshiriq)
 *
 * Qo'llab-quvvatlanadi:
 *   - tashqi buyruqlar: fork() + execvp() + waitpid()
 *   - ichki buyruqlar: cd, exit, help, pwd
 *   - pipe:               ls | grep c | wc -l
 *   - yo'naltirish:       > (yozish), >> (qo'shish), < (o'qish)
 *   - fon rejimi:         sleep 5 &
 *   - zombie jarayonlarni SIGCHLD orqali tozalash
 *   - Ctrl+C shell'ni o'ldirmaydi (SIGINT e'tiborsiz)
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/wait.h>

#define MAX_ARGS  64
#define MAX_CMDS  16
#define LINE_SIZE 1024

/* Bitta buyruq (pipe'ning bir bo'lagi) */
typedef struct {
    char *argv[MAX_ARGS];
    char *in_file;    /* < fayl */
    char *out_file;   /* > yoki >> fayl */
    int   append;     /* 1 bo'lsa >> */
} Command;

/* Fon jarayonlari tugaganda zombie bo'lib qolmasligi uchun */
static void sigchld_handler(int sig) {
    (void)sig;
    int saved = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;
    errno = saved;
}

/* Satrni bo'shliq bo'yicha so'zlarga ajratadi: <, >, >>, |, & alohida token */
static int tokenize(char *line, char **tokens, int max) {
    int n = 0;
    char *p = line;
    while (*p && n < max - 1) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        if (*p == '|' || *p == '<' || *p == '&') {
            tokens[n++] = strndup(p, 1);
            p++;
        } else if (*p == '>') {
            if (*(p + 1) == '>') { tokens[n++] = strdup(">>"); p += 2; }
            else                 { tokens[n++] = strdup(">");  p++;    }
        } else {
            char *start = p;
            while (*p && !strchr(" \t\n|<>&", *p)) p++;
            tokens[n++] = strndup(start, p - start);
        }
    }
    tokens[n] = NULL;
    return n;
}

/* Tokenlardan Command massivini quradi. Qaytaradi: buyruqlar soni, xato bo'lsa -1 */
static int parse(char **tokens, Command *cmds, int *background) {
    int c = 0, a = 0;
    memset(&cmds[0], 0, sizeof(Command));
    *background = 0;

    for (int i = 0; tokens[i]; i++) {
        char *t = tokens[i];
        if (strcmp(t, "|") == 0) {
            if (a == 0 || c + 1 >= MAX_CMDS) return -1;
            cmds[c].argv[a] = NULL;
            c++; a = 0;
            memset(&cmds[c], 0, sizeof(Command));
        } else if (strcmp(t, "<") == 0 || strcmp(t, ">") == 0 || strcmp(t, ">>") == 0) {
            if (!tokens[i + 1]) return -1;
            if (t[0] == '<') cmds[c].in_file = tokens[++i];
            else { cmds[c].append = (t[1] == '>'); cmds[c].out_file = tokens[++i]; }
        } else if (strcmp(t, "&") == 0) {
            *background = 1;
        } else if (a < MAX_ARGS - 1) {
            cmds[c].argv[a++] = t;
        }
    }
    if (a == 0) return (c == 0) ? 0 : -1;
    cmds[c].argv[a] = NULL;
    return c + 1;
}

/* Ichki buyruqlar. 1 qaytarsa - ichki buyruq bajarildi */
static int run_builtin(Command *cmd) {
    char **argv = cmd->argv;
    if (strcmp(argv[0], "exit") == 0) {
        exit(argv[1] ? atoi(argv[1]) : 0);
    }
    if (strcmp(argv[0], "cd") == 0) {
        const char *dir = argv[1] ? argv[1] : getenv("HOME");
        if (!dir || chdir(dir) != 0) perror("cd");
        return 1;
    }
    if (strcmp(argv[0], "pwd") == 0) {
        char buf[LINE_SIZE];
        if (getcwd(buf, sizeof buf)) puts(buf);
        else perror("pwd");
        return 1;
    }
    if (strcmp(argv[0], "help") == 0) {
        puts("MiniShell ichki buyruqlari: cd [dir], pwd, help, exit [kod]\n"
             "Imkoniyatlar: |  >  >>  <  &");
        return 1;
    }
    return 0;
}

/* Bola jarayonda fayl yo'naltirishlarini o'rnatadi */
static void setup_redirects(Command *cmd) {
    if (cmd->in_file) {
        int fd = open(cmd->in_file, O_RDONLY);
        if (fd < 0) { perror(cmd->in_file); _exit(1); }
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    if (cmd->out_file) {
        int flags = O_WRONLY | O_CREAT | (cmd->append ? O_APPEND : O_TRUNC);
        int fd = open(cmd->out_file, flags, 0644);
        if (fd < 0) { perror(cmd->out_file); _exit(1); }
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
}

/* Pipeline'ni ishga tushiradi: har bir buyruq uchun bitta fork() */
static void execute(Command *cmds, int n, int background) {
    int prev_read = -1;
    pid_t pids[MAX_CMDS];

    for (int i = 0; i < n; i++) {
        int fd[2] = {-1, -1};
        if (i < n - 1 && pipe(fd) < 0) { perror("pipe"); return; }

        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return; }

        if (pid == 0) {                       /* ---- BOLA JARAYON ---- */
            signal(SIGINT, SIG_DFL);          /* bolada Ctrl+C ishlasin */
            if (prev_read != -1) { dup2(prev_read, STDIN_FILENO);  close(prev_read); }
            if (fd[1] != -1)     { dup2(fd[1], STDOUT_FILENO);     close(fd[0]); close(fd[1]); }
            setup_redirects(&cmds[i]);
            execvp(cmds[i].argv[0], cmds[i].argv);
            fprintf(stderr, "minishell: %s: buyruq topilmadi\n", cmds[i].argv[0]);
            _exit(127);
        }
        /* ---- OTA JARAYON ---- */
        pids[i] = pid;
        if (prev_read != -1) close(prev_read);
        if (fd[1] != -1) close(fd[1]);
        prev_read = fd[0];
    }

    if (background) {
        printf("[fon] PID %d\n", pids[n - 1]);
    } else {
        for (int i = 0; i < n; i++) {
            int status;
            waitpid(pids[i], &status, 0);
            if (i == n - 1 && WIFSIGNALED(status))
                printf("\n[signal %d bilan tugadi]\n", WTERMSIG(status));
        }
    }
}

int main(void) {
    char line[LINE_SIZE];
    struct sigaction sa;

    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGINT, SIG_IGN);

    puts("MiniShell. 'help' - yordam, 'exit' - chiqish.");

    for (;;) {
        char cwd[512];
        if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
        printf("minishell:%s$ ", cwd);
        fflush(stdout);

        if (!fgets(line, sizeof line, stdin)) { putchar('\n'); break; } /* Ctrl+D */

        char *tokens[LINE_SIZE / 2];
        int nt = tokenize(line, tokens, LINE_SIZE / 2);
        if (nt == 0) continue;

        Command cmds[MAX_CMDS];
        int background;
        int n = parse(tokens, cmds, &background);

        if (n < 0)       fprintf(stderr, "minishell: sintaksis xato\n");
        else if (n == 1 && run_builtin(&cmds[0])) { /* ichki buyruq */ }
        else if (n > 0)  execute(cmds, n, background);

        for (int i = 0; i < nt; i++) free(tokens[i]);
    }
    return 0;
}