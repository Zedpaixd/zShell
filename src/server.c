#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define COMMAND_SIZE 4096U
#define RESPONSE_SIZE 65536U
#define IO_CHUNK_SIZE 4096U

static bool check_redir(const char *str)
{
    return strchr(str, '>') != NULL || strchr(str, '<') != NULL;
}

static bool starts_with_command(const char *input, const char *command)
{
    size_t command_length = strlen(command);

    while (*input == ' ' || *input == '\t') {
        input++;
    }

    if (strncmp(input, command, command_length) != 0) {
        return false;
    }

    return input[command_length] == '\0' ||
           input[command_length] == ' ' ||
           input[command_length] == '\t';
}

static bool command_needs_ack(const char *input)
{
    return check_redir(input) ||
           starts_with_command(input, "touch") ||
           starts_with_command(input, "mv") ||
           starts_with_command(input, "cp") ||
           starts_with_command(input, "mkdir");
}

static int read_exact(int fd, void *buffer, size_t length)
{
    unsigned char *cursor = buffer;
    size_t total = 0;

    while (total < length) {
        ssize_t received = recv(fd, cursor + total, length - total, 0);

        if (received == 0) {
            return total == 0 ? 0 : -1;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        total += (size_t)received;
    }

    return 1;
}

static int write_all(int fd, const void *buffer, size_t length)
{
    const unsigned char *cursor = buffer;
    size_t total = 0;

    while (total < length) {
        ssize_t sent = send(fd, cursor + total, length - total, MSG_NOSIGNAL);

        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (sent == 0) {
            return -1;
        }

        total += (size_t)sent;
    }

    return 0;
}

static int receive_command(int fd, char *command, size_t capacity)
{
    uint32_t network_length;
    int result = read_exact(fd, &network_length, sizeof(network_length));

    if (result <= 0) {
        return result;
    }

    uint32_t command_length = ntohl(network_length);

    if (command_length == 0 ||
        (uint64_t)command_length >= (uint64_t)capacity) {
        errno = EMSGSIZE;
        return -1;
    }

    result = read_exact(fd, command, (size_t)command_length);

    if (result <= 0) {
        return -1;
    }

    if (memchr(command, '\0', (size_t)command_length) != NULL) {
        errno = EINVAL;
        return -1;
    }

    command[command_length] = '\0';

    return 1;
}

static int send_response(int fd, const char *response, size_t length)
{
    if (length > UINT32_MAX) {
        errno = EMSGSIZE;
        return -1;
    }

    uint32_t network_length = htonl((uint32_t)length);

    if (write_all(fd, &network_length, sizeof(network_length)) != 0) {
        return -1;
    }

    return write_all(fd, response, length);
}

static int run_command(
    const char *shell_path,
    const char *input,
    char *response,
    size_t response_capacity,
    int *command_status)
{
    int pipe_fd[2];

    if (pipe(pipe_fd) != 0) {
        return -1;
    }

    pid_t pid = fork();

    if (pid < 0) {
        int saved_errno = errno;

        close(pipe_fd[0]);
        close(pipe_fd[1]);

        errno = saved_errno;

        return -1;
    }

    if (pid == 0) {
        if (dup2(pipe_fd[1], STDOUT_FILENO) < 0 ||
            dup2(pipe_fd[1], STDERR_FILENO) < 0) {
            _exit(126);
        }

        close(pipe_fd[0]);
        close(pipe_fd[1]);

        execl(shell_path, "fp", input, (char *)NULL);

        _exit(127);
    }

    close(pipe_fd[1]);

    size_t used = 0;
    bool truncated = false;
    char chunk[IO_CHUNK_SIZE];

    for (;;) {
        ssize_t count = read(pipe_fd[0], chunk, sizeof(chunk));

        if (count == 0) {
            break;
        }

        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }

            int saved_errno = errno;

            close(pipe_fd[0]);

            while (waitpid(pid, command_status, 0) < 0 &&
                   errno == EINTR) {
            }

            errno = saved_errno;

            return -1;
        }

        size_t count_size = (size_t)count;
        size_t available = response_capacity - used - 1U;
        size_t to_copy = count_size < available
            ? count_size
            : available;

        if (to_copy > 0) {
            memcpy(response + used, chunk, to_copy);
            used += to_copy;
        }

        if (to_copy < count_size) {
            truncated = true;
        }
    }

    close(pipe_fd[0]);

    while (waitpid(pid, command_status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }

    if (truncated) {
        static const char marker[] = "\n[output truncated]\n";
        size_t marker_length = sizeof(marker) - 1U;
        size_t available = response_capacity - used - 1U;
        size_t to_copy = marker_length < available
            ? marker_length
            : available;

        if (to_copy > 0) {
            memcpy(response + used, marker, to_copy);
            used += to_copy;
        }
    }

    response[used] = '\0';

    if (used == 0 &&
        WIFEXITED(*command_status) &&
        WEXITSTATUS(*command_status) == 0 &&
        command_needs_ack(input)) {
        static const char done[] = "Done\n";
        size_t done_length = sizeof(done) - 1U;

        if (done_length >= response_capacity) {
            errno = ENOBUFS;
            return -1;
        }

        memcpy(response, done, sizeof(done));
    }

    return 0;
}

