#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef HAVE_READLINE
#include <readline/history.h>
#include <readline/readline.h>
#endif

#define SHELL_VERSION "3.0.0"
#define HISTORY_LIMIT 1000U
#define INITIAL_CAPACITY 8U

typedef struct {
    char **argv;
    size_t argc;
    char *input_path;
    char *output_path;
    bool append_output;
} Command;

typedef struct {
    Command *commands;
    size_t length;
} Pipeline;

typedef struct {
    char *entries[HISTORY_LIMIT];
    size_t count;
} History;

typedef enum {
    TOKEN_WORD,
    TOKEN_PIPE,
    TOKEN_INPUT,
    TOKEN_OUTPUT,
    TOKEN_APPEND
} TokenType;

typedef struct {
    TokenType type;
    char *text;
} Token;

typedef struct {
    Token *items;
    size_t length;
    size_t capacity;
} TokenVector;

typedef enum {
    BUILTIN_NONE,
    BUILTIN_HELP,
    BUILTIN_HISTORY,
    BUILTIN_DIRNAME,
    BUILTIN_CD,
    BUILTIN_EXIT
} Builtin;

static void *xrealloc(void *ptr, size_t size)
{
    void *result = realloc(ptr, size);

    if (result == NULL && size != 0U) {
        perror("realloc");
        exit(EXIT_FAILURE);
    }

    return result;
}

static char *xstrdup(const char *text)
{
    char *copy = strdup(text);

    if (copy == NULL) {
        perror("strdup");
        exit(EXIT_FAILURE);
    }

    return copy;
}

static int set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);

    if (flags == -1) {
        return -1;
    }

    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

static void close_if_open(int *fd)
{
    if (*fd >= 0) {
        while (close(*fd) == -1 && errno == EINTR) {
        }

        *fd = -1;
    }
}

static void token_vector_init(TokenVector *vector)
{
    vector->items = NULL;
    vector->length = 0U;
    vector->capacity = 0U;
}

static void token_vector_push(
    TokenVector *vector,
    TokenType type,
    char *text)
{
    if (vector->length == vector->capacity) {
        size_t new_capacity =
            vector->capacity == 0U
                ? INITIAL_CAPACITY
                : vector->capacity * 2U;

        if (new_capacity < vector->capacity ||
            new_capacity >
                SIZE_MAX / sizeof(*vector->items)) {
            fprintf(stderr, "token list too large\n");
            free(text);
            exit(EXIT_FAILURE);
        }

        vector->items = xrealloc(
            vector->items,
            new_capacity * sizeof(*vector->items));

        vector->capacity = new_capacity;
    }

    vector->items[vector->length].type = type;
    vector->items[vector->length].text = text;

    ++vector->length;
}

static void token_vector_free(TokenVector *vector)
{
    if (vector == NULL) {
        return;
    }

    for (size_t i = 0U; i < vector->length; ++i) {
        free(vector->items[i].text);
    }

    free(vector->items);

    vector->items = NULL;
    vector->length = 0U;
    vector->capacity = 0U;
}

static bool buffer_append(
    char **buffer,
    size_t *length,
    size_t *capacity,
    char value)
{
    if (*length + 1U >= *capacity) {
        size_t new_capacity =
            *capacity == 0U
                ? 32U
                : *capacity * 2U;

        if (new_capacity < *capacity) {
            return false;
        }

        *buffer = xrealloc(*buffer, new_capacity);
        *capacity = new_capacity;
    }

    (*buffer)[(*length)++] = value;
    (*buffer)[*length] = '\0';

    return true;
}

static bool is_operator_char(char value)
{
    return value == '|' ||
           value == '<' ||
           value == '>';
}

static int tokenize(
    const char *line,
    TokenVector *tokens)
{
    size_t i = 0U;

    while (line[i] != '\0') {
        while (
            line[i] == ' ' ||
            line[i] == '\t' ||
            line[i] == '\r' ||
            line[i] == '\n') {
            ++i;
        }

        if (line[i] == '\0') {
            break;
        }

        if (line[i] == '|') {
            token_vector_push(
                tokens,
                TOKEN_PIPE,
                NULL);

            ++i;
            continue;
        }

        if (line[i] == '<') {
            token_vector_push(
                tokens,
                TOKEN_INPUT,
                NULL);

            ++i;
            continue;
        }

        if (line[i] == '>') {
            if (line[i + 1U] == '>') {
                token_vector_push(
                    tokens,
                    TOKEN_APPEND,
                    NULL);

                i += 2U;
            } else {
                token_vector_push(
                    tokens,
                    TOKEN_OUTPUT,
                    NULL);

                ++i;
            }

            continue;
        }

        char *word = NULL;
        size_t length = 0U;
        size_t capacity = 0U;
        bool in_single_quote = false;
        bool in_double_quote = false;
        bool consumed = false;

        while (line[i] != '\0') {
            char current = line[i];

            if (!in_single_quote &&
                !in_double_quote &&
                (current == ' ' ||
                 current == '\t' ||
                 current == '\r' ||
                 current == '\n' ||
                 is_operator_char(current))) {
                break;
            }

            consumed = true;

            if (!in_double_quote &&
                current == '\'') {
                in_single_quote =
                    !in_single_quote;

                ++i;
                continue;
            }

            if (!in_single_quote &&
                current == '"') {
                in_double_quote =
                    !in_double_quote;

                ++i;
                continue;
            }

            if (!in_single_quote &&
                current == '\\') {
                char next = line[i + 1U];

                if (next == '\0') {
                    free(word);

                    fprintf(
                        stderr,
                        "syntax error: trailing escape\n");

                    return -1;
                }

                if (!in_double_quote ||
                    next == '\\' ||
                    next == '"' ||
                    next == '$' ||
                    next == '`' ||
                    next == '\n') {
                    ++i;
                    current = line[i];
                }
            }

            if (!buffer_append(
                    &word,
                    &length,
                    &capacity,
                    current)) {
                free(word);

                fprintf(
                    stderr,
                    "word too large\n");

                return -1;
            }

            ++i;
        }

        if (in_single_quote ||
            in_double_quote) {
            free(word);

            fprintf(
                stderr,
                "syntax error: unmatched quote\n");

            return -1;
        }

        if (!consumed) {
            free(word);

            fprintf(
                stderr,
                "syntax error\n");

            return -1;
        }

        if (word == NULL) {
            word = xstrdup("");
        }

        token_vector_push(
            tokens,
            TOKEN_WORD,
            word);
    }

    return 0;
}