static int read_port(uint16_t *port)
{
    char input[32];

    printf("What port would you want? ");
    fflush(stdout);

    if (fgets(input, sizeof(input), stdin) == NULL) {
        return -1;
    }

    char *end = NULL;

    errno = 0;

    unsigned long value = strtoul(input, &end, 10);

    while (end != NULL && (*end == ' ' || *end == '\t')) {
        end++;
    }

    if (errno != 0 ||
        end == input ||
        end == NULL ||
        (*end != '\n' && *end != '\0') ||
        value == 0 ||
        value > UINT16_MAX) {
        errno = EINVAL;
        return -1;
    }

    *port = (uint16_t)value;

    return 0;
}

int main(void)
{
    uint16_t port;

    if (read_port(&port) != 0) {
        fprintf(stderr, "Invalid port.\n");
        return EXIT_FAILURE;
    }

    char shell_path[PATH_MAX];

    if (realpath("./fp", shell_path) == NULL) {
        perror("realpath ./fp");
        return EXIT_FAILURE;
    }

    int server_socket = socket(AF_INET, SOCK_STREAM, 0);

    if (server_socket < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    int reuse = 1;

    if (setsockopt(
            server_socket,
            SOL_SOCKET,
            SO_REUSEADDR,
            &reuse,
            sizeof(reuse)) != 0) {
        perror("setsockopt");
        close(server_socket);

        return EXIT_FAILURE;
    }

    struct sockaddr_in server = {0};

    server.sin_family = AF_INET;
    server.sin_port = htons(port);
    server.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(
            server_socket,
            (struct sockaddr *)&server,
            sizeof(server)) != 0) {
        perror("bind");
        close(server_socket);

        return EXIT_FAILURE;
    }

    if (listen(server_socket, 3) != 0) {
        perror("listen");
        close(server_socket);

        return EXIT_FAILURE;
    }

    printf("Socket created\n");
    printf("Binding done\n");

    for (;;) {
        struct sockaddr_in client = {0};
        socklen_t client_size = sizeof(client);

        printf("Awaiting connection.\n");

        int client_socket = accept(
            server_socket,
            (struct sockaddr *)&client,
            &client_size);

        if (client_socket < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("accept");
            close(server_socket);

            return EXIT_FAILURE;
        }

        printf("Connection accepted.\n");

        for (;;) {
            char command[COMMAND_SIZE];

            int receive_result = receive_command(
                client_socket,
                command,
                sizeof(command));

            if (receive_result == 0) {
                break;
            }

            if (receive_result < 0) {
                perror("recv");
                break;
            }

            printf("\ncommand: (%s)\n", command);

            if (strcmp(command, "disconnect") == 0) {
                static const char disconnected[] = "Disconnected.\n";

                if (send_response(
                        client_socket,
                        disconnected,
                        sizeof(disconnected) - 1U) != 0) {
                    perror("send");
                }

                break;
            }

            char response[RESPONSE_SIZE];
            int command_status = 0;

            if (run_command(
                    shell_path,
                    command,
                    response,
                    sizeof(response),
                    &command_status) != 0) {
                perror("command execution");

                static const char failed[] =
                    "Command execution failed.\n";

                memcpy(response, failed, sizeof(failed));
            }

            size_t response_length = strlen(response);

            if (send_response(
                    client_socket,
                    response,
                    response_length) != 0) {
                perror("send");
                break;
            }
        }

        close(client_socket);
    }
}