static char *expand_tilde(const char *word)
{
    if (word[0] != '~' ||
        (word[1] != '\0' &&
         word[1] != '/')) {
        return xstrdup(word);
    }

    const char *home = getenv("HOME");

    if (home == NULL ||
        home[0] == '\0') {
        return xstrdup(word);
    }

    size_t home_length = strlen(home);
    size_t suffix_length = strlen(word + 1);

    if (home_length >
        SIZE_MAX - suffix_length - 1U) {
        fprintf(
            stderr,
            "expanded path too large\n");

        exit(EXIT_FAILURE);
    }

    char *expanded = malloc(
        home_length +
        suffix_length +
        1U);

    if (expanded == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    memcpy(
        expanded,
        home,
        home_length);

    memcpy(
        expanded + home_length,
        word + 1,
        suffix_length + 1U);

    return expanded;
}

static void command_init(Command *command)
{
    command->argv = NULL;
    command->argc = 0U;
    command->input_path = NULL;
    command->output_path = NULL;
    command->append_output = false;
}

static void command_free(Command *command)
{
    if (command == NULL) {
        return;
    }

    if (command->argv != NULL) {
        for (
            size_t i = 0U;
            i < command->argc;
            ++i) {
            free(command->argv[i]);
        }
    }

    free(command->argv);
    free(command->input_path);
    free(command->output_path);

    command_init(command);
}

static int command_add_argument(
    Command *command,
    const char *argument)
{
    if (command->argc >
        (SIZE_MAX /
         sizeof(*command->argv)) -
            2U) {
        fprintf(
            stderr,
            "too many arguments\n");

        return -1;
    }

    char **new_argv = xrealloc(
        command->argv,
        (command->argc + 2U) *
            sizeof(*command->argv));

    command->argv = new_argv;

    command->argv[command->argc] =
        expand_tilde(argument);

    ++command->argc;

    command->argv[command->argc] =
        NULL;

    return 0;
}

static int pipeline_add_command(
    Pipeline *pipeline)
{
    if (pipeline->length ==
        SIZE_MAX /
            sizeof(*pipeline->commands)) {
        fprintf(
            stderr,
            "pipeline too large\n");

        return -1;
    }

    pipeline->commands = xrealloc(
        pipeline->commands,
        (pipeline->length + 1U) *
            sizeof(*pipeline->commands));

    command_init(
        &pipeline->commands[
            pipeline->length]);

    ++pipeline->length;

    return 0;
}

static void pipeline_free(
    Pipeline *pipeline)
{
    if (pipeline == NULL) {
        return;
    }

    for (
        size_t i = 0U;
        i < pipeline->length;
        ++i) {
        command_free(
            &pipeline->commands[i]);
    }

    free(pipeline->commands);

    pipeline->commands = NULL;
    pipeline->length = 0U;
}

static int parse_pipeline(
    const TokenVector *tokens,
    Pipeline *pipeline)
{
    pipeline->commands = NULL;
    pipeline->length = 0U;

    if (tokens->length == 0U) {
        return 0;
    }

    if (pipeline_add_command(
            pipeline) != 0) {
        return -1;
    }

    Command *current =
        &pipeline->commands[0];

    for (
        size_t i = 0U;
        i < tokens->length;
        ++i) {
        const Token *token =
            &tokens->items[i];

        if (token->type == TOKEN_WORD) {
            if (command_add_argument(
                    current,
                    token->text) != 0) {
                return -1;
            }

            continue;
        }

        if (token->type == TOKEN_PIPE) {
            if (current->argc == 0U) {
                fprintf(
                    stderr,
                    "syntax error: empty pipeline command\n");

                return -1;
            }

            if (i + 1U >=
                tokens->length) {
                fprintf(
                    stderr,
                    "syntax error: pipeline ends with '|'\n");

                return -1;
            }

            if (pipeline_add_command(
                    pipeline) != 0) {
                return -1;
            }

            current =
                &pipeline->commands[
                    pipeline->length - 1U];

            continue;
        }

        if (i + 1U >= tokens->length ||
            tokens->items[i + 1U].type !=
                TOKEN_WORD) {
            fprintf(
                stderr,
                "syntax error: redirection requires a file name\n");

            return -1;
        }

        const char *path =
            tokens->items[++i].text;

        if (token->type ==
            TOKEN_INPUT) {
            if (current->input_path !=
                NULL) {
                fprintf(
                    stderr,
                    "syntax error: multiple input redirects\n");

                return -1;
            }

            current->input_path =
                expand_tilde(path);
        } else {
            if (current->output_path !=
                NULL) {
                fprintf(
                    stderr,
                    "syntax error: multiple output redirects\n");

                return -1;
            }

            current->output_path =
                expand_tilde(path);

            current->append_output =
                token->type ==
                TOKEN_APPEND;
        }
    }

    for (
        size_t i = 0U;
        i < pipeline->length;
        ++i) {
        if (pipeline->commands[i].argc ==
            0U) {
            fprintf(
                stderr,
                "syntax error: empty command\n");

            return -1;
        }
    }

    return 0;
}

static void history_init(
    History *history)
{
    memset(
        history,
        0,
        sizeof(*history));
}

static void history_free(
    History *history)
{
    for (
        size_t i = 0U;
        i < history->count;
        ++i) {
        free(history->entries[i]);

        history->entries[i] = NULL;
    }

    history->count = 0U;
}

static void history_add(
    History *history,
    const char *line)
{
    char *copy = xstrdup(line);

    if (history->count ==
        HISTORY_LIMIT) {
        free(
            history->entries[
                HISTORY_LIMIT - 1U]);

        --history->count;
    }

    if (history->count > 0U) {
        memmove(
            &history->entries[1],
            &history->entries[0],
            history->count *
                sizeof(
                    history->entries[0]));
    }

    history->entries[0] = copy;

    ++history->count;
}

static void print_console(void)
{
    printf("\n\n");
    printf(
        "###############################################\n");
    printf(
        "#      WELCOME TO MY BUDGET LINUX SHELL       #\n");
    printf(
        "#             TO EXIT TYPE \"EXIT\"             #\n");
    printf(
        "#                VERSION %-5s                #\n",
        SHELL_VERSION);
    printf(
        "###############################################\n\n\n");
}

static void print_help(void)
{
    printf("Welcome to my shell!\n");
    printf(
        "Run normal system commands, pipelines, and redirects.\n");
    printf(
        "Built-ins: cd, dirname, history, help, exit.\n");
    printf(
        "Supported redirects: >, >>, and <.\n");
    printf(
        "Single quotes, double quotes, backslash escapes, and ~/ expansion are supported.\n");
    printf(
        "cp and mv are executed using the bundled implementations when available.\n");
}

static Builtin identify_builtin(
    const Command *command)
{
    if (command->argc == 0U) {
        return BUILTIN_NONE;
    }

    if (strcmp(
            command->argv[0],
            "help") == 0) {
        return BUILTIN_HELP;
    }

    if (strcmp(
            command->argv[0],
            "history") == 0) {
        return BUILTIN_HISTORY;
    }

    if (strcmp(
            command->argv[0],
            "dirname") == 0) {
        return BUILTIN_DIRNAME;
    }

    if (strcmp(
            command->argv[0],
            "cd") == 0) {
        return BUILTIN_CD;
    }

    if (strcmp(
            command->argv[0],
            "exit") == 0) {
        return BUILTIN_EXIT;
    }

    return BUILTIN_NONE;
}

static void print_history(
    const History *history)
{
    for (
        size_t i = history->count;
        i > 0U;
        --i) {
        size_t index = i - 1U;

        printf(
            "%zu -> %s\n",
            index,
            history->entries[index]);
    }
}

static int builtin_dirname(
    const Command *command)
{
    if (command->argc < 2U) {
        fprintf(
            stderr,
            "dirname: missing operand\n");

        return 1;
    }

    for (
        size_t i = 1U;
        i < command->argc;
        ++i) {
        const char *path =
            command->argv[i];

        size_t length =
            strlen(path);

        while (
            length > 1U &&
            path[length - 1U] == '/') {
            --length;
        }

        while (
            length > 0U &&
            path[length - 1U] != '/') {
            --length;
        }

        if (length == 0U) {
            puts(".");
            continue;
        }

        while (
            length > 1U &&
            path[length - 1U] == '/') {
            --length;
        }

        fwrite(
            path,
            1U,
            length,
            stdout);

        putchar('\n');
    }

    return ferror(stdout)
        ? 1
        : 0;
}

static int builtin_cd(
    const Command *command)
{
    if (command->argc > 2U) {
        fprintf(
            stderr,
            "cd: too many arguments\n");

        return 1;
    }

    const char *destination;

    if (command->argc == 1U) {
        destination = getenv("HOME");

        if (destination == NULL ||
            destination[0] == '\0') {
            fprintf(
                stderr,
                "cd: HOME not set\n");

            return 1;
        }
    } else if (
        strcmp(
            command->argv[1],
            "-") == 0) {
        destination =
            getenv("OLDPWD");

        if (destination == NULL ||
            destination[0] == '\0') {
            fprintf(
                stderr,
                "cd: OLDPWD not set\n");

            return 1;
        }
    } else {
        destination =
            command->argv[1];
    }

    char *old_directory =
        getcwd(NULL, 0U);

    if (old_directory == NULL) {
        perror("cd");
        return 1;
    }

    if (chdir(destination) != 0) {
        fprintf(
            stderr,
            "cd: %s: %s\n",
            destination,
            strerror(errno));

        free(old_directory);

        return 1;
    }

    char *new_directory =
        getcwd(NULL, 0U);

    if (new_directory == NULL) {
        perror("cd");

        if (chdir(old_directory) != 0) {
            perror("cd");
        }

        free(old_directory);

        return 1;
    }

    if (setenv(
            "OLDPWD",
            old_directory,
            1) != 0) {
        perror("cd");

        if (chdir(old_directory) != 0) {
            perror("cd");
        }

        free(old_directory);
        free(new_directory);

        return 1;
    }

    if (setenv(
            "PWD",
            new_directory,
            1) != 0) {
        perror("cd");

        if (chdir(old_directory) != 0) {
            perror("cd");
        }

        free(old_directory);
        free(new_directory);

        return 1;
    }

    if (command->argc == 2U &&
        strcmp(
            command->argv[1],
            "-") == 0) {
        puts(new_directory);
    }

    free(old_directory);
    free(new_directory);

    return 0;
}

static int run_builtin(
    Builtin builtin,
    const Command *command,
    const History *history,
    bool *request_exit)
{
    switch (builtin) {
        case BUILTIN_HELP:
            print_help();
            return 0;

        case BUILTIN_HISTORY:
            print_history(history);
            return 0;

        case BUILTIN_DIRNAME:
            return builtin_dirname(
                command);

        case BUILTIN_CD:
            return builtin_cd(
                command);

        case BUILTIN_EXIT:
            *request_exit = true;
            return 0;

        case BUILTIN_NONE:
            return 127;
    }

    return 127;
}

static int open_input(
    const char *path)
{
    int fd = open(
        path,
        O_RDONLY |
            O_CLOEXEC);

    if (fd == -1) {
        fprintf(
            stderr,
            "%s: %s\n",
            path,
            strerror(errno));
    }

    return fd;
}

static int open_output(
    const char *path,
    bool append)
{
    int flags =
        O_WRONLY |
        O_CREAT |
        O_CLOEXEC |
        (append
             ? O_APPEND
             : O_TRUNC);

    int fd = open(
        path,
        flags,
        S_IRUSR |
            S_IWUSR |
            S_IRGRP |
            S_IROTH);

    if (fd == -1) {
        fprintf(
            stderr,
            "%s: %s\n",
            path,
            strerror(errno));
    }

    return fd;
}

static int apply_redirections(
    const Command *command)
{
    if (command->input_path != NULL) {
        int fd = open_input(
            command->input_path);

        if (fd == -1) {
            return -1;
        }

        if (dup2(
                fd,
                STDIN_FILENO) == -1) {
            perror("dup2");

            close_if_open(&fd);

            return -1;
        }

        close_if_open(&fd);
    }

    if (command->output_path != NULL) {
        int fd = open_output(
            command->output_path,
            command->append_output);

        if (fd == -1) {
            return -1;
        }

        if (dup2(
                fd,
                STDOUT_FILENO) == -1) {
            perror("dup2");

            close_if_open(&fd);

            return -1;
        }

        close_if_open(&fd);
    }

    return 0;
}

static int run_builtin_in_parent(
    const Command *command,
    const History *history,
    bool *request_exit)
{
    int saved_stdin = -1;
    int saved_stdout = -1;
    int result = 1;

    if (fflush(NULL) == EOF) {
        perror("fflush");
        return 1;
    }

    saved_stdin =
        dup(STDIN_FILENO);

    if (saved_stdin == -1 ||
        set_cloexec(saved_stdin) == -1) {
        perror("dup");

        close_if_open(
            &saved_stdin);

        return 1;
    }

    saved_stdout =
        dup(STDOUT_FILENO);

    if (saved_stdout == -1 ||
        set_cloexec(saved_stdout) == -1) {
        perror("dup");

        close_if_open(
            &saved_stdin);

        close_if_open(
            &saved_stdout);

        return 1;
    }

    if (apply_redirections(
            command) == 0) {
        result = run_builtin(
            identify_builtin(command),
            command,
            history,
            request_exit);

        if (fflush(NULL) == EOF) {
            result = 1;
        }
    }

    if (dup2(
            saved_stdin,
            STDIN_FILENO) == -1) {
        perror("dup2");
        result = 1;
    }

    if (dup2(
            saved_stdout,
            STDOUT_FILENO) == -1) {
        perror("dup2");
        result = 1;
    }

    close_if_open(
        &saved_stdin);

    close_if_open(
        &saved_stdout);

    return result;
}

static void reset_child_signals(void)
{
    struct sigaction action;

    memset(
        &action,
        0,
        sizeof(action));

    action.sa_handler = SIG_DFL;

    sigemptyset(
        &action.sa_mask);

    sigaction(
        SIGINT,
        &action,
        NULL);

    sigaction(
        SIGQUIT,
        &action,
        NULL);
}

static void try_exec_bundled(
    const Command *command)
{
#if defined(__linux__)
    if (strcmp(
            command->argv[0],
            "cp") != 0 &&
        strcmp(
            command->argv[0],
            "mv") != 0) {
        return;
    }

    size_t capacity = 256U;
    char *executable = NULL;
    ssize_t length = -1;

    for (;;) {
        executable =
            xrealloc(
                executable,
                capacity);

        length = readlink(
            "/proc/self/exe",
            executable,
            capacity - 1U);

        if (length < 0) {
            free(executable);
            return;
        }

        if ((size_t)length <
            capacity - 1U) {
            executable[length] =
                '\0';

            break;
        }

        if (capacity >
            SIZE_MAX / 2U) {
            free(executable);
            return;
        }

        capacity *= 2U;
    }

    char *slash =
        strrchr(
            executable,
            '/');

    if (slash == NULL) {
        free(executable);
        return;
    }

    size_t directory_length =
        (size_t)(
            slash - executable);

    const char *middle =
        "/bin/";

    size_t middle_length =
        strlen(middle);

    size_t command_length =
        strlen(
            command->argv[0]);

    if (directory_length >
        SIZE_MAX -
            middle_length -
            command_length -
            1U) {
        free(executable);
        return;
    }

    size_t path_length =
        directory_length +
        middle_length +
        command_length;

    char *path =
        malloc(
            path_length + 1U);

    if (path == NULL) {
        free(executable);
        return;
    }

    memcpy(
        path,
        executable,
        directory_length);

    memcpy(
        path + directory_length,
        middle,
        middle_length);

    memcpy(
        path +
            directory_length +
            middle_length,
        command->argv[0],
        command_length + 1U);

    free(executable);

    execv(
        path,
        command->argv);

    int saved_errno = errno;

    free(path);

    if (saved_errno != ENOENT &&
        saved_errno != ENOTDIR) {
        errno = saved_errno;

        fprintf(
            stderr,
            "%s: %s\n",
            command->argv[0],
            strerror(errno));

        _exit(126);
    }
#else
    (void)command;
#endif
}

static void child_execute(
    const Command *command,
    const History *history)
{
    if (apply_redirections(
            command) != 0) {
        _exit(126);
    }

    Builtin builtin =
        identify_builtin(command);

    if (builtin != BUILTIN_NONE) {
        bool request_exit = false;

        int status =
            run_builtin(
                builtin,
                command,
                history,
                &request_exit);

        if (fflush(NULL) == EOF) {
            status = 1;
        }

        _exit(status);
    }

    try_exec_bundled(command);

    execvp(
        command->argv[0],
        command->argv);

    fprintf(
        stderr,
        "%s: %s\n",
        command->argv[0],
        strerror(errno));

    _exit(
        errno == ENOENT
            ? 127
            : 126);
}

static int wait_for_pid(pid_t pid)
{
    int status = 0;

    while (
        waitpid(
            pid,
            &status,
            0) == -1) {
        if (errno != EINTR) {
            perror("waitpid");
            return 1;
        }
    }

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }

    if (WIFSIGNALED(status)) {
        return 128 +
               WTERMSIG(status);
    }

    return 1;
}

static int execute_pipeline(
    const Pipeline *pipeline,
    const History *history,
    bool *request_exit)
{
    if (pipeline->length == 0U) {
        return 0;
    }

    if (pipeline->length == 1U &&
        identify_builtin(
            &pipeline->commands[0]) !=
            BUILTIN_NONE) {
        return run_builtin_in_parent(
            &pipeline->commands[0],
            history,
            request_exit);
    }

    pid_t *pids =
        calloc(
            pipeline->length,
            sizeof(*pids));

    if (pids == NULL) {
        perror("calloc");
        return 1;
    }

    int previous_read = -1;
    size_t started = 0U;
    int result = 1;

    for (
        size_t i = 0U;
        i < pipeline->length;
        ++i) {
        int pipe_fds[2] = {
            -1,
            -1
        };

        if (i + 1U <
            pipeline->length) {
            if (pipe(pipe_fds) == -1) {
                perror("pipe");

                close_if_open(
                    &previous_read);

                break;
            }

            if (set_cloexec(
                    pipe_fds[0]) == -1 ||
                set_cloexec(
                    pipe_fds[1]) == -1) {
                perror("fcntl");

                close_if_open(
                    &pipe_fds[0]);

                close_if_open(
                    &pipe_fds[1]);

                close_if_open(
                    &previous_read);

                break;
            }
        }

        pid_t pid = fork();

        if (pid == -1) {
            perror("fork");

            close_if_open(
                &pipe_fds[0]);

            close_if_open(
                &pipe_fds[1]);

            close_if_open(
                &previous_read);

            break;
        }

        if (pid == 0) {
            reset_child_signals();

            if (previous_read >= 0 &&
                dup2(
                    previous_read,
                    STDIN_FILENO) == -1) {
                perror("dup2");
                _exit(126);
            }

            if (pipe_fds[1] >= 0 &&
                dup2(
                    pipe_fds[1],
                    STDOUT_FILENO) == -1) {
                perror("dup2");
                _exit(126);
            }

            close_if_open(
                &previous_read);

            close_if_open(
                &pipe_fds[0]);

            close_if_open(
                &pipe_fds[1]);

            child_execute(
                &pipeline->commands[i],
                history);
        }

        pids[started++] = pid;

        close_if_open(
            &previous_read);

        close_if_open(
            &pipe_fds[1]);

        previous_read =
            pipe_fds[0];
    }

    close_if_open(
        &previous_read);

    if (started ==
        pipeline->length) {
        result = 0;
    }

    for (
        size_t i = 0U;
        i < started;
        ++i) {
        int status =
            wait_for_pid(pids[i]);

        if (i + 1U == started &&
            started ==
                pipeline->length) {
            result = status;
        }
    }

    free(pids);

    return result;
}

static char *trim_copy(
    const char *line)
{
    const char *start = line;

    while (
        *start == ' ' ||
        *start == '\t' ||
        *start == '\r' ||
        *start == '\n') {
        ++start;
    }

    const char *end =
        line + strlen(line);

    while (
        end > start &&
        (end[-1] == ' ' ||
         end[-1] == '\t' ||
         end[-1] == '\r' ||
         end[-1] == '\n')) {
        --end;
    }

    size_t length =
        (size_t)(end - start);

    char *copy =
        malloc(length + 1U);

    if (copy == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    memcpy(
        copy,
        start,
        length);

    copy[length] = '\0';

    return copy;
}

static int process_line(
    const char *raw_line,
    History *history,
    bool *request_exit)
{
    int result = 0;

    char *line =
        trim_copy(raw_line);

    if (line[0] == '\0') {
        free(line);
        return 0;
    }

    history_add(
        history,
        line);

    TokenVector tokens;

    token_vector_init(
        &tokens);

    if (tokenize(
            line,
            &tokens) != 0) {
        token_vector_free(
            &tokens);

        free(line);

        return 2;
    }

    Pipeline pipeline;

    if (parse_pipeline(
            &tokens,
            &pipeline) != 0) {
        pipeline_free(
            &pipeline);

        token_vector_free(
            &tokens);

        free(line);

        return 2;
    }

    result =
        execute_pipeline(
            &pipeline,
            history,
            request_exit);

    pipeline_free(
        &pipeline);

    token_vector_free(
        &tokens);

    free(line);

    return result;
}

static char *make_prompt(void)
{
    char *cwd =
        getcwd(NULL, 0U);

    if (cwd == NULL) {
        cwd = xstrdup("?");
    }

    const char *prefix =
        "\033[0;33mIN: ";

    const char *suffix =
        "\n\033[0;32m<Custom Shell Command> : \033[0m";

    size_t length =
        strlen(prefix) +
        strlen(cwd) +
        strlen(suffix) +
        1U;

    char *prompt =
        malloc(length);

    if (prompt == NULL) {
        perror("malloc");

        free(cwd);

        exit(EXIT_FAILURE);
    }

    int written =
        snprintf(
            prompt,
            length,
            "%s%s%s",
            prefix,
            cwd,
            suffix);

    free(cwd);

    if (written < 0 ||
        (size_t)written >= length) {
        fprintf(
            stderr,
            "failed to build prompt\n");

        free(prompt);

        exit(EXIT_FAILURE);
    }

    return prompt;
}

static void install_parent_signal_handlers(void)
{
    struct sigaction action;

    memset(
        &action,
        0,
        sizeof(action));

    action.sa_handler = SIG_IGN;

    sigemptyset(
        &action.sa_mask);

    sigaction(
        SIGINT,
        &action,
        NULL);

    sigaction(
        SIGQUIT,
        &action,
        NULL);
}

static char *join_arguments(
    int argc,
    char **argv,
    int start)
{
    if (start < 0 ||
        start >= argc) {
        return xstrdup("");
    }

    size_t total = 1U;

    for (
        int i = start;
        i < argc;
        ++i) {
        size_t length =
            strlen(argv[i]);

        if (length >
            SIZE_MAX -
                total -
                1U) {
            fprintf(
                stderr,
                "command too large\n");

            exit(EXIT_FAILURE);
        }

        total += length;

        if (i + 1 < argc) {
            ++total;
        }
    }

    char *line =
        malloc(total);

    if (line == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    line[0] = '\0';

    for (
        int i = start;
        i < argc;
        ++i) {
        if (i > start) {
            strcat(line, " ");
        }

        strcat(
            line,
            argv[i]);
    }

    return line;
}

int main(int argc, char **argv)
{
    if (geteuid() != getuid() ||
        getegid() != getgid()) {
        fprintf(
            stderr,
            "refusing to run with mismatched real and effective credentials\n");

        return 126;
    }

    History history;

    history_init(
        &history);

    install_parent_signal_handlers();

    if (argc > 1) {
        int start = 1;

        if (strcmp(
                argv[1],
                "-c") == 0) {
            if (argc < 3) {
                fprintf(
                    stderr,
                    "usage: %s [-c command]\n",
                    argv[0]);

                history_free(
                    &history);

                return 2;
            }

            start = 2;
        }

        char *line =
            join_arguments(
                argc,
                argv,
                start);

        bool request_exit = false;

        int status =
            process_line(
                line,
                &history,
                &request_exit);

        free(line);

        history_free(
            &history);

        return status;
    }

    print_console();

    bool request_exit = false;
    int last_status = 0;
    char *line = NULL;

#ifdef HAVE_READLINE
    while (!request_exit) {
        char *prompt =
            make_prompt();

        line =
            readline(prompt);

        free(prompt);

        if (line == NULL) {
            putchar('\n');
            break;
        }

        if (line[0] != '\0') {
            add_history(line);
        }

        last_status =
            process_line(
                line,
                &history,
                &request_exit);

        free(line);

        line = NULL;
    }
#else
    size_t capacity = 0U;

    while (!request_exit) {
        char *prompt =
            make_prompt();

        fputs(
            prompt,
            stdout);

        fflush(stdout);

        free(prompt);

        errno = 0;

        ssize_t length =
            getline(
                &line,
                &capacity,
                stdin);

        if (length < 0) {
            if (feof(stdin)) {
                putchar('\n');
                break;
            }

            if (errno == EINTR) {
                clearerr(stdin);
                continue;
            }

            perror("getline");

            last_status = 1;

            break;
        }

        last_status =
            process_line(
                line,
                &history,
                &request_exit);
    }
#endif

    free(line);

    history_free(
        &history);

    return last_status;
